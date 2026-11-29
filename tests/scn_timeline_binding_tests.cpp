#include <boost/test/unit_test.hpp>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Binding a timeline to the fields it animates (#1472 PR 2, EPIC-83 section 6): offsets of C++ members, the slot a track
// writes through (in place, or one field patched for an enum or a tag), parked tracks and when they look again, the
// pseudo-component transform.

namespace binding_test
{
	struct inner
	{
		float x = 0.0f;
		glm::vec4 c{ 0.0f };
	};

	struct probe
	{
		std::string s;
		float a = 0.0f;
		std::optional<float> maybe;
		glm::vec3 v{ 0.0f };
		inner n;
		std::vector<float> list;
		glm::vec4 tint{ 0.0f };
	};

	struct spin
	{
		std::string label;
		float speed = 0.0f;
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		bool on = false;
		std::optional<float> maybe;
		res::tag icon;
	};

	BOOST_DESCRIBE_STRUCT(inner, (), (x, c))
	BOOST_DESCRIBE_STRUCT(probe, (), (s, a, maybe, v, n, list, tint))
	BOOST_DESCRIBE_STRUCT(spin, (), (label, speed, rotation, on, maybe, icon))
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<binding_test::probe> = attrs(f("n").ref("binding_test.inner"));
}

namespace
{
	namespace json = boost::json;
	using binding_test::spin;

	std::uint32_t offset_in(const void* object, const void* member)
	{
		return static_cast<std::uint32_t>(static_cast<const std::byte*>(member) - static_cast<const std::byte*>(object));
	}

	struct update_counter
	{
		int count = 0;
		void on_update(entt::registry&, entt::entity) { ++count; }
	};

	scn::timeline_track track_of(std::string component, std::string path, scn::timeline_value_type type, std::vector<float> times)
	{
		scn::timeline_track track;
		track.component = std::move(component);
		track.path = std::move(path);
		track.type = type;
		track.times = std::move(times);
		return track;
	}

	struct binding_fixture
	{
		binding_fixture()
		{
			scn::node_index::get(reg);
			scn::register_engine_components(catalog);
			catalog.add<spin>("test.spin", desc::bind_described<spin>("test.spin", 1, desc::schema_kind::component));
			root = reg.create();
			reg.emplace<scn::node_id_component>(root, scn::node_id_component{ { 1 } });
			timeline.duration = 1.0f;
		}

		scn::timeline_bind_context context()
		{
			scn::timeline_bind_context ctx;
			ctx.registry = &reg;
			ctx.root = root;
			ctx.timeline = &timeline;
			ctx.catalog = &catalog;
			ctx.layer_generation = generation;
			return ctx;
		}

		entt::entity spawn_child(std::uint64_t id)
		{
			const entt::entity child = reg.create();
			reg.emplace<scn::node_id_component>(child, scn::node_id_component{ { 1, id } });
			return child;
		}

		entt::registry reg;
		scn::component_catalog catalog;
		scn::timeline_desc timeline;
		entt::entity root = entt::null;
		std::uint64_t generation = 0;
	};
}

BOOST_AUTO_TEST_SUITE(DescFieldOffsets)

