#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/adapters/scn_worldwrap_adapter.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/model_codec/scn_glm_json_convert.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <sstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace json = boost::json;

namespace {

json::object ser(const desc::desc_base& d)
{
	json::object o;
	d.serialize(o);
	return o;
}

// serialize -> fresh instance -> deserialize -> serialize must be a fixed point.
template<class T>
T reload(desc::desc_system& ds, const T& in)
{
	T out;
	out.deserialize(ds, ser(in));
	return out;
}

template<class T>
void check_stable(desc::desc_system& ds, const T& in)
{
	auto first = ser(in);
	T again = reload(ds, in);
	auto second = ser(again);
	BOOST_TEST(json::value(first) == json::value(second));
}

struct roundtrip_fixture : test_util::scene_env
{
	json::object parse(const char* text) { return json::parse(text).as_object(); }
};

}

BOOST_FIXTURE_TEST_SUITE(ScnDescRoundTripTests, roundtrip_fixture)

// ---------------------------------------------------------------- glm <-> json

BOOST_AUTO_TEST_CASE(GlmJson_VectorsRoundTrip)
{
	BOOST_TEST((json::value_to<glm::vec2>(json::value_from(glm::vec2{ 1.5f, -2 })) == glm::vec2{ 1.5f, -2 }));
	BOOST_TEST((json::value_to<glm::vec3>(json::value_from(glm::vec3{ 1, 2, 3 })) == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST((json::value_to<glm::vec4>(json::value_from(glm::vec4{ 1, 2, 3, 4 })) == glm::vec4{ 1, 2, 3, 4 }));
}

BOOST_AUTO_TEST_CASE(GlmJson_Mat4RoundTripsColumnMajor)
{
	glm::mat4 m(1.0f);
	m[3] = glm::vec4(7, 8, 9, 1);
	m[1][2] = 0.25f;
	auto jv = json::value_from(m);
	BOOST_TEST(jv.as_array().size() == 4u);
	BOOST_TEST((json::value_to<glm::vec4>(jv.at(3)) == glm::vec4(7, 8, 9, 1))); // 4th array entry is column 3
	BOOST_TEST((json::value_to<glm::mat4>(jv) == m));
}

BOOST_AUTO_TEST_CASE(GlmJson_QuatIsStoredWFirst)
{
	glm::quat q(0.5f, 0.1f, 0.2f, 0.3f); // w, x, y, z
	auto jv = json::value_from(q);
	BOOST_TEST(jv.at(0).to_number<float>() == 0.5f);
	BOOST_TEST(jv.at(1).to_number<float>() == 0.1f);
	auto back = json::value_to<glm::quat>(jv);
	BOOST_TEST(back.w == q.w);
	BOOST_TEST(back.x == q.x);
	BOOST_TEST(back.y == q.y);
	BOOST_TEST(back.z == q.z);
}

BOOST_AUTO_TEST_CASE(GlmJson_WrongArityOrTypeYieldsZeroValue_CurrentBehavior)
{
	// Pins current behavior: malformed vectors silently become all-zero (e.g. a zero SCALE).
	BOOST_TEST((json::value_to<glm::vec3>(json::parse("[1,2]")) == glm::vec3{ 0 }));
	BOOST_TEST((json::value_to<glm::vec3>(json::parse("\"x\"")) == glm::vec3{ 0 }));
	BOOST_TEST((json::value_to<glm::vec2>(json::parse("[1,2,3]")) == glm::vec2{ 0 }));
	BOOST_TEST((json::value_to<glm::vec4>(json::parse("{}")) == glm::vec4{ 0 }));
	BOOST_TEST((json::value_to<glm::mat4>(json::parse("[1,2]")) == glm::mat4{ 0 }));
}

// ---------------------------------------------------------------- individual descs

BOOST_AUTO_TEST_CASE(DirectionalLight_RoundTripAndDefaults)
{
	scn::directional_light_desc def;
	BOOST_TEST((def.direction == glm::vec4{ -0.2f, -1.0f, -0.3f, 0.0f }));

	auto d = descs->create_instance("directional_light_desc", res::tag{});
	d->deserialize(*descs, parse(R"({"direction":[0,-1,0,0],"diffuse":[1,0,0,1],"ambient":[0,0,1,1],"specular":[0.5,0.5,0.5,1]})"));
	auto& l = static_cast<scn::directional_light_desc&>(*d);
	BOOST_TEST((l.direction == glm::vec4{ 0, -1, 0, 0 }));
	BOOST_TEST((l.diffuse == glm::vec4{ 1, 0, 0, 1 }));
	BOOST_TEST((l.ambient == glm::vec4{ 0, 0, 1, 1 }));
	check_stable(*descs, l);
	BOOST_TEST((reload(*descs, l).specular == glm::vec4{ 0.5f, 0.5f, 0.5f, 1 }));
}

BOOST_AUTO_TEST_CASE(DirectionalLight_PartialJsonKeepsOtherFields)
{
	scn::directional_light_desc l;
	l.deserialize(*descs, parse(R"({"diffuse":[0.1,0.2,0.3,1]})"));
	BOOST_TEST((l.diffuse == glm::vec4{ 0.1f, 0.2f, 0.3f, 1 }));
	BOOST_TEST((l.ambient == glm::vec4{ 0.2f, 0.2f, 0.2f, 1 })); // untouched default
}

// #81: a 3-element colour/direction array (what the inspector used to write) must not zero the light.
BOOST_AUTO_TEST_CASE(DirectionalLight_MalformedVectorsKeepDefaultsInsteadOfZero)
{
	const scn::directional_light_desc def;
	scn::directional_light_desc l;
	l.deserialize(*descs, parse(R"({"direction":[0,-1,0],"diffuse":[1,0.5],"ambient":"x","specular":[1,"a",3,1]})"));
	BOOST_TEST((l.direction == def.direction));
	BOOST_TEST((l.diffuse == def.diffuse));
	BOOST_TEST((l.ambient == def.ambient));
	BOOST_TEST((l.specular == def.specular));

	l.deserialize(*descs, parse(R"({"diffuse":[1,0.5,0.25,1],"direction":[0,-1]})"));
	BOOST_TEST((l.diffuse == glm::vec4{ 1, 0.5f, 0.25f, 1 }));
	BOOST_TEST((l.direction == def.direction));
}

// #131: the bytes of the light as the generic serializer writes them (compact json::serialize); since #1524 an f32 is the double of
// its shortest text, not of the float.
BOOST_AUTO_TEST_CASE(DirectionalLight_SerializedBytesMatchReference)
{
	BOOST_TEST(json::serialize(ser(scn::directional_light_desc{}))
		== R"({"direction":[-2E-1,-1E0,-3E-1,0E0],)"
		R"("diffuse":[5E-1,5E-1,5E-1,1E0],"ambient":[2E-1,2E-1,2E-1,1E0],)"
		R"("specular":[1E0,1E0,1E0,1E0]})");

	// The light of projects/sandbox/res/levels/test_level.desc.
	scn::directional_light_desc l;
	l.deserialize(*descs, parse(R"({"__type":"directional_light_desc","__version":1,)"
		R"("direction":[0.3860273063182831,-0.8251869082450867,-0.41237056255340576,0.0],)"
		R"("diffuse":[1.0,1.0,1.0,1.0],"ambient":[0.0,0.0,0.0,1.0],"specular":[0.0,0.0,0.0,1.0]})"));
	BOOST_TEST(json::serialize(ser(l))
		== R"({"direction":[3.860273E-1,-8.251869E-1,-4.1237056E-1,0E0],)"
		R"("diffuse":[1E0,1E0,1E0,1E0],"ambient":[0E0,0E0,0E0,1E0],"specular":[0E0,0E0,0E0,1E0]})");

	auto created = descs->create_instance("directional_light_desc", res::tag{});
	BOOST_TEST(json::serialize(ser(*created)) == json::serialize(ser(scn::directional_light_desc{})));
}

// #131: what reaches the .desc file goes through the desc_system writer; its text for the vectors is what test_level.desc holds.
BOOST_AUTO_TEST_CASE(DirectionalLight_OnDiskTextMatchesReference)
{
	const auto on_disk = [this](const json::value& v) {
		std::ostringstream ss;
		descs->write_pretty_json(ss, v);
		return ss.str();
	};

	const json::object defaults = ser(scn::directional_light_desc{});
	BOOST_TEST(defaults.size() == 4u);
	BOOST_TEST(on_disk(defaults.at("direction")) == "[-0.2, -1.0, -0.3, 0.0]\n");
	BOOST_TEST(on_disk(defaults.at("diffuse")) == "[0.5, 0.5, 0.5, 1.0]\n");
	BOOST_TEST(on_disk(defaults.at("ambient")) == "[0.2, 0.2, 0.2, 1.0]\n");
	BOOST_TEST(on_disk(defaults.at("specular")) == "[1.0, 1.0, 1.0, 1.0]\n");
	BOOST_TEST((std::vector<std::string>{ defaults.begin()->key(), (defaults.begin() + 1)->key(), (defaults.begin() + 2)->key(), (defaults.begin() + 3)->key() }
		== std::vector<std::string>{ "direction", "diffuse", "ambient", "specular" }));

	scn::directional_light_desc l;
	l.deserialize(*descs, parse(R"({"direction":[0.3860273063182831,-0.8251869082450867,-0.41237056255340576,0.0]})"));
	// The long text of an older save comes back as the float's shortest text (#1524): the same float, fewer digits.
	BOOST_TEST(on_disk(ser(l).at("direction")) == "[0.3860273, -0.8251869, -0.41237056, 0.0]\n");
}

// #131: every form the hand-written deserialize accepted.
BOOST_AUTO_TEST_CASE(DirectionalLight_AcceptsLegacyForms)
{
	const scn::directional_light_desc def;

	scn::directional_light_desc empty;
	empty.deserialize(*descs, parse("{}"));
	BOOST_TEST((empty.direction == def.direction && empty.diffuse == def.diffuse && empty.ambient == def.ambient && empty.specular == def.specular));

	scn::directional_light_desc l;
	l.deserialize(*descs, parse(R"({"__type":"directional_light_desc","__version":1,"unknown":[1,2],"direction":[0,-1,0,0],"diffuse":[2,0,1,1],"specular":[1e0,0.25,-3,0]})"));
	BOOST_TEST((l.direction == glm::vec4{ 0, -1, 0, 0 }));
	BOOST_TEST((l.diffuse == glm::vec4{ 2, 0, 1, 1 }));
	BOOST_TEST((l.ambient == def.ambient));
	BOOST_TEST((l.specular == glm::vec4{ 1, 0.25f, -3, 0 }));

	// null, an object, a longer array and a non-numeric component keep the current value of just that field.
	scn::directional_light_desc bad;
	bad.diffuse = glm::vec4{ 0.1f, 0.2f, 0.3f, 1 };
	bad.deserialize(*descs, parse(R"({"direction":null,"diffuse":{"r":1},"ambient":[1,1,1,1,1],"specular":[true,0,0,1]})"));
	BOOST_TEST((bad.direction == def.direction));
	BOOST_TEST((bad.diffuse == glm::vec4{ 0.1f, 0.2f, 0.3f, 1 }));
	BOOST_TEST((bad.ambient == def.ambient));
	BOOST_TEST((bad.specular == def.specular));
}

BOOST_AUTO_TEST_CASE(BoneDesc_RoundTripKeepsMatrixAndIndex)
{
	scn::bone_desc b;
	b.index = 5;
	b.offset_matrix = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3));
	auto r = reload(*descs, b);
	BOOST_TEST(r.index == 5);
	BOOST_TEST((r.offset_matrix == b.offset_matrix));
	BOOST_TEST(scn::bone_desc{}.index == -1);
}

BOOST_AUTO_TEST_CASE(SkinningDesc_RoundTripKeepsBoneCountAndTag)
{
	scn::skinning_desc s;
	s.bone_count = 42;
	s.skinning_tag = res::tag{ "memory://models/hero.skin" };
	auto r = reload(*descs, s);
	BOOST_TEST(r.bone_count == 42);
	BOOST_TEST(r.skinning_tag == s.skinning_tag);

	scn::skinning_desc empty;
	BOOST_TEST(!ser(empty).contains("skinning_tag")); // invalid tag is not written
}

BOOST_AUTO_TEST_CASE(SkinWeightsDesc_RoundTripPreservesFullUint32Range)
{
	scn::skin_weights_desc w;
	w.registration_tag = res::tag{ "memory://models/hero.desc" };
	w.weights = { { 1, 2, 0x3F800000u, 0x3F000000u }, {}, { 0xFFFFFFFFu } };
	auto r = reload(*descs, w);
	BOOST_TEST(r.registration_tag == w.registration_tag);
	BOOST_REQUIRE(r.weights.size() == 3u);
	BOOST_TEST((r.weights[0] == std::vector<uint32_t>{ 1, 2, 0x3F800000u, 0x3F000000u }));
	BOOST_TEST(r.weights[1].empty());
	BOOST_TEST(r.weights[2][0] == 0xFFFFFFFFu);
}

BOOST_AUTO_TEST_CASE(AnimationControllerDesc_DefaultsAndRoundTrip)
{
	scn::animation_controller_desc def;
	BOOST_TEST(def.speed == 1.0f);
	BOOST_TEST(def.autoplay);
	BOOST_TEST(def.loop);
	BOOST_TEST(!ser(def).contains("default_animation"));

	scn::animation_controller_desc c;
	c.default_animation = "Walk";
	c.speed = 2.5f;
	c.autoplay = false;
	c.loop = false;
	auto r = reload(*descs, c);
	BOOST_TEST(r.default_animation == "Walk");
	BOOST_TEST(r.speed == 2.5f);
	BOOST_TEST(!r.autoplay);
	BOOST_TEST(!r.loop);
}

BOOST_AUTO_TEST_CASE(AnimationClipDesc_RoundTripPreservesKeysOfAllThreeKinds)
{
	scn::animation_clip_desc clip;
	clip.name = "Walk";
	clip.duration = 12.f;
	clip.ticks_per_second = 30.f;
	scn::animation_node n;
	n.pos_keys.push_back({ glm::vec3{ 0, 0, 0 }, 0.f });
	n.pos_keys.push_back({ glm::vec3{ 1, 2, 3 }, 6.f });
	n.rotate_keys.push_back({ glm::quat{ 1, 0, 0, 0 }, 0.f });
	n.rotate_keys.push_back({ glm::quat{ 0.5f, 0.5f, 0.5f, 0.5f }, 12.f });
	n.scale_keys.push_back({ glm::vec3{ 2, 2, 2 }, 3.f });
	clip.channels["Hip"] = n;
	clip.channels["Empty"] = {};

	auto r = reload(*descs, clip);
	BOOST_TEST(r.name == "Walk");
	BOOST_TEST(r.duration == 12.f);
	BOOST_TEST(r.ticks_per_second == 30.f);
	BOOST_REQUIRE(r.channels.size() == 2u);
	const auto& hip = r.channels.at("Hip");
	BOOST_REQUIRE(hip.pos_keys.size() == 2u);
	BOOST_TEST((hip.pos_keys[1].value == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST(hip.pos_keys[1].time == 6.f);
	BOOST_REQUIRE(hip.rotate_keys.size() == 2u);
	BOOST_TEST(hip.rotate_keys[1].value.w == 0.5f);
	BOOST_TEST(hip.rotate_keys[1].time == 12.f);
	BOOST_REQUIRE(hip.scale_keys.size() == 1u);
	BOOST_TEST((hip.scale_keys[0].value == glm::vec3{ 2, 2, 2 }));
	BOOST_TEST(r.channels.at("Empty").pos_keys.empty());
	check_stable(*descs, clip);
}

BOOST_AUTO_TEST_CASE(AnimationClipDesc_DefaultsWhenFieldsMissing)
{
	scn::animation_clip_desc c;
	c.deserialize(*descs, parse(R"({"channels":{"bad":5,"ok":{}}})"));
	BOOST_TEST(c.ticks_per_second == 25.f);
	BOOST_TEST(c.duration == 0.f);
	BOOST_TEST(c.channels.contains("ok"));
	BOOST_TEST(!c.channels.contains("bad")); // non-object channels are skipped
}

BOOST_AUTO_TEST_CASE(AnimationCollectionDesc_InlineClipsLoadAndRoundTrip)
{
	auto tag = put("anims.desc", R"({"__type":"animation_collection_desc","clips":[
		{"__type":"animation_clip_desc","name":"Idle","duration":4.0,"ticks_per_second":24.0,"channels":{}},
		{"__type":"animation_clip_desc","name":"Run","duration":8.0,"ticks_per_second":30.0,"channels":{}}]})");
	auto coll = load<scn::animation_collection_desc>(tag);
	BOOST_REQUIRE(coll);
	BOOST_REQUIRE(coll->clips.size() == 2u);
	BOOST_TEST(coll->clips[0].get_sync()->name == "Idle");
	BOOST_TEST(coll->clips[1].get_sync()->duration == 8.0f);

	json::object out = ser(*coll);
	BOOST_TEST(out.at("clips").as_array().size() == 2u);
	BOOST_TEST(out.at("clips").at(1).at("name").as_string() == "Run");
	BOOST_TEST(out.at("clips").at(1).at("__type").as_string() == "animation_clip_desc");

	// serialize() omits the top-level "__type" (see DescAdapter_SerializeKeepsTypeForEveryDescType), so add it like the editor does
	out["__type"] = "animation_collection_desc";
	auto again = load<scn::animation_collection_desc>(put("anims2.desc", json::serialize(out).data()));
	BOOST_REQUIRE(again);
	BOOST_REQUIRE(again->clips.size() == 2u);
	BOOST_TEST(again->clips[0].get_sync()->name == "Idle");
}

BOOST_AUTO_TEST_CASE(AnimationCollectionComponent_FindsReadyClipByName)
{
	auto coll = load<scn::animation_collection_desc>(put("anims.desc", R"({"__type":"animation_collection_desc","clips":[
		{"__type":"animation_clip_desc","name":"Idle","duration":4.0},
		{"__type":"animation_clip_desc","name":"Run","duration":8.0}]})"));
	scn::animation_collection_component comp;
	comp.clips = coll->clips;
	BOOST_REQUIRE(comp.find("Run"));
	BOOST_TEST(comp.find("Run")->duration == 8.0f);
	BOOST_TEST(comp.find("Jump") == nullptr);
}

BOOST_AUTO_TEST_CASE(AnimationCollection_AssembleAutoCreatesControllerFromFirstClip)
{
	auto coll = load<scn::animation_collection_desc>(put("anims.desc", R"({"__type":"animation_collection_desc","clips":[
		{"__type":"animation_clip_desc","name":"Idle","duration":4.0,"ticks_per_second":24.0}]})"));
	entt::registry reg;
	auto e = reg.create();
	scn::assemble_animation_collection(reg, e, *coll, "anims");
	BOOST_REQUIRE(reg.all_of<scn::animation_controller_component>(e));
	const auto& ctrl = reg.get<scn::animation_controller_component>(e);
	BOOST_TEST(ctrl.current_animation == "Idle");
	BOOST_TEST(ctrl.duration == 4.0f);
	BOOST_TEST(ctrl.ticks_per_second == 24.0f);
	BOOST_TEST(ctrl.playing);

	// an existing controller is not overwritten
	auto e2 = reg.create();
	reg.emplace<scn::animation_controller_component>(e2).current_animation = "Custom";
	scn::assemble_animation_collection(reg, e2, *coll, "anims");
	BOOST_TEST(reg.get<scn::animation_controller_component>(e2).current_animation == "Custom");
}

BOOST_AUTO_TEST_CASE(MarkerDescs_SerializeToEmptyObjects)
{
	BOOST_TEST(ser(scn::object_desc{}).empty());
	BOOST_TEST(ser(scn::scene_anchor_desc{}).empty());
	BOOST_TEST(ser(scn::animated_node_desc{}).empty());
}

BOOST_AUTO_TEST_CASE(MeshNodeDesc_RoundTripIndexRanges)
{
	scn::mesh_node_desc m;
	m.vx_begin = 4;
	m.vx_end = 400;
	m.ind_begin = 8;
	m.ind_end = 1200;
	auto r = reload(*descs, m);
	BOOST_TEST(r.vx_begin == 4u);
	BOOST_TEST(r.vx_end == 400u);
	BOOST_TEST(r.ind_begin == 8u);
	BOOST_TEST(r.ind_end == 1200u);
	BOOST_TEST(!r.material.is_valid());
	BOOST_TEST(!ser(m).contains("material"));
	BOOST_TEST(!ser(m).contains("geometry"));
}

BOOST_AUTO_TEST_CASE(CameraDesc_DeserializeReadsAllFields)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"fov":60.0,"near_distance":0.5,"far_distance":500.0,
		"color_targets":["memory://rt/a.tex","memory://rt/b.tex"],
		"depth_target":"memory://rt/d.tex","tp_accum_target":"memory://rt/acc.tex","tp_reveal_target":"memory://rt/rev.tex"})"));
	BOOST_TEST(c.fov() == 60.0f);
	BOOST_TEST(c.near_distance() == 0.5f);
	BOOST_TEST(c.far_distance() == 500.0f);
	BOOST_REQUIRE(c.color_targets().size() == 2u);
	BOOST_TEST(c.color_targets()[1] == res::tag{ "memory://rt/b.tex" });
	BOOST_TEST(c.depth_target() == res::tag{ "memory://rt/d.tex" });
	BOOST_TEST(c.tp_accum_target() == res::tag{ "memory://rt/acc.tex" });
	BOOST_TEST(c.tp_reveal_target() == res::tag{ "memory://rt/rev.tex" });
}