BOOST_AUTO_TEST_CASE(OnlyPlainMembersHaveAnOffset_ANestedOneSumsTheWay)
{
	const auto binding = desc::bind_described<binding_test::probe>("binding_test.probe", 1, desc::schema_kind::component);
	const binding_test::probe object;

	const desc::resolved_field a = desc::resolve_field(*binding, "/a");
	BOOST_TEST(a.reason.empty());
	BOOST_TEST((a.kind == desc::field_kind::f32));
	BOOST_TEST(a.offset == offset_in(&object, &object.a));

	const desc::resolved_field x = desc::resolve_field(*binding, "/n/x");
	BOOST_TEST(x.reason.empty());
	BOOST_TEST(x.offset == offset_in(&object, &object.n.x));
	BOOST_TEST(desc::resolve_field(*binding, "/n/c").offset == offset_in(&object, &object.n.c));

	const desc::resolved_field tint = desc::resolve_field(*binding, "/tint");
	BOOST_TEST((tint.kind == desc::field_kind::vec4));
	BOOST_TEST(tint.offset == offset_in(&object, &object.tint));

	BOOST_TEST(desc::resolve_field(*binding, "/maybe").offset == desc::k_not_animatable);
	BOOST_TEST(desc::resolve_field(*binding, "/s").offset == desc::k_not_animatable);
	BOOST_TEST(desc::resolve_field(*binding, "/list").offset == desc::k_not_animatable);
	BOOST_TEST(desc::resolve_field(*binding, "/list/0").reason.find("inside a list") != std::string::npos);
	BOOST_TEST(!desc::resolve_field(*binding, "/nope").reason.empty());
	BOOST_TEST(!desc::resolve_field(*binding, "/a/b").reason.empty());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(ScnTimelineBindingTests, binding_fixture)

BOOST_AUTO_TEST_CASE(AFloatAndAQuat_AreWrittenInPlace_WithoutOnUpdate)
{
	spin& value = reg.emplace<spin>(root);
	update_counter updates;
	reg.on_update<spin>().connect<&update_counter::on_update>(updates);

	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	scn::timeline_track rotation = track_of("test.spin", "/rotation", scn::timeline_value_type::quat, { 0.0f, 1.0f });
	const float half = std::sqrt(0.5f);
	rotation.values = { 1.0f, 0.0f, 0.0f, 0.0f, half, 0.0f, 0.0f, half };
	timeline.tracks = { speed, rotation };

	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(scn::live_tracks(*bound) == 2u);

	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(value.speed == 5.0f, boost::test_tools::tolerance(1e-5f));
	scn::apply_timeline(*bound, context(), 1.0f);
	BOOST_TEST(value.rotation.w == half, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(value.rotation.z == half, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(value.rotation.x == 0.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(updates.count == 0);
}

BOOST_AUTO_TEST_CASE(AnEnumTrack_PatchesItsField_OnlyWhenTheKeyChanges)
{
	reg.emplace<scn::camera_component>(root);
	update_counter updates;
	reg.on_update<scn::camera_component>().connect<&update_counter::on_update>(updates);

	scn::timeline_track projection = track_of("scn.camera", "/projection", scn::timeline_value_type::enum_, { 0.0f, 0.5f });
	projection.enums = { "perspective", "ortho" };
	timeline.tracks = { projection };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.1f);
	scn::apply_timeline(*bound, context(), 0.2f);
	BOOST_TEST(updates.count == 1);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::perspective));
	scn::apply_timeline(*bound, context(), 0.7f);
	scn::apply_timeline(*bound, context(), 0.9f);
	BOOST_TEST(updates.count == 2);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));
}

BOOST_AUTO_TEST_CASE(AnEnumTrack_ChangesOnlyItsField)
{
	scn::camera_component& camera = reg.emplace<scn::camera_component>(root);
	camera.wireframe = true;
	camera.fov = 60.0f;
	scn::timeline_track projection = track_of("scn.camera", "/projection", scn::timeline_value_type::enum_, { 0.0f, 0.5f });
	projection.enums = { "perspective", "ortho" };
	timeline.tracks = { projection };
	auto bound = scn::bind_timeline(context());

	scn::apply_timeline(*bound, context(), 0.1f);
	scn::apply_timeline(*bound, context(), 0.9f);
	const scn::camera_component& after = reg.get<scn::camera_component>(root);
	BOOST_TEST((after.projection == scn::camera_projection::ortho));
	BOOST_TEST(after.wireframe);
	BOOST_TEST(after.fov == 60.0f);
}

BOOST_AUTO_TEST_CASE(ATagTrack_RaisesOnUpdate_OnlyWhenTheKeyChanges)
{
	reg.emplace<scn::geometry_component>(root);
	update_counter updates;
	reg.on_update<scn::geometry_component>().connect<&update_counter::on_update>(updates);
	scn::timeline_track geometry = track_of("scn.geometry", "/geom_tag", scn::timeline_value_type::tag, { 0.0f, 0.5f });
	geometry.tags = { res::tag{ "res://meshes/a.geom.desc" }, res::tag{ "res://meshes/b.geom.desc" } };
	timeline.tracks = { geometry };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.6f);
	updates.count = 0;
	scn::apply_timeline(*bound, context(), 0.7f);
	scn::apply_timeline(*bound, context(), 0.8f);
	BOOST_TEST(updates.count == 0);
	scn::apply_timeline(*bound, context(), 0.2f);
	BOOST_TEST(updates.count == 1);
	BOOST_TEST(reg.get<scn::geometry_component>(root).geom_tag.view() == "res://meshes/a.geom.desc");
}