// #1631: a viewport is optional, and a file without one is written without one.
BOOST_AUTO_TEST_CASE(CameraDesc_ViewportIsOptionalAndChecked)
{
	const auto read = [this](const char* text) {
		scn::camera_desc c;
		c.deserialize(*descs, parse(text));
		return c;
	};
	const scn::camera_desc given = read(R"({"viewport":[0,8,256,128]})");
	BOOST_TEST((given.viewport_rect() == glm::ivec4{ 0, 8, 256, 128 }));
	BOOST_TEST((reload(*descs, given).viewport_rect() == given.viewport_rect()));

	for (const char* wrong : { R"({"viewport":[0,0,0,128]})", R"({"viewport":[0,0,256,-1]})", R"({"viewport":[-1,0,256,128]})",
			R"({"viewport":[0,0,256]})", R"({"viewport":[0,0,256.5,128]})", R"({"viewport":"all"})", R"({"viewport":null})", R"({"fov":45.0})" }) {
		BOOST_TEST_CONTEXT(wrong) {
			const scn::camera_desc c = read(wrong);
			BOOST_TEST((c.viewport_rect() == glm::ivec4{ 0 }));
			BOOST_TEST(!ser(c).contains("viewport"));
		}
	}
}

BOOST_AUTO_TEST_CASE(CameraDesc_LegacySingleTextureBecomesFirstColorTarget)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"texture":"memory://rt/old.tex"})"));
	BOOST_REQUIRE(c.color_targets().size() == 1u);
	BOOST_TEST(c.color_targets()[0] == res::tag{ "memory://rt/old.tex" });
}

BOOST_AUTO_TEST_CASE(CameraDesc_ProtocolLessRenderTargetsNormalizeToMemory)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"color_targets":["__rt_color","memory://__rt_keep","rt/sub"],
		"depth_target":"__rt_depth","tp_accum_target":"__rt_acc","tp_reveal_target":"__rt_rev"})"));
	BOOST_REQUIRE(c.color_targets().size() == 3u);
	BOOST_TEST(c.color_targets()[0] == res::tag(res::tag::memory, "__rt_color"));
	BOOST_TEST(c.color_targets()[1] == res::tag{ "memory://__rt_keep" });
	BOOST_TEST(c.color_targets()[2] == res::tag(res::tag::memory, "rt/sub"));
	BOOST_TEST(c.depth_target() == res::tag(res::tag::memory, "__rt_depth"));
	BOOST_TEST(c.tp_accum_target() == res::tag(res::tag::memory, "__rt_acc"));
	BOOST_TEST(c.tp_reveal_target() == res::tag(res::tag::memory, "__rt_rev"));
	BOOST_TEST(c.depth_target().protocol() == "memory");
	BOOST_TEST(c.depth_target().name() == "__rt_depth");

	auto r = reload(*descs, c);
	BOOST_TEST(r.depth_target() == c.depth_target());
	BOOST_TEST(r.color_targets()[0] == c.color_targets()[0]);
	BOOST_TEST(ser(c).at("depth_target").as_string() == "memory://__rt_depth");
}

BOOST_AUTO_TEST_CASE(CameraDesc_LegacyProtocolLessTextureNormalizes)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"texture":"__rt_old"})"));
	BOOST_REQUIRE(c.color_targets().size() == 1u);
	BOOST_TEST(c.color_targets()[0] == res::tag(res::tag::memory, "__rt_old"));
}

BOOST_AUTO_TEST_CASE(CameraDesc_SerializeRoundTripsRenderSettings)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"fov":45.0,"near_distance":0.1,"far_distance":99.0,
		"color_targets":["memory://rt/a.tex"],"depth_target":"memory://rt/d.tex"})"));
	auto r = reload(*descs, c);
	BOOST_TEST(r.fov() == 45.0f);
	BOOST_TEST(r.far_distance() == 99.0f);
	BOOST_REQUIRE(r.color_targets().size() == 1u);
	BOOST_TEST(r.depth_target() == c.depth_target());
	BOOST_TEST(!ser(c).contains("tp_accum_target")); // invalid tags are omitted
}

// #545: the camera takes the transform of its node, camera_desc has none (a v1 file is migrated before it gets here).
BOOST_AUTO_TEST_CASE(CameraDesc_HasNoTransformOfItsOwn)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"fov":70,"transform":{"rotation":[0,90,0],"position":[1,2,3]}})"));
	BOOST_TEST(c.fov() == 70.0f);
	BOOST_TEST(!ser(c).contains("transform"));
	BOOST_TEST(!ser(reload(*descs, c)).contains("transform"));
}