BOOST_AUTO_TEST_CASE(ATagTrack_WritesTheTagOfTheKey)
{
	reg.emplace<spin>(root);
	scn::timeline_track icon = track_of("test.spin", "/icon", scn::timeline_value_type::tag, { 0.0f, 0.5f });
	icon.tags = { res::tag{ "res://icons/a.png" }, res::tag{ "res://icons/b.png" } };
	timeline.tracks = { icon };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.75f);
	BOOST_TEST(reg.get<spin>(root).icon.view() == "res://icons/b.png");
	scn::apply_timeline(*bound, context(), 0.1f);
	BOOST_TEST(reg.get<spin>(root).icon.view() == "res://icons/a.png");
}

BOOST_AUTO_TEST_CASE(ABadAddress_IsABindError_AndTheTrackStaysOff)
{
	reg.emplace<spin>(root);
	scn::timeline_track no_component = track_of("test.nope", "/speed", scn::timeline_value_type::float_, { 0.0f });
	no_component.values = { 1.0f };
	scn::timeline_track no_field = track_of("test.spin", "/nope", scn::timeline_value_type::float_, { 0.0f });
	no_field.values = { 1.0f };
	scn::timeline_track wrong_type = track_of("test.spin", "/speed", scn::timeline_value_type::vec3, { 0.0f });
	wrong_type.values = { 1.0f, 2.0f, 3.0f };
	scn::timeline_track optional_field = track_of("test.spin", "/maybe", scn::timeline_value_type::float_, { 0.0f });
	optional_field.values = { 1.0f };
	scn::timeline_track bad_target = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	bad_target.values = { 1.0f };
	bad_target.target = { "zz" };
	timeline.tracks = { no_component, no_field, wrong_type, optional_field, bad_target };

	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 5u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/component");
	BOOST_TEST(errors[1].pointer == "/tracks/1/path");
	BOOST_TEST(errors[2].pointer == "/tracks/2/type");
	BOOST_TEST(errors[3].pointer == "/tracks/3/path");
	BOOST_TEST(errors[3].reason.find("not animatable") != std::string::npos);
	BOOST_TEST(errors[4].pointer == "/tracks/4/target/0");
	BOOST_TEST(scn::live_tracks(*bound) == 0u);

	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<spin>(root).speed == 0.0f);
}

BOOST_AUTO_TEST_CASE(AfterTheBind_AFrameLooksNothingUpByName)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 1.0f };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());

	const std::uint64_t resolves = desc::resolve_field_calls();
	const std::uint64_t lookups = scn::timeline_entity_lookups();
	for (int frame = 0; frame < 100; ++frame) {
		scn::apply_timeline(*bound, context(), static_cast<float>(frame) / 100.0f);
	}
	BOOST_TEST(desc::resolve_field_calls() == resolves);
	BOOST_TEST(scn::timeline_entity_lookups() == lookups);
}

BOOST_AUTO_TEST_CASE(AMissingNode_ParksTheTrack_UntilANodeIsSpawned)
{
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 4.0f, 4.0f };
	speed.target = { desc::format_node_id(2) };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	// A frame without a spawn compares two numbers and looks nothing up.
	const std::uint64_t lookups = scn::timeline_entity_lookups();
	for (int frame = 0; frame < 10; ++frame) {
		scn::apply_timeline(*bound, context(), 0.5f);
	}
	BOOST_TEST(scn::timeline_entity_lookups() == lookups);

	const entt::entity child = spawn_child(2);
	reg.emplace<spin>(child);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(child).speed == 4.0f);

	reg.destroy(child);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	const entt::entity again = spawn_child(2);
	reg.emplace<spin>(again);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<spin>(again).speed == 4.0f);
}