BOOST_AUTO_TEST_CASE(CameraDesc_OverrideReplacesInheritedColorTargets)
{
	scn::camera_desc parent;
	parent.deserialize(*descs, parse(R"({"color_targets":["memory://rt/a.tex"]})"));
	scn::camera_desc child;
	parent.copy_to(child);
	child.deserialize(*descs, parse(R"({"color_targets":["memory://rt/b.tex"]})"));
	BOOST_REQUIRE(child.color_targets().size() >= 1u);
	BOOST_TEST(child.color_targets().size() == 1u);
}

BOOST_AUTO_TEST_CASE(CameraDesc_AcceptsIntegerNumbers)
{
	scn::camera_desc c;
	BOOST_CHECK_NO_THROW(c.deserialize(*descs, parse(R"({"fov":60})")));
}

BOOST_AUTO_TEST_CASE(CameraDesc_RenderLayersRoundTripAndTheDefaultsAreNotWritten)
{
	scn::camera_desc plain;
	plain.deserialize(*descs, parse(R"({"fov":60.0})"));
	BOOST_TEST(plain.layer() == 0);
	BOOST_TEST((plain.clear() == scn::camera_clear::all));
	BOOST_TEST((plain.projection() == scn::camera_projection::perspective));
	const auto written = ser(plain);
	// cameras saved before the fields existed stay byte-identical
	BOOST_TEST(!written.contains("layer"));
	BOOST_TEST(!written.contains("clear"));
	BOOST_TEST(!written.contains("projection"));
	BOOST_TEST(!written.contains("ortho_size"));

	scn::camera_desc overlay;
	overlay.deserialize(*descs, parse(R"({"layer":1,"clear":"depth","projection":"ortho","ortho_size":4})"));
	BOOST_TEST(overlay.layer() == 1);
	BOOST_TEST((overlay.clear() == scn::camera_clear::depth));
	BOOST_TEST((overlay.projection() == scn::camera_projection::ortho));
	BOOST_TEST(overlay.ortho_size() == 4.0f);
	const auto out = ser(overlay);
	BOOST_TEST(out.at("layer").as_int64() == 1);
	BOOST_TEST(out.at("clear").as_string() == "depth");
	BOOST_TEST(out.at("projection").as_string() == "ortho");
	const auto back = reload(*descs, overlay);
	BOOST_TEST(back.layer() == 1);
	BOOST_TEST((back.clear() == scn::camera_clear::depth));
	BOOST_TEST((back.projection() == scn::camera_projection::ortho));
	BOOST_TEST(back.ortho_size() == 4.0f);
	check_stable(*descs, overlay);

	scn::camera_desc none;
	none.deserialize(*descs, parse(R"({"clear":"none"})"));
	BOOST_TEST(ser(none).at("clear").as_string() == "none");
}

BOOST_AUTO_TEST_CASE(CameraDesc_NonIntegerLayerIsIgnoredAndOutOfRangeIsClamped)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"layer":2})"));
	c.deserialize(*descs, parse(R"({"layer":1.5})"));
	BOOST_TEST(c.layer() == 2);
	c.deserialize(*descs, parse(R"({"layer":100})"));
	BOOST_TEST(c.layer() == 16);
	c.deserialize(*descs, parse(R"({"layer":-100})"));
	BOOST_TEST(c.layer() == -16);
	c.deserialize(*descs, parse(R"({"layer":18446744073709551615})"));
	BOOST_TEST(c.layer() == 16);
}

BOOST_AUTO_TEST_CASE(CameraDesc_UnknownLayerWordsKeepTheCurrentValues)
{
	scn::camera_desc c;
	c.deserialize(*descs, parse(R"({"layer":2,"clear":"depth","projection":"ortho"})"));
	c.deserialize(*descs, parse(R"({"clear":"sideways","projection":7,"layer":"top"})"));
	BOOST_TEST(c.layer() == 2);
	BOOST_TEST((c.clear() == scn::camera_clear::depth));
	BOOST_TEST((c.projection() == scn::camera_projection::ortho));
}

// #131-b: the bytes of the camera as the generic serializer writes them (compact json::serialize); an f32 is the double of its
// shortest text since #1524.
BOOST_AUTO_TEST_CASE(CameraDesc_SerializedBytesMatchReference)
{
	BOOST_TEST(json::serialize(ser(scn::camera_desc{})) == R"({"fov":9E1,"near_distance":1E-4,"far_distance":1E3})");

	// Every field set, the keys of the W4 render settings written because they are not the defaults.
	scn::camera_desc full;
	full.deserialize(*descs, parse(R"({"__type":"camera_desc","__version":2,"fov":37.3,"near_distance":0.05,"far_distance":250.5,
		"color_targets":["memory://rt/a.tex","memory://rt/b.tex"],
		"depth_target":"memory://rt/d.tex","tp_accum_target":"memory://rt/acc.tex","tp_reveal_target":"memory://rt/rev.tex",
		"layer":-2,"clear":"none","projection":"ortho","ortho_size":4.5})"));
	BOOST_TEST(json::serialize(ser(full)) == R"({"fov":3.73E1,"near_distance":5E-2,"far_distance":2.505E2,)"
		R"("color_targets":["memory://rt/a.tex","memory://rt/b.tex"],"depth_target":"memory://rt/d.tex",)"
		R"("tp_accum_target":"memory://rt/acc.tex","tp_reveal_target":"memory://rt/rev.tex",)"
		R"("layer":-2,"clear":"none","projection":"ortho","ortho_size":4.5E0})");

	// A camera of the shipped files: no targets, no W4 keys.
	scn::camera_desc plain;
	plain.deserialize(*descs, parse(R"({"fov":60.0})"));
	BOOST_TEST(json::serialize(ser(plain)) == R"({"fov":6E1,"near_distance":1E-4,"far_distance":1E3})");

	// Only some of the W4 keys: "clear":"depth" alone, and layer alone.
	scn::camera_desc overlay;
	overlay.deserialize(*descs, parse(R"({"color_targets":["memory://rt/a.tex"],"layer":1,"clear":"depth"})"));
	BOOST_TEST(json::serialize(ser(overlay)) == R"({"fov":9E1,"near_distance":1E-4,"far_distance":1E3,)"
		R"("color_targets":["memory://rt/a.tex"],"layer":1,"clear":"depth"})");

	auto created = descs->create_instance("camera_desc", res::tag{});
	BOOST_TEST(json::serialize(ser(*created)) == json::serialize(ser(scn::camera_desc{})));
}

// #131-b: what reaches the .desc file goes through the desc_system writer.
BOOST_AUTO_TEST_CASE(CameraDesc_OnDiskTextMatchesReference)
{
	const auto on_disk = [this](const json::value& v) {
		std::ostringstream ss;
		descs->write_pretty_json(ss, v);
		return ss.str();
	};

	scn::camera_desc full;
	full.deserialize(*descs, parse(R"({"fov":37.3,"near_distance":0.05,"far_distance":250.5,
		"color_targets":["memory://rt/a.tex","memory://rt/b.tex"],"depth_target":"memory://rt/d.tex",
		"layer":-2,"clear":"none","projection":"ortho","ortho_size":4.5})"));
	BOOST_TEST(on_disk(ser(full)) == "{\n"
		"    \"fov\" : 37.3,\n"
		"    \"near_distance\" : 0.05,\n"
		"    \"far_distance\" : 250.5,\n"
		"    \"color_targets\" : [\"memory://rt/a.tex\", \"memory://rt/b.tex\"],\n"
		"    \"depth_target\" : \"memory://rt/d.tex\",\n"
		"    \"layer\" : -2,\n"
		"    \"clear\" : \"none\",\n"
		"    \"projection\" : \"ortho\",\n"
		"    \"ortho_size\" : 4.5\n"
		"}\n");
	BOOST_TEST(on_disk(ser(scn::camera_desc{})) == "{\n"
		"    \"fov\" : 90.0,\n"
		"    \"near_distance\" : 1e-04,\n"
		"    \"far_distance\" : 1000.0\n"
		"}\n");

	// the key order is the order of the members
	const json::object written = ser(full);
	std::vector<std::string> keys;
	for (const auto& member : written)
		keys.emplace_back(member.key());
	BOOST_TEST((keys == std::vector<std::string>{ "fov", "near_distance", "far_distance", "color_targets", "depth_target",
		"layer", "clear", "projection", "ortho_size" }));
}

// #131-b: every form the hand-written deserialize accepted or ignored.
BOOST_AUTO_TEST_CASE(CameraDesc_AcceptsLegacyAndMalformedForms)
{
	const scn::camera_desc def;

	// an unknown key, the legacy "texture" next to a missing "color_targets"
	scn::camera_desc legacy;
	legacy.deserialize(*descs, parse(R"({"__type":"camera_desc","unknown":[1,2],"fov":50,"texture":"memory://rt/old.tex"})"));
	BOOST_TEST(legacy.fov() == 50.0f);
	BOOST_REQUIRE(legacy.color_targets().size() == 1u);
	BOOST_TEST(legacy.color_targets()[0] == res::tag{ "memory://rt/old.tex" });
	const json::object legacy_out = ser(legacy);
	BOOST_TEST(!legacy_out.contains("texture"));
	BOOST_TEST(json::serialize(legacy_out.at("color_targets")) == R"(["memory://rt/old.tex"])");

	// "color_targets" wins over the legacy key
	scn::camera_desc both;
	both.deserialize(*descs, parse(R"({"texture":"memory://rt/old.tex","color_targets":["memory://rt/new.tex"]})"));
	BOOST_REQUIRE(both.color_targets().size() == 1u);
	BOOST_TEST(both.color_targets()[0] == res::tag{ "memory://rt/new.tex" });

	// invalid tags are not written, empty target lists neither
	scn::camera_desc tags;
	tags.deserialize(*descs, parse(R"({"depth_target":"memory://rt/d.tex"})"));
	const json::object tags_out = ser(tags);
	BOOST_TEST(tags_out.contains("depth_target"));
	BOOST_TEST(!tags_out.contains("color_targets"));
	BOOST_TEST(!tags_out.contains("tp_accum_target"));
	BOOST_TEST(!tags_out.contains("tp_reveal_target"));
	BOOST_TEST(!ser(def).contains("depth_target"));

	// a layer that is not an integer (even an integral double) keeps the current one, a clamp applies to integers only
	scn::camera_desc layered;
	layered.deserialize(*descs, parse(R"({"layer":5})"));
	for (const char* bad : { R"({"layer":3.0})", R"({"layer":1.5})", R"({"layer":"7"})", R"({"layer":null})", R"({"layer":true})", R"({"layer":[1]})" }) {
		layered.deserialize(*descs, parse(bad));
		BOOST_TEST_INFO(bad);
		BOOST_TEST(layered.layer() == 5);
	}
	layered.deserialize(*descs, parse(R"({"layer":2147483648})"));
	BOOST_TEST(layered.layer() == 16);
	layered.deserialize(*descs, parse(R"({"layer":-9223372036854775807})"));
	BOOST_TEST(layered.layer() == -16);

	// an unknown word, or a value that is not a string, keeps the current "clear" and "projection"
	scn::camera_desc words;
	words.deserialize(*descs, parse(R"({"clear":"none","projection":"ortho"})"));
	for (const char* bad : { R"({"clear":"sideways","projection":"sideways"})", R"({"clear":1,"projection":1})", R"({"clear":null,"projection":false})", R"({"clear":["all"],"projection":["perspective"]})" }) {
		words.deserialize(*descs, parse(bad));
		BOOST_TEST_INFO(bad);
		BOOST_TEST((words.clear() == scn::camera_clear::none));
		BOOST_TEST_INFO(bad);
		BOOST_TEST((words.projection() == scn::camera_projection::ortho));
	}

	// numbers may be integers; a value that is not a number keeps the current one
	scn::camera_desc numbers;
	numbers.deserialize(*descs, parse(R"({"fov":60,"near_distance":1,"far_distance":200,"ortho_size":3})"));
	BOOST_TEST(numbers.fov() == 60.0f);
	BOOST_TEST(numbers.near_distance() == 1.0f);
	BOOST_TEST(numbers.far_distance() == 200.0f);
	BOOST_TEST(numbers.ortho_size() == 3.0f);

	// the key of the legacy transform, of any shape, is an unknown key
	scn::camera_desc bad_transform;
	bad_transform.deserialize(*descs, parse(R"({"transform":5,"fov":45})"));
	BOOST_TEST(bad_transform.fov() == 45.0f);

	// more targets than the camera has slots keep the current ones
	scn::camera_desc many;
	many.deserialize(*descs, parse(R"({"color_targets":["memory://a"]})"));
	many.deserialize(*descs, parse(R"({"color_targets":["memory://1","memory://2","memory://3","memory://4","memory://5"]})"));
	BOOST_REQUIRE(many.color_targets().size() == 1u);
	BOOST_TEST(many.color_targets()[0] == res::tag{ "memory://a" });

	// the ortho_size written when it differs from the default, however slightly
	scn::camera_desc ortho;
	ortho.deserialize(*descs, parse(R"({"ortho_size":10.000001})"));
	BOOST_TEST(ser(ortho).contains("ortho_size") == (ortho.ortho_size() != def.ortho_size()));
}

BOOST_AUTO_TEST_CASE(CameraDesc_AssembleCopiesTheRenderLayersToTheComponent)
{
	scn::camera_desc desc;
	desc.deserialize(*descs, parse(R"({"layer":3,"clear":"none","projection":"ortho","ortho_size":8.0})"));
	entt::registry reg;
	const auto ent = reg.create();
	scn::assemble_camera(reg, ent, desc, "cam");
	const auto& cam = reg.get<scn::camera_component>(ent);
	BOOST_TEST(cam.layer == 3);
	BOOST_TEST((cam.clear == scn::camera_clear::none));
	BOOST_TEST((cam.projection == scn::camera_projection::ortho));
	BOOST_TEST(cam.ortho_size == 8.0f);
}

BOOST_AUTO_TEST_CASE(DescCopyTo_CopiesDataButNotIdentity)
{
	auto tag = put("cam.desc", R"({"__type":"camera_desc","fov":33.0})");
	auto cam = load<scn::camera_desc>(tag);
	scn::camera_desc other;
	cam->copy_to(other);
	BOOST_TEST(other.fov() == 33.0f);
	BOOST_TEST(!other.get_tag().is_valid()); // resource identity stays per instance
	BOOST_TEST(other.get_type() == cam->get_type());
}

// ---------------------------------------------------------------- desc adapter (what pin_resource / save use)

BOOST_AUTO_TEST_CASE(DescAdapter_SerializeThenDeserializeRoundTripsMaterialAndWorld)
{
	core::desc::desc_adapter_t adapter(*rs, *descs);
	// these two types write their own "__type", so the adapter output is directly reloadable
	for (const char* type : { "material_desc", "world_desc" }) {
		auto inst = descs->create_instance(type, tag_of("saved.desc"));
		auto bytes = adapter.serialize(tag_of("saved.desc"), inst);
		std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		BOOST_TEST_CONTEXT(type) {
			BOOST_TEST(json::parse(text).as_object().at("__type").as_string() == type);
			auto back = adapter.deserialize(tag_of("saved.desc"), bytes);
			BOOST_TEST(static_cast<desc::desc_base&>(*std::static_pointer_cast<desc::desc_base>(back)).get_type() == type);
		}
	}
}

BOOST_AUTO_TEST_CASE(DescAdapter_SerializeKeepsTypeForEveryDescType)
{
	core::desc::desc_adapter_t adapter(*rs, *descs);
	// shader_desc is a render desc, which the scene environment does not register.
	engine::render::register_render_descs(*descs);
	std::vector<std::string> missing;
	for (const char* type : { "prefab_desc", "world_desc", "level_desc", "anchor_desc", "camera_desc",
			"directional_light_desc", "skybox_desc", "mesh_node_desc", "object_desc", "bone_desc",
			"skinning_desc", "skin_weights_desc", "animation_controller_desc", "animated_node_desc",
			"animation_clip_desc", "animation_collection_desc", "material_desc", "shader_desc" }) {
		auto inst = descs->create_instance(type, tag_of("saved.desc"));
		auto bytes = adapter.serialize(tag_of("saved.desc"), inst);
		auto parsed = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
		if (!parsed.as_object().contains("__type")) missing.emplace_back(type);
	}
	std::string joined;
	for (auto& m : missing) joined += m + " ";
	BOOST_TEST(missing.empty(), "types whose adapter output has no __type: " << joined);
	engine::render::unregister_render_descs(*descs);
}

// ---------------------------------------------------------------- desc_system itself

BOOST_AUTO_TEST_CASE(DescSystem_CreateInstanceSetsTagAndType)
{
	auto inst = descs->create_instance("stat_desc", tag_of("x.desc"));
	BOOST_REQUIRE(inst);
	BOOST_TEST(inst->get_tag() == tag_of("x.desc"));
	BOOST_TEST(inst->get_type() == "stat_desc");
	BOOST_TEST(!descs->create_instance("not_registered", res::tag{}));
}

BOOST_AUTO_TEST_CASE(DescSystem_UnregisterRemovesFactoryAndComponentName)
{
	descs->register_component_desc<test_util::stat_desc>("stat_component_desc");
	const auto& names = descs->get_component_type_names();
	BOOST_TEST(std::ranges::count(names, "stat_component_desc") == 1);
	BOOST_TEST(std::ranges::count(names, "object_desc") == 0); // register_desc is not user-addable
	BOOST_TEST(std::ranges::count(names, "camera_desc") == 1);

	descs->unregister_desc("stat_component_desc");
	BOOST_TEST(std::ranges::count(descs->get_component_type_names(), "stat_component_desc") == 0);
	BOOST_TEST(!descs->create_instance("stat_component_desc", res::tag{}));
	BOOST_CHECK_NO_THROW(descs->unregister_desc("never_registered"));
}

BOOST_AUTO_TEST_CASE(DescSystem_MemTagIsDeterministicAndContentAddressed)
{
	auto owner = descs->create_instance("stat_desc", tag_of("owner.desc"));
	json::value a = json::parse(R"({"__type":"stat_desc","hp":1})");
	json::value b = json::parse(R"({"__type":"stat_desc","hp":2})");

	auto t1 = descs->make_mem_tag_deterministic(*owner, "field", a);
	auto t2 = descs->make_mem_tag_deterministic(*owner, "field", a);
	auto t3 = descs->make_mem_tag_deterministic(*owner, "field", b);
	auto t4 = descs->make_mem_tag_deterministic(*owner, "other", a);

	BOOST_TEST(t1 == t2);
	BOOST_TEST(!(t1 == t3));
	BOOST_TEST(!(t1 == t4));
	BOOST_TEST(t1.protocol() == "memory");
	BOOST_TEST(t1.extension() == "desc");
	BOOST_TEST(t1.string().find("overrides/owner/field_") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(DescSystem_GetFieldDescStoresInlineObjectOnceAndLoadsIt)
{
	auto owner = descs->create_instance("stat_desc", tag_of("owner.desc"));
	json::value inline_obj = json::parse(R"({"__type":"stat_desc","hp":12,"label":"inline"})");

	auto h1 = descs->get_field_desc<desc::desc_base>(*owner, inline_obj);
	auto h2 = descs->get_field_desc<desc::desc_base>(*owner, inline_obj);
	BOOST_REQUIRE(h1.get_sync());
	BOOST_TEST(static_cast<test_util::stat_desc&>(*h1.get_sync()).hp == 12);
	BOOST_TEST(h1.get_tag() == h2.get_tag());
	BOOST_TEST(ram->files.size() == 1u); // second call found it in the store and did not rewrite
}

BOOST_AUTO_TEST_CASE(DescSystem_GetFieldDescWithStringLoadsThatTag)
{
	auto tag = put("ref.desc", R"({"__type":"stat_desc","hp":3})");
	auto owner = descs->create_instance("stat_desc", res::tag{});
	auto h = descs->get_field_desc<desc::desc_base>(*owner, json::value(tag.string()));
	BOOST_TEST(h.get_tag() == tag);
	BOOST_TEST(static_cast<test_util::stat_desc&>(*h.get_sync()).hp == 3);
}

BOOST_AUTO_TEST_CASE(DescSystem_PrettyJsonParsesBackToTheSameValue)
{
	json::value v = json::parse(R"({"s":"quote \" and \\ and \n","n":[1,2.5,-3,true,false,null],
		"o":{"nested":{"deep":[{"a":1},{}],"empty_arr":[]},"e":{}}})");
	std::stringstream ss;
	descs->write_pretty_json(ss, v);
	auto text = ss.str();
	BOOST_TEST(text.find('\n') != std::string::npos);
	BOOST_TEST(text.back() == '\n');
	BOOST_TEST(json::value(json::parse(text)) == v);

	auto bytes = descs->serialize_to_bytes(v);
	std::string as_text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	BOOST_TEST(json::value(json::parse(as_text)) == v);
}

// ---------------------------------------------------------------- regression: #82 (save dropped the transform of a reference-only node)

BOOST_AUTO_TEST_CASE(WorldDesc_NodeReferencingAssetKeepsTransformOnSave)
{
	put("robot.desc", R"({"__type":"stat_desc","hp":5})");
	auto text = std::string(R"({"__type":"world_desc","__version":3,"name":"w","systems":[],"children":[
		{"__id":"00000000000000b1","name":"scene","transform":{"rotation":[-90,0,0],"position":[0,-1,-6],"scale":[0.1,0.1,0.1]},
			"components":{"scene":")") + tag_of("robot.desc").string() + R"("}}]})";

	scn::world_desc w;
	w.deserialize(*descs, parse_migrated(text, "world_desc"));
	auto out = ser(w);

	const auto& scene = out.at("children").as_array().at(0);
	BOOST_REQUIRE_MESSAGE(scene.is_object(), "a node is always an object");
	BOOST_TEST(scene.at("name").as_string() == "scene");
	const auto& tr = scene.as_object().at("transform").as_object();
	BOOST_TEST((json::value_to<glm::vec3>(tr.at("position")) == glm::vec3{ 0, -1, -6 }));
	BOOST_TEST((json::value_to<glm::vec3>(tr.at("rotation")) == glm::vec3{ -90, 0, 0 }));
	check_stable(*descs, w);
}

BOOST_AUTO_TEST_CASE(WorldDesc_IdentityReferenceNodeIsWrittenAsANodeWithAReferenceComponent)
{
	put("robot.desc", R"({"__type":"stat_desc","hp":5})");
	auto text = std::string(R"({"__type":"world_desc","__version":3,"name":"w","systems":[],"children":[
		{"__id":"00000000000000b1","name":"scene","components":{"scene":")") + tag_of("robot.desc").string() + R"("}}]})";

	scn::world_desc w;
	w.deserialize(*descs, parse_migrated(text, "world_desc"));
	const auto out = ser(w);
	const auto& scene = out.at("children").as_array().at(0).as_object();
	BOOST_TEST(scene.at("name").as_string() == "scene");
	BOOST_TEST(scene.at("components").at("scene").as_string() == tag_of("robot.desc").string());
	BOOST_TEST(!scene.contains("transform"));
	check_stable(*descs, w);
}

// ---------------------------------------------------------------- input_layer (#271)

BOOST_AUTO_TEST_CASE(WorldDesc_InputLayerRoundTripsAndTheDefaultIsNotWritten)
{
	scn::world_desc ui;
	ui.deserialize(*descs, parse(R"({"__type":"world_desc","name":"ui","systems":[],"input_layer":1,"children":[]})"));
	BOOST_TEST(ui.get_input_layer() == 1);
	auto out = ser(ui);
	BOOST_TEST(out.at("input_layer").as_int64() == 1);
	scn::world_desc back;
	back.deserialize(*descs, out);
	BOOST_TEST(back.get_input_layer() == 1);

	scn::world_desc plain;
	plain.deserialize(*descs, parse(R"({"__type":"world_desc","name":"w","systems":[],"children":[]})"));
	BOOST_TEST(plain.get_input_layer() == 0);
	BOOST_TEST(!ser(plain).contains("input_layer")); // levels saved before the field stay byte-identical
}

BOOST_AUTO_TEST_CASE(WorldDesc_InputStackRoundTripsAndAWorldWithoutOneStaysByteIdentical)
{
	scn::world_desc menu;
	menu.deserialize(*descs, parse(R"({"__type":"world_desc","name":"menu","systems":[],"input_stack":
		{"order":5,"active":false,"block_below":true,"text_keys":true,"keys":["ESCAPE","W"],"actions":["Jump"],"listen":["Fire"]},"children":[]})"));
	const auto& stack = menu.get_input_stack();
	BOOST_REQUIRE(stack.has_value());
	BOOST_TEST(stack->order.value_or(-1) == 5);
	BOOST_TEST(!stack->active);
	BOOST_TEST(stack->block_below);
	BOOST_TEST(stack->text_keys);
	BOOST_TEST(stack->keys.size() == 2u);
	BOOST_TEST(stack->actions.size() == 1u);
	BOOST_TEST(stack->listen.size() == 1u);
	scn::world_desc back;
	back.deserialize(*descs, ser(menu));
	BOOST_TEST((back.get_input_stack() == stack));

	scn::world_desc plain;
	plain.deserialize(*descs, parse(R"({"__type":"world_desc","name":"w","systems":[],"children":[]})"));
	BOOST_TEST(!plain.get_input_stack().has_value());
	BOOST_TEST(!ser(plain).contains("input_stack"));
}

BOOST_AUTO_TEST_CASE(WorldDesc_InputStackKeepsTheDefaultsOfAnEmptyObject_AndIgnoresWhatItDoesNotKnow)
{
	scn::world_desc empty;
	empty.deserialize(*descs, parse(R"({"__type":"world_desc","name":"w","systems":[],"input_stack":{},"children":[]})"));
	BOOST_REQUIRE(empty.get_input_stack().has_value());
	BOOST_TEST((*empty.get_input_stack() == scn::input_stack_desc{}));
	BOOST_TEST(ser(empty).contains("input_stack"));

	scn::world_desc odd;
	odd.deserialize(*descs, parse(R"({"__type":"world_desc","name":"w","systems":[],"children":[],
		"input_stack":{"nonsense":1,"order":"high","active":"yes","keys":"W","block_below":true}})"));
	BOOST_REQUIRE(odd.get_input_stack().has_value());
	BOOST_TEST(!odd.get_input_stack()->order.has_value());
	BOOST_TEST(odd.get_input_stack()->active);
	BOOST_TEST(odd.get_input_stack()->keys.empty());
	BOOST_TEST(odd.get_input_stack()->block_below);

	scn::world_desc not_an_object;
	not_an_object.deserialize(*descs, parse(R"({"__type":"world_desc","name":"w","systems":[],"children":[],"input_stack":3})"));
	BOOST_TEST(!not_an_object.get_input_stack().has_value());
}

// ---------------------------------------------------------------- material_desc (#131-c, #321)

namespace {

// What a material file reads and writes back: the bytes of the compact json (the pretty writer is the same for every desc).
struct material_io
{
	desc::desc_system& descs;

	scn::material_desc read(const char* text) const
	{
		scn::material_desc m;
		m.deserialize(descs, json::parse(text).as_object());
		return m;
	}

	std::string resave(const char* text) const { return json::serialize(ser(read(text))); }
};

}

// The two materials of core/res, header keys as they are on disk. The generic writer must give the bytes the hand-written
// one gave (desc_resave --check holds the files themselves).
BOOST_AUTO_TEST_CASE(MaterialDesc_ShippedFilesResaveToTheSameBytes)
{
	const material_io io{ *descs };
	BOOST_TEST(io.resave(R"({"__type":"material_desc","__version":3,"__guid":"f90d3c03-865c-4193-aa09-cb2f98315634",
		"defines":[],"samplers":[],"shader":"res://shaders/scene.shader.desc","queue":"opaque",
		"uniforms":{"albedo":[1.0,1.0,1.0,1.0],"emissive":[0.0,0.0,0.0,0.0]},"render_mode":"TRIANGLE"})")
		== R"({"defines":[],"samplers":[],"shader":"res://shaders/scene.shader.desc","queue":"opaque",)"
		R"("uniforms":{"albedo":[1E0,1E0,1E0,1E0],"emissive":[0E0,0E0,0E0,0E0]},"render_mode":"TRIANGLE"})");

	// #1461: the sky shader reads no uniforms, so its material has none and writes none.
	BOOST_TEST(io.resave(R"({"__type":"material_desc","__version":3,"defines":[],"samplers":["res://skybox/sky_texture_cubemap.desc"],
		"shader":"res://shaders/sky.shader.desc","queue":"opaque","render_mode":"TRIANGLE"})")
		== R"({"defines":[],"samplers":["res://skybox/sky_texture_cubemap.desc"],"shader":"res://shaders/sky.shader.desc",)"
		R"("queue":"opaque","render_mode":"TRIANGLE"})");
}

BOOST_AUTO_TEST_CASE(MaterialDesc_OnDiskTextMatchesTheShippedFile)
{
	std::ostringstream ss;
	descs->write_pretty_json(ss, ser(material_io{ *descs }.read(R"({"defines":[],"samplers":[],
		"shader":"res://shaders/scene.shader.desc",
		"queue":"opaque","uniforms":{"albedo":[1.0,1.0,1.0,1.0],"emissive":[0.0,0.0,0.0,0.0]},"render_mode":"TRIANGLE"})")));
	BOOST_TEST(ss.str() == "{\n"
		"    \"defines\" : [],\n"
		"    \"samplers\" : [],\n"
		"    \"shader\" : \"res://shaders/scene.shader.desc\",\n"
		"    \"queue\" : \"opaque\",\n"
		"    \"uniforms\" : {\n"
		"        \"albedo\" : [1.0, 1.0, 1.0, 1.0],\n"
		"        \"emissive\" : [0.0, 0.0, 0.0, 0.0]\n"
		"    },\n"
		"    \"render_mode\" : \"TRIANGLE\"\n"
		"}\n");
}

// What the model importer writes: a hole in the sampler slots is a null, the shader comes from the importer or the parent (so
// it is not set here and not written), shininess is a number of the file. The uniforms are written as they were read (#1461):
// an integer stays an integer.
BOOST_AUTO_TEST_CASE(MaterialDesc_ImporterFormKeepsTheSlotHoleAndNowKeepsShininess)
{
	const material_io io{ *descs };
	const char* imported = R"({"name":"mat","defines":["LIGHTS_ENABLED","USE_SPECULAR_MAP"],"samplers":[null,"res://spec.png"],
		"uniforms":{"albedo":[0.5,0.25,0.5,1],"emissive":[0,0,0,1],"shininess":16}})";
	const scn::material_desc m = io.read(imported);
	BOOST_TEST(m.samplers_textures.size() == 2u);
	BOOST_TEST(!m.samplers_textures[0].is_valid());
	BOOST_TEST(m.samplers_textures[1].string() == "res://spec.png");
	BOOST_REQUIRE(m.uniform_floats("shininess").has_value());
	BOOST_TEST((*m.uniform_floats("shininess") == std::vector<float>{ 16.0f }));

	const std::string written = json::serialize(ser(m));
	BOOST_TEST(written == R"({"defines":["LIGHTS_ENABLED","USE_SPECULAR_MAP"],"samplers":[null,"res://spec.png"],)"
		R"("queue":"opaque",)"
		R"("uniforms":{"albedo":[5E-1,2.5E-1,5E-1,1],"emissive":[0,0,0,1],"shininess":16},"render_mode":"TRIANGLE"})");
	// and a second round trip is a fixed point
	BOOST_TEST(io.resave(written.c_str()) == written);
}

// #321: shininess was read from uniforms but never written, so a changed value was lost on the next save. Since #1461 every
// value is written back as it was read, the default of the shader included; a value the material does not have is not.
BOOST_AUTO_TEST_CASE(MaterialDesc_ShininessIsWrittenWhenTheMaterialHasIt)
{
	const material_io io{ *descs };

	scn::material_desc changed;
	changed.set_uniform("albedo", json::array{ 1.0, 1.0, 1.0, 1.0 });
	changed.set_uniform("shininess", json::value(64.0));
	const json::object written = ser(changed);
	BOOST_REQUIRE(written.at("uniforms").as_object().if_contains("shininess"));
	BOOST_TEST(written.at("uniforms").at("shininess").to_number<double>() == 64.0);
	BOOST_REQUIRE(reload(*descs, changed).uniform_floats("shininess").has_value());
	BOOST_TEST((*reload(*descs, changed).uniform_floats("shininess") == std::vector<float>{ 64.0f }));
	// in the order they were set
	std::vector<std::string> keys;
	for (const auto& member : written.at("uniforms").as_object())
		keys.emplace_back(member.key());
	BOOST_TEST((keys == std::vector<std::string>{ "albedo", "shininess" }));

	scn::material_desc none;
	none.set_uniform("shininess", json::value(0.0));
	BOOST_TEST(ser(none).at("uniforms").as_object().if_contains("shininess") != nullptr);
	BOOST_REQUIRE(reload(*descs, none).uniform_floats("shininess").has_value());
	BOOST_TEST((*reload(*descs, none).uniform_floats("shininess") == std::vector<float>{ 0.0f }));

	// a material without values writes no uniforms; the shader's default (32) is written when the file has it
	BOOST_TEST(scn::material_desc{}.uniforms.empty());
	BOOST_TEST(!ser(scn::material_desc{}).contains("uniforms"));
	const json::object kept = ser(io.read(R"({"uniforms":{"shininess":32}})"));
	BOOST_REQUIRE(kept.at("uniforms").as_object().if_contains("shininess"));
	BOOST_TEST(kept.at("uniforms").at("shininess").is_int64());
	BOOST_TEST(kept.at("uniforms").at("shininess").as_int64() == 32);
	BOOST_TEST(io.read(R"({"uniforms":{"albedo":[1,1,1,1]}})").uniform("shininess") == nullptr); // the key is optional

	// a null takes a value away
	scn::material_desc removed = io.read(R"({"uniforms":{"shininess":8,"albedo":[1,1,1,1]}})");
	removed.deserialize(*descs, json::parse(R"({"uniforms":{"shininess":null}})").as_object());
	BOOST_TEST(removed.uniform("shininess") == nullptr);
	BOOST_TEST(removed.uniform("albedo") != nullptr);
}

// #1439: the alpha test of the opaque pass. A material without the key has none (the shader's default, 1, applies: the old
// rule, discard below full alpha), so no file changes; 0 turns the test off and is written.
BOOST_AUTO_TEST_CASE(MaterialDesc_AlphaCutoffIsWrittenOnlyWhenTheMaterialHasIt)
{
	const material_io io{ *descs };
	BOOST_TEST(scn::material_desc{}.uniform("alpha_cutoff") == nullptr);
	BOOST_TEST(io.read(R"({"uniforms":{"albedo":[1,1,1,1]}})").uniform("alpha_cutoff") == nullptr);
	BOOST_TEST(!ser(scn::material_desc{}).contains("uniforms"));

	for (const float cutoff : { 0.0f, 0.5f }) {
		BOOST_TEST_CONTEXT("cutoff " << cutoff) {
			scn::material_desc changed;
			changed.set_uniform("alpha_cutoff", json::value(cutoff));
			const json::object written = ser(changed);
			BOOST_REQUIRE(written.at("uniforms").as_object().if_contains("alpha_cutoff"));
			const std::optional<std::vector<float>> back = reload(*descs, changed).uniform_floats("alpha_cutoff");
			BOOST_REQUIRE(back.has_value());
			BOOST_TEST((*back == std::vector<float>{ cutoff }));
		}
	}
	scn::material_desc both;
	both.set_uniform("shininess", json::value(8.0));
	both.set_uniform("alpha_cutoff", json::value(0.25));
	const auto both_written = ser(both);
	std::vector<std::string> keys;
	for (const auto& member : both_written.at("uniforms").as_object())
		keys.emplace_back(member.key());
	BOOST_TEST((keys == std::vector<std::string>{ "shininess", "alpha_cutoff" }));

	// The range is the editor's: a file that holds more would discard everything, so the reader clamps it.
	const auto cutoff_of = [&](const char* text) {
		const std::optional<std::vector<float>> floats = io.read(text).uniform_floats("alpha_cutoff");
		BOOST_REQUIRE(floats.has_value());
		return *floats;
	};
	BOOST_TEST((cutoff_of(R"({"uniforms":{"alpha_cutoff":2.5}})") == std::vector<float>{ 1.0f }));
	BOOST_TEST((cutoff_of(R"({"uniforms":{"alpha_cutoff":-1}})") == std::vector<float>{ 0.0f }));
	const json::object clamped = ser(io.read(R"({"uniforms":{"alpha_cutoff":2.5}})"));
	BOOST_TEST(clamped.at("uniforms").at("alpha_cutoff").is_double());
	BOOST_TEST(clamped.at("uniforms").at("alpha_cutoff").as_double() == 1.0);
}

BOOST_AUTO_TEST_CASE(MaterialDesc_QueueReadsWordsAndNullAndWritesNullForNone)
{
	const material_io io{ *descs };
	const std::pair<const char*, scn::pass_queue> forms[] = {
		{ R"({"queue":"opaque"})", scn::pass_queue::OPAQUE },
		{ R"({"queue":"transparent"})", scn::pass_queue::TRANSPARENT },
		{ R"({"queue":"mix"})", scn::pass_queue::MIX },
		{ R"({"queue":null})", scn::pass_queue::NONE },
		{ R"({"queue":"bogus"})", scn::pass_queue::NONE }, // an unknown word was no queue
		{ R"({"queue":"OPAQUE"})", scn::pass_queue::NONE }, // the words are lower case
		{ R"({"queue":1})", scn::pass_queue::NONE },       // a number is not a word, even one that names an enumerator
		{ R"({"queue":true})", scn::pass_queue::NONE },
		{ R"({})", scn::pass_queue::OPAQUE },               // absent: the default stays
	};
	for (const auto& [text, expected] : forms) {
		BOOST_TEST_CONTEXT(text) BOOST_CHECK((io.read(text).queue == expected));
	}

	for (const char* word : { "opaque", "transparent", "mix" }) {
		const std::string text = std::string(R"({"queue":")") + word + R"("})";
		const json::object out = ser(io.read(text.c_str()));
		BOOST_TEST_CONTEXT(word) BOOST_TEST(out.at("queue").as_string() == word);
	}
	const json::object none = ser(io.read(R"({"queue":null})"));
	BOOST_REQUIRE(none.if_contains("queue"));
	BOOST_TEST(none.at("queue").is_null()); // an explicit null, not a missing key and not "NONE"
}

BOOST_AUTO_TEST_CASE(MaterialDesc_RenderModeUsesTheEnumeratorNames)
{
	const material_io io{ *descs };
	for (const char* name : { "TRIANGLE", "TRIANGLE_STRIP", "LINE", "LINE_STRIP", "POINT" }) {
		const std::string text = std::string(R"({"render_mode":")") + name + R"("})";
		BOOST_TEST_CONTEXT(name) BOOST_TEST(ser(io.read(text.c_str())).at("render_mode").as_string() == name);
	}
	BOOST_CHECK((io.read(R"({"render_mode":"BOGUS"})").render_mode == rnd::driver::RENDER_MODE::TRIANGLE));
	BOOST_CHECK((io.read(R"({"render_mode":"LINE_LOOP"})").render_mode == rnd::driver::RENDER_MODE::TRIANGLE));	// removed in R4
	BOOST_CHECK((io.read(R"({})").render_mode == rnd::driver::RENDER_MODE::TRIANGLE));
	BOOST_CHECK((io.read(R"({"render_mode":"POINT"})").render_mode == rnd::driver::RENDER_MODE::POINT));
}

// #1200: the shader is a reference to a .shader.desc, written only while it is set.
BOOST_AUTO_TEST_CASE(MaterialDesc_TheShaderIsWrittenOnlyWhileSetAndAnEmptyStringClearsIt)
{
	const material_io io{ *descs };
	for (const char* text : { R"({})", R"({"shader":""})" }) {
		const scn::material_desc m = io.read(text);
		BOOST_TEST_CONTEXT(text) {
			BOOST_TEST(!m.shader.is_valid());
			BOOST_TEST(!ser(m).contains("shader"));
		}
	}
	scn::material_desc m = io.read(R"({"shader":"res://a.shader.desc"})");
	BOOST_TEST(m.shader.get_tag().string() == "res://a.shader.desc");
	BOOST_TEST(ser(m).at("shader").as_string() == "res://a.shader.desc");
	m.deserialize(*descs, json::parse(R"({"shader":""})").as_object());
	BOOST_TEST(!m.shader.is_valid());
	// a sampler that is not a string is an empty slot
	const scn::material_desc slots = io.read(R"({"samplers":[1,"res://a.png",null]})");
	BOOST_REQUIRE_EQUAL(slots.samplers_textures.size(), 3u);
	BOOST_TEST(!slots.samplers_textures[0].is_valid());
	BOOST_TEST(slots.samplers_textures[1].string() == "res://a.png");
	BOOST_TEST(!slots.samplers_textures[2].is_valid());
}

// The members the file never had are neither read nor written, but a copy of the desc (a prefab layer) carries them. Since
// #1461 a value of "uniforms" named ambient or specular is a value by name like any other: kept and written back (a name the
// shader does not declare is kept, owner's answer 2), and it does not reach the members.
BOOST_AUTO_TEST_CASE(MaterialDesc_UniformsNamedAmbientAndSpecularAreValuesByName_AndTheMembersSurviveACopy)
{
	const material_io io{ *descs };
	const scn::material_desc m = io.read(R"({"uniforms":{"ambient":[0,1,0,1],"specular":[0,0,1,1]}})");
	BOOST_CHECK((m.ambient == ds::color(1.0f)));
	BOOST_CHECK((m.specular == ds::color(1.0f)));
	const json::object out = ser(m);
	BOOST_TEST(out.at("uniforms") == json::parse(R"({"ambient":[0,1,0,1],"specular":[0,0,1,1]})"));
	BOOST_TEST(!out.contains("ambient"));
	BOOST_TEST(!out.contains("specular"));

	scn::material_desc source;
	source.ambient = ds::color(0.25f);
	source.specular = ds::color(0.5f);
	source.set_uniform("shininess", json::value(8.0));
	scn::material_desc target;
	source.copy_to(target);
	BOOST_CHECK((target.ambient == ds::color(0.25f)));
	BOOST_CHECK((target.specular == ds::color(0.5f)));
	BOOST_TEST((target.uniforms == source.uniforms));
}

// A damaged value does not take what the material has (a parent's value): it is a warning and the value stays. A damaged
// value of a name the material has nothing for is kept as read, without numbers: the material compiler takes the shader's
// default. A "uniforms" that is no object keeps what the material has.
BOOST_AUTO_TEST_CASE(MaterialDesc_ADamagedValueKeepsWhatTheMaterialHas)
{
	scn::material_desc m;
	m.set_uniform("albedo", json::array{ 0.5, 0.5, 0.5, 0.5 });
	m.set_uniform("emissive", json::array{ 0, 0, 0, 1 });
	m.deserialize(*descs, json::parse(R"({"uniforms":{"albedo":"red","emissive":[1,2,3,4,5],"shininess":"hard"},"defines":3})").as_object());
	BOOST_REQUIRE(m.uniform_floats("albedo").has_value());
	BOOST_TEST((*m.uniform_floats("albedo") == std::vector<float>{ 0.5f, 0.5f, 0.5f, 0.5f }));
	BOOST_REQUIRE(m.uniform_floats("emissive").has_value());
	BOOST_TEST((*m.uniform_floats("emissive") == std::vector<float>{ 0.f, 0.f, 0.f, 1.f }));
	BOOST_REQUIRE(m.uniform("shininess"));
	BOOST_TEST(*m.uniform("shininess") == json::value("hard"));
	BOOST_TEST(!m.uniform_floats("shininess").has_value());
	BOOST_TEST(m.defines.empty());

	scn::material_desc not_an_object;
	not_an_object.set_uniform("albedo", json::array{ 0.5, 0.5, 0.5, 0.5 });
	not_an_object.deserialize(*descs, json::parse(R"({"uniforms":3})").as_object());
	BOOST_REQUIRE(not_an_object.uniform_floats("albedo").has_value());
	BOOST_TEST((*not_an_object.uniform_floats("albedo") == std::vector<float>{ 0.5f, 0.5f, 0.5f, 0.5f }));

	// the numbers of a value: one for a number, the elements of an array of 1 to 4 numbers
	BOOST_TEST((*rnd::uniform_numbers(json::value(2)) == std::vector<float>{ 2.0f }));
	BOOST_TEST((*rnd::uniform_numbers(json::parse("[1,0.5]")) == std::vector<float>{ 1.0f, 0.5f }));
	BOOST_TEST(!rnd::uniform_numbers(json::parse("[]")).has_value());
	BOOST_TEST(!rnd::uniform_numbers(json::parse("[1,2,3,4,5]")).has_value());
	BOOST_TEST(!rnd::uniform_numbers(json::parse("[1,\"a\"]")).has_value());
}

// The declaration of the schema: the keys (the file), the policies (what is written when), the enums.
BOOST_AUTO_TEST_CASE(MaterialDesc_SchemaDeclaresTheKeysAndThePolicies)
{
	const desc::type_schema* schema = descs->find_schema(scn::material_desc::__type);
	BOOST_REQUIRE(schema);
	using wp = desc::write_policy;
	struct expected { const char* name; const char* key; desc::field_kind kind; wp write; };
	const expected fields[] = {
		{ "defines", "/defines", desc::field_kind::array, wp::always },
		{ "samplers_textures", "/samplers", desc::field_kind::custom, wp::always },
		{ "sampler_uv_rects", "/sampler_uv_rects", desc::field_kind::custom, wp::if_valid },
		{ "shader", "/shader", desc::field_kind::desc_ref, wp::if_valid },
		{ "queue", "/queue", desc::field_kind::enumeration, wp::null_if_empty },
		{ "uniforms", "/uniforms", desc::field_kind::custom, wp::if_valid },
		{ "render_mode", "/render_mode", desc::field_kind::enumeration, wp::always },
	};
	BOOST_REQUIRE_EQUAL(schema->fields.size(), std::size(fields));
	for (std::size_t i = 0; i < std::size(fields); ++i) {
		BOOST_TEST_CONTEXT(fields[i].name) {
			BOOST_TEST(schema->fields[i].name == fields[i].name);
			BOOST_TEST(schema->fields[i].key == fields[i].key);
			BOOST_CHECK(schema->fields[i].kind == fields[i].kind);
			BOOST_CHECK(schema->fields[i].write == fields[i].write);
		}
	}
	BOOST_TEST(schema->fields[3].ref_type == "shader_desc");
	// #1461: the values by name are one field; no key below it is a field of the schema
	BOOST_CHECK(schema->find_field("/uniforms/albedo") == nullptr);
	BOOST_CHECK(schema->find_field("/uniforms/shininess") == nullptr);

	const desc::enum_schema* queue = descs->schemas().find_enum("pass_queue");
	BOOST_REQUIRE(queue);
	BOOST_REQUIRE(queue->null_value);
	BOOST_TEST(*queue->null_value == static_cast<std::int64_t>(scn::pass_queue::NONE));
	BOOST_REQUIRE(queue->fallback);
	BOOST_TEST(*queue->fallback == static_cast<std::int64_t>(scn::pass_queue::NONE));
	BOOST_CHECK(queue->find("opaque") != nullptr);
	BOOST_CHECK(queue->find("OPAQUE") == nullptr);

	const desc::enum_schema* mode = descs->schemas().find_enum("render_mode");
	BOOST_REQUIRE(mode);
	BOOST_REQUIRE(mode->fallback);
	BOOST_TEST(*mode->fallback == static_cast<std::int64_t>(rnd::driver::RENDER_MODE::TRIANGLE));
	BOOST_TEST(mode->items.size() == 5u);
}

// ---------------------------------------------------------------- a file with a __parent resaves as one (#812)

namespace {

constexpr const char* BASE_MATERIAL = R"({"__type":"material_desc","defines":[],"samplers":[],"shader":"res://shaders/scene.shader.desc",
	"queue":"opaque",
	"uniforms":{"albedo":[1.0,1.0,1.0,1.0],"emissive":[0.0,0.0,0.0,0.0]},"render_mode":"TRIANGLE"})";

struct parent_fixture : roundtrip_fixture
{
	std::shared_ptr<desc::desc_base> loaded(const res::tag& tag)
	{
		auto handle = rs->require_sync<desc::desc_base>(tag);
		pump();
		return handle.get_sync();
	}

	// What desc_resave writes for the file at `tag`.
	json::object resave(const res::tag& tag)
	{
		const auto desc = loaded(tag);
		BOOST_REQUIRE(desc);
		const auto bytes = adapter.serialize(tag, desc);
		return json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).as_object();
	}

	// The keys of `saved` besides the header ("__type", "__version", "__guid", "__parent").
	static std::vector<std::string> own_keys(const json::object& saved)
	{
		std::vector<std::string> keys;
		for (const auto& member : saved) {
			if (!member.key().starts_with("__")) keys.emplace_back(member.key());
		}
		return keys;
	}

	// Read again on top of its parent, the saved file is the desc it was saved from.
	void check_reads_back(const res::tag& tag, const json::object& saved, std::string_view again_name)
	{
		const auto again = loaded(put(again_name, json::serialize(saved)));
		BOOST_REQUIRE(again);
		BOOST_TEST(json::value(ser(*again)) == json::value(ser(*loaded(tag))));
	}

	json::object serialized_by_adapter(const res::tag& tag, const std::shared_ptr<desc::desc_base>& desc)
	{
		const auto bytes = adapter.serialize(tag, desc);
		return json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).as_object();
	}

	core::desc::desc_adapter_t adapter{ *rs, *descs };
};

class resave_unit_desc : public desc::schema_desc<resave_unit_desc>
{
public:
	static constexpr std::string_view __type = "resave_unit";

	int hp = 0;
	std::optional<std::string> label;
	std::map<std::string, int> tags;

	BOOST_DESCRIBE_CLASS(resave_unit_desc, (), (hp, label, tags), (), ())
};

// A desc whose file cannot take back a value of its parent (a null is ignored): no form with __parent reads back.
struct sticky_desc : desc::desc_base
{
	static constexpr std::string_view __type = "resave_sticky_desc";
	std::optional<int> value;

	void copy_to(desc::desc_base& other) const override { copy_to_same(*this, other); }
	void deserialize(desc::desc_system&, const json::object& obj) override
	{
		if (const auto* v = obj.if_contains("value"); v && v->is_int64()) value = static_cast<int>(v->as_int64());
	}
	void serialize(json::object& obj) const override
	{
		if (value) obj["value"] = *value;
	}
};

}

BOOST_FIXTURE_TEST_CASE(AMaterialWithAParent_ResavesItsParentAndOnlyItsOwnFields, parent_fixture)
{
	put("base.mat.desc", BASE_MATERIAL);
	const auto child = put("own.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/base.mat.desc","queue":"transparent"})");

	const json::object saved = resave(child);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.mat.desc");
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "queue" }));
	BOOST_TEST(saved.at("queue").as_string() == "transparent");
	check_reads_back(child, saved, "own.mat.again.desc");
}

// #1623: a material that takes its parent's uv rects away says so with a null: without the key they would come back.
BOOST_FIXTURE_TEST_CASE(AMaterialThatDropsItsParentsUvRects_ResavesThemAsANull, parent_fixture)
{
	put("atlas.mat.desc", R"({"__type":"material_desc","samplers":["memory://t/a.txm.desc"],"sampler_uv_rects":[[0.5,0,0.5,1]]})");
	const auto same = put("same.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/atlas.mat.desc","queue":"transparent"})");
	const json::object kept = resave(same);
	BOOST_TEST((own_keys(kept) == std::vector<std::string>{ "queue" }));
	const auto inherited = std::dynamic_pointer_cast<scn::material_desc>(loaded(same));
	BOOST_REQUIRE(inherited);
	BOOST_REQUIRE(inherited->sampler_uv_rects.size() == 1u);
	BOOST_TEST(inherited->sampler_uv_rects[0].x == 0.5f);

	const auto whole = put("whole.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/atlas.mat.desc","sampler_uv_rects":null})");
	const json::object saved = resave(whole);
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "sampler_uv_rects" }));
	BOOST_TEST(saved.at("sampler_uv_rects").is_null());
	check_reads_back(whole, saved, "whole.mat.again.desc");
}