BOOST_AUTO_TEST_CASE(AMissingComponent_ParksTheTrack_UntilItIsAdded)
{
	const entt::entity child = spawn_child(3);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 7.0f };
	speed.target = { desc::format_node_id(3) };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	reg.emplace<spin>(child);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(child).speed == 7.0f);
}

BOOST_AUTO_TEST_CASE(AComponentRemovedAndAddedBetweenTwoFrames_IsStillWritten)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 3.0f };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);

	reg.remove<spin>(root);
	reg.emplace<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);
}

BOOST_AUTO_TEST_CASE(AComponentRemoved_ParksTheTrack_UntilItIsBack)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 5.0f };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());

	reg.remove<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);
	const std::uint64_t lookups = scn::timeline_entity_lookups();
	reg.emplace<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(root).speed == 5.0f);
	// The node was known: only its component was asked for.
	BOOST_TEST(scn::timeline_entity_lookups() == lookups);
}

BOOST_AUTO_TEST_CASE(ANewDescOrAnotherGameLayer_ResolvesEveryTrackAgain)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 2.0f };
	timeline.tracks = { speed };
	auto bound = scn::bind_timeline(context());

	std::uint64_t resolves = desc::resolve_field_calls();
	++generation;
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(desc::resolve_field_calls() == resolves + 1);

	scn::timeline_desc reloaded;
	reloaded.duration = 1.0f;
	scn::timeline_track faster = speed;
	faster.values = { 9.0f };
	reloaded.tracks = { faster };
	scn::timeline_bind_context ctx = context();
	ctx.timeline = &reloaded;
	resolves = desc::resolve_field_calls();
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(desc::resolve_field_calls() == resolves + 1);
	BOOST_TEST(reg.get<spin>(root).speed == 9.0f);
}

BOOST_AUTO_TEST_CASE(ARotationTrack_KeepsThePositionTheGameSet)
{
	reg.emplace<scn::local_transform>(root, scn::local_transform{ glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)) });
	scn::timeline_track rotation = track_of("transform", "/rotation", scn::timeline_value_type::quat, { 0.0f });
	const float half = std::sqrt(0.5f);
	rotation.values = { half, 0.0f, 0.0f, half };
	timeline.tracks = { rotation };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::animated_trs>(root).mask == scn::k_trs_rotation);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);

	const glm::mat4& local = reg.get<scn::local_transform>(root).local;
	BOOST_TEST(local[3].x == 1.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(local[3].y == 2.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(local[3].z == 3.0f, boost::test_tools::tolerance(1e-5f));
	// 90 degrees about z: x goes to y.
	BOOST_TEST(local[0].y == 1.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(updated.list().size() == 1u);
	BOOST_TEST(reg.get<scn::animated_trs>(root).mask == 0u);
}

BOOST_AUTO_TEST_CASE(AComponentWithoutACppType_IsWrittenAtItsBlobOffset)
{
	desc::schema_registry resolve;
	const auto binding = desc::bind_runtime(desc::parse_type_schema(json::parse(R"json({
		"name": "mod.glow", "kind": "component",
		"fields": [ { "name": "label", "kind": "string" }, { "name": "power", "kind": "f32", "default": 1 } ]
	})json").as_object()), resolve);
	BOOST_REQUIRE(catalog.add_schema_component("mod.glow", binding));
	scn::emplace_schema_component(reg, root, scn::schema_component_id("mod.glow"), desc::make_blob(*binding));

	scn::timeline_track power = track_of("mod.glow", "/power", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	power.values = { 0.0f, 4.0f };
	timeline.tracks = { power };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	scn::apply_timeline(*bound, context(), 0.5f);

	const desc::dyn_blob* blob = scn::find_schema_component(reg, root, scn::schema_component_id("mod.glow"));
	BOOST_REQUIRE(blob);
	json::object out;
	desc::dyn_ref ref{ const_cast<desc::dyn_blob*>(blob), 0 };
	desc::serialize(*binding, &ref, out);
	BOOST_TEST(out.at("power").to_number<double>() == 2.0, boost::test_tools::tolerance(1e-5));
}

BOOST_AUTO_TEST_SUITE_END()