// A type of a module (a described schema; a runtime schema cannot hold a map): a map key the file removes from the parent's is
// a null, an optional field reset stays reset, and a map key both have the same is not written.
BOOST_FIXTURE_TEST_CASE(ASchemaTypeWithAParent_ResavesMapRemovalsAndResetsAgainstTheParent, parent_fixture)
{
	descs->register_desc<resave_unit_desc>(resave_unit_desc::__type);
	put("base.unit.desc", R"({"__type":"resave_unit","hp":5,"label":"parent","tags":{"a":1,"b":2}})");
	const auto child = put("own.unit.desc",
		R"({"__type":"resave_unit","__parent":"memory://t/base.unit.desc","hp":7,"label":null,"tags":{"b":null,"c":3}})");

	const json::object saved = resave(child);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.unit.desc");
	BOOST_TEST(saved.at("hp").as_int64() == 7);
	BOOST_REQUIRE(saved.contains("tags"));
	BOOST_TEST((saved.at("tags") == json::parse(R"({"b":null,"c":3})")));
	// Reset: the file says null, as without the key the parent's "parent" would come back.
	BOOST_REQUIRE(saved.contains("label"));
	BOOST_TEST(saved.at("label").is_null());
	check_reads_back(child, saved, "own.unit.again.desc");
}

BOOST_FIXTURE_TEST_CASE(ALevelWithAParent_ResavesItsParentAndOnlyItsOwnFields, parent_fixture)
{
	put("base.level.desc", R"({"__type":"level_desc","name":"base","worlds":[{"__type":"world_desc"}]})");
	const auto child = put("own.level.desc", R"({"__type":"level_desc","__parent":"memory://t/base.level.desc","name":"own"})");

	const json::object saved = resave(child);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.level.desc");
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "name" }));
	BOOST_TEST(saved.at("name").as_string() == "own");
	check_reads_back(child, saved, "own.level.again.desc");
}

// Nothing of its own: only the header and __parent.
BOOST_FIXTURE_TEST_CASE(AFileThatOnlyNamesItsParent_ResavesAsOnlyItsParent, parent_fixture)
{
	put("base.mat.desc", BASE_MATERIAL);
	const auto child = put("same.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/base.mat.desc"})");

	const json::object saved = resave(child);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.mat.desc");
	BOOST_TEST(own_keys(saved).empty());
	check_reads_back(child, saved, "same.mat.again.desc");
}

// A chain of three: the grandchild names its parent, not the root, and writes only what differs from its parent.
BOOST_FIXTURE_TEST_CASE(AGrandchild_ResavesAgainstItsOwnParent, parent_fixture)
{
	put("base.mat.desc", BASE_MATERIAL);
	put("mid.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/base.mat.desc","queue":"transparent"})");
	const auto leaf = put("leaf.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/mid.mat.desc","defines":["LEAF"]})");

	const json::object saved = resave(leaf);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/mid.mat.desc");
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "defines" }));
	check_reads_back(leaf, saved, "leaf.mat.again.desc");
	BOOST_TEST(loaded(leaf)->get_type() == "material_desc");
	BOOST_TEST(ser(*loaded(leaf)).at("queue").as_string() == "transparent");
}

// The world adapter writes a world with a __parent the same way.
BOOST_FIXTURE_TEST_CASE(AWorldWithAParent_ResavesThroughTheWorldAdapter, parent_fixture)
{
	const auto base = put("base.world.desc", R"({"__type":"world_desc","name":"w","systems":["a","b"]})");
	const auto parent = loaded(base);
	BOOST_REQUIRE(parent);
	const auto tag = tag_of("own.world.desc");
	const auto world = std::dynamic_pointer_cast<scn::world_desc>(descs->create_instance(scn::world_desc::__type, tag));
	BOOST_REQUIRE(world);
	parent->copy_to(*world);
	world->set_parent(base);
	world->set_systems({ "a", "c" });

	const scn::worldwrap_adapter worlds(*rs, *descs);
	const auto bytes = worlds.serialize(tag, world);
	const json::object saved = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).as_object();
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.world.desc");
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "systems" }));
	BOOST_TEST((saved.at("systems") == json::parse(R"(["a","c"])")));
}

// The parent does not load (gone, renamed, broken): the file still needs it, so __parent stays, with every field written.
BOOST_FIXTURE_TEST_CASE(AParentThatDoesNotLoad_KeepsTheParent_AndWritesEveryField, parent_fixture)
{
	const auto tag = tag_of("orphan.mat.desc");
	const auto material = descs->create_instance("material_desc", tag);
	BOOST_REQUIRE(material);
	material->set_parent(tag_of("missing.mat.desc"));

	const json::object saved = serialized_by_adapter(tag, material);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/missing.mat.desc");
	BOOST_TEST((own_keys(saved) == own_keys(ser(*material))));
}

// The parent loads but no form with __parent reads back the same: the result is written whole, without __parent.
BOOST_FIXTURE_TEST_CASE(NoFormThatReadsBack_WritesTheResultWhole_WithoutTheParent, parent_fixture)
{
	descs->register_desc<sticky_desc>(sticky_desc::__type);
	const auto base = put("base.sticky.desc", R"({"__type":"resave_sticky_desc","value":3})");
	const auto parent = loaded(base);
	BOOST_REQUIRE(parent);
	const auto tag = tag_of("own.sticky.desc");
	const auto own = std::dynamic_pointer_cast<sticky_desc>(descs->create_instance(sticky_desc::__type, tag));
	BOOST_REQUIRE(own);
	parent->copy_to(*own);
	own->set_parent(base);
	own->value.reset();

	const json::object saved = serialized_by_adapter(tag, own);
	BOOST_TEST(!saved.contains("__parent"));
	BOOST_TEST(!saved.contains("value"));
	BOOST_TEST(saved.at("__type").as_string() == sticky_desc::__type);
}

// "Save what you see" (#812): the parent changed on disk after the child was read; the child saves the values it shows,
// so what it took from the old parent is written as its own.
BOOST_FIXTURE_TEST_CASE(AParentChangedAfterTheChildWasRead_TheChildSavesWhatItShows, parent_fixture)
{
	const auto base = put("base.mat.desc", BASE_MATERIAL);
	const auto child = put("own.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/base.mat.desc","queue":"transparent"})");
	const auto shown = loaded(child);
	BOOST_REQUIRE(shown);

	std::string changed{ BASE_MATERIAL };
	const std::string from = "res://shaders/scene.shader.desc";
	changed.replace(changed.find(from), from.size(), "res://shaders/other.shader.desc");
	put("base.mat.desc", changed);
	rs->signal_changed(base);
	pump();
	BOOST_REQUIRE(ser(*loaded(base)).at("shader").as_string() == "res://shaders/other.shader.desc");

	const json::object saved = serialized_by_adapter(child, shown);
	BOOST_TEST(saved.at("__parent").as_string() == "memory://t/base.mat.desc");
	BOOST_TEST((own_keys(saved) == std::vector<std::string>{ "shader", "queue" }));
	BOOST_TEST(saved.at("shader").as_string() == "res://shaders/scene.shader.desc");
}

BOOST_AUTO_TEST_SUITE_END()
