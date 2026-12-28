#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <boost/json.hpp>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// skybox_desc through the generic schema (#131-d): the bytes of the shipped file, every form of the material key, the
// material as a tag and as an inline object (also across a save into a fresh system), and the declaration of the schema.

namespace json = boost::json;

namespace {

json::object parse(const std::string& text)
{
	return json::parse(text).as_object();
}

json::object ser(const desc::desc_base& d)
{
	json::object o;
	d.serialize(o);
	return o;
}

std::shared_ptr<scn::skybox_desc> make_skybox(test_util::scene_env& env, std::string_view name = "sky.desc")
{
	return std::dynamic_pointer_cast<scn::skybox_desc>(env.descs->create_instance("skybox_desc", test_util::scene_env::tag_of(name)));
}

// core/res/skybox/sky_material.desc, header keys as they are on disk.
constexpr const char* k_sky_material = R"({"__type":"material_desc","__version":3,"__guid":"ef0eb176-c36e-4b82-b6df-4e2c8dca625c",
	"defines":[],"samplers":["res://skybox/sky_texture_cubemap.desc"],"shader":"res://shaders/sky.shader.desc",
	"queue":"opaque","render_mode":"TRIANGLE"})";

constexpr const char* k_inline_material = R"({"__type":"material_desc","queue":"transparent","shader":"res://shaders/sky.shader.desc",
	"uniforms":{"albedo":[0.5,0.25,0.5,1.0]}})";

std::string with_material(const std::string& value)
{
	return "{\"material\":" + value + "}";
}

}

BOOST_FIXTURE_TEST_SUITE(ScnSkyboxDescTests, test_util::scene_env)

// core/res/skybox/skybox.desc: the generic writer must give the bytes the hand-written one gave (desc_resave --check holds
// the file itself, desc_repo_roundtrip_tests the load).
BOOST_AUTO_TEST_CASE(SkyboxDesc_ShippedFileResavesToTheSameBytes)
{
	// the res:// files of the repository from RAM, as desc_repo_roundtrip_tests does
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& shipped = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	shipped.files[res::tag::make("skybox/sky_material.desc")] = test_util::to_bytes(k_sky_material);

	auto sky = make_skybox(*this, "skybox.desc");
	BOOST_REQUIRE(sky);
	sky->deserialize(*descs, parse(R"({"__type":"skybox_desc","__version":1,"__guid":"6c2ea994-a502-4240-8e8e-8c0cea6d73a9",
		"material":"res://skybox/sky_material.desc"})"));

	BOOST_TEST(json::serialize(ser(*sky)) == R"({"material":"res://skybox/sky_material.desc"})");

	std::ostringstream text;
	descs->write_pretty_json(text, ser(*sky));
	BOOST_TEST(text.str() == "{\n"
		"    \"material\" : \"res://skybox/sky_material.desc\"\n"
		"}\n");

	// and the reference leads to the shipped material
	pump();
	const auto material = sky->material.get_sync();
	BOOST_REQUIRE(material);
	BOOST_TEST(material->shader.get_tag().string() == "res://shaders/sky.shader.desc");
	BOOST_TEST((material->queue == scn::pass_queue::OPAQUE));
	// #1461: the sky shader reads no uniforms, so the shipped material sets none
	BOOST_TEST(material->uniforms.empty());
	BOOST_TEST(material->uniform("albedo") == nullptr);
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_ReadsTheMaterialAsATag)
{
	const res::tag material = put("sky_material.desc", k_sky_material);
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse(with_material("\"" + material.string() + "\"")));

	BOOST_REQUIRE(sky->material.is_valid());
	BOOST_TEST((sky->material.get_tag() == material));
	pump();
	const auto loaded = sky->material.get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->shader.get_tag().string() == "res://shaders/sky.shader.desc");
	// a tag is written as a tag
	BOOST_TEST(std::string_view{ ser(*sky).at("material").as_string() } == material.view());
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_WithoutAMaterialWritesNoKey)
{
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse("{}"));
	BOOST_TEST(!sky->material.is_valid());
	BOOST_TEST(ser(*sky).empty());

	// the header keys and the keys nobody knows are not fields
	sky->deserialize(*descs, parse(R"({"__type":"skybox_desc","__version":1,"__guid":"x","exposure":2})"));
	BOOST_TEST(!sky->material.is_valid());
	BOOST_TEST(ser(*sky).empty());
}

// #2043
BOOST_AUTO_TEST_CASE(SkyboxDesc_TheAmbientAndTheReflectionAreWrittenWhenThereAreAny_AndReachTheSky)
{
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse(R"({"ambient":0.0,"reflection":0.0})"));
	BOOST_TEST(ser(*sky).empty());
	sky->deserialize(*descs, parse(R"({"ambient":0.25,"reflection":0.5})"));
	BOOST_TEST(json::serialize(ser(*sky)) == R"({"ambient":2.5E-1,"reflection":5E-1})");

	entt::registry reg;
	const entt::entity node = reg.create();
	scn::assemble_skybox(reg, node, *sky, "sky");
	BOOST_TEST(reg.get<scn::sky_component>(node).ambient == 0.25f);
	BOOST_TEST(reg.get<scn::sky_component>(node).reflection == 0.5f);
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_AnEmptyTagClearsTheMaterial)
{
	const res::tag material = put("sky_material.desc", k_sky_material);
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse(with_material("\"" + material.string() + "\"")));
	BOOST_REQUIRE(sky->material.is_valid());

	sky->deserialize(*descs, parse(with_material("\"\"")));
	BOOST_TEST(!sky->material.is_valid());
	BOOST_TEST(ser(*sky).empty());
}

// The hand-written reader asserted on these; the schema warns and keeps what the skybox has.
BOOST_AUTO_TEST_CASE(SkyboxDesc_ADamagedMaterialKeepsTheCurrentOne)
{
	const res::tag material = put("sky_material.desc", k_sky_material);
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse(with_material("\"" + material.string() + "\"")));

	for (const char* damaged : { "5", "null", "[\"a\"]", "{\"queue\":\"mix\"}", "true" }) {
		BOOST_TEST_CONTEXT(damaged) {
			sky->deserialize(*descs, parse(with_material(damaged)));
			BOOST_REQUIRE(sky->material.is_valid());
			BOOST_TEST((sky->material.get_tag() == material));
		}
	}
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_ReadsTheMaterialAsAnInlineObjectAndWritesItInline)
{
	auto sky = make_skybox(*this);
	const json::object data = parse(with_material(k_inline_material));
	sky->deserialize(*descs, data);

	const res::tag expected = descs->make_mem_tag_deterministic(*sky, "material_desc", data.at("material"));
	BOOST_REQUIRE(sky->material.is_valid());
	BOOST_TEST((sky->material.get_tag() == expected));
	BOOST_TEST(ram->files.contains(expected));
	pump();
	const auto loaded = sky->material.get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_TEST((loaded->queue == scn::pass_queue::TRANSPARENT));
	BOOST_REQUIRE(loaded->uniform_floats("albedo").has_value());
	BOOST_CHECK((*loaded->uniform_floats("albedo") == std::vector<float>{ 0.5f, 0.25f, 0.5f, 1.0f }));

	// the memory copy lives only in this process, so the skybox is saved with the object
	const json::object saved = ser(*sky);
	BOOST_REQUIRE(saved.at("material").is_object());
	const auto& written = saved.at("material").as_object();
	BOOST_TEST(written.at("__type").as_string() == "material_desc");
	BOOST_TEST(written.at("queue").as_string() == "transparent");
	BOOST_TEST(written.at("shader").as_string() == "res://shaders/sky.shader.desc");
}

// #1236: an inline desc written from memory carries the current version of its type, so read back (through the memory
// store and the adapter's migrate_tree) it does not go through a step of that type again; one without __version, as an
// older file holds it, still is version 1 and does. A prefab's composed component (compose_json starts with
// serialize(parent)) and a world snapshot read their inline descs this same way.
BOOST_AUTO_TEST_CASE(SkyboxDesc_AnInlineMaterialWrittenFromMemory_IsNotMigratedAgain)
{
	auto sky = make_skybox(*this);
	sky->deserialize(*descs, parse(with_material(k_inline_material)));
	pump();
	BOOST_REQUIRE(sky->material.get_sync());
	// From here material_desc has one more step; what was loaded is of the format before it.
	const int version = descs->current_version("material_desc");
	descs->register_migration("material_desc", version, [](json::object& o) { o["queue"] = "opaque"; });

	const json::object saved = ser(*sky);
	BOOST_REQUIRE(saved.at("material").is_object());
	const json::object& written = saved.at("material").as_object();
	BOOST_TEST(written.at("__type").as_string() == "material_desc");
	BOOST_REQUIRE(written.contains("__version"));
	BOOST_TEST(written.at("__version").as_int64() == version + 1);
	BOOST_TEST(written.begin()->key() == "__type");

	auto reread = make_skybox(*this, "reread.desc");
	reread->deserialize(*descs, saved);
	pump();
	BOOST_REQUIRE(reread->material.get_sync());
	BOOST_TEST((reread->material.get_sync()->queue == scn::pass_queue::TRANSPARENT));

	auto older = make_skybox(*this, "older.desc");
	older->deserialize(*descs, parse(with_material(k_inline_material)));
	pump();
	BOOST_REQUIRE(older->material.get_sync());
	BOOST_TEST((older->material.get_sync()->queue == scn::pass_queue::OPAQUE));
}

namespace {

// A parent desc of a module built before #1236: its inline material is written as such a module's to_json wrote it,
// without __version.
struct old_module_sky final : desc::desc_base
{
	json::object material;
	void deserialize(desc::desc_system&, const json::object& in) override { material = in.at("material").as_object(); }
	void serialize(json::object& out) const override { out["material"] = material; }
};

}

// The prefab instance's component is composed from serialize(parent), memory of this process: an inline desc there
// without __version is of the current format, so the read does not run a step over it as version 1.
BOOST_AUTO_TEST_CASE(SkyboxDesc_AComposedComponentOfAnOldModule_IsNotMigratedAgain)
{
	const int version = descs->current_version("material_desc");
	descs->register_migration("material_desc", version, [](json::object& o) { o["queue"] = "opaque"; });
	old_module_sky parent;
	parent.material = parse(k_inline_material);
	scn::prefab_desc::prefab_comp_node cnode;
	cnode.type_name = "skybox_desc";

	const json::object composed = scn::compose_component_json(cnode, &parent, *descs);
	BOOST_TEST(composed.at("material").as_object().at("__version").as_int64() == version + 1);
	auto sky = make_skybox(*this, "composed.desc");
	sky->deserialize(*descs, composed);
	pump();
	BOOST_REQUIRE(sky->material.get_sync());
	BOOST_TEST((sky->material.get_sync()->queue == scn::pass_queue::TRANSPARENT));

	// Without the desc system the parent's JSON is left as it is.
	BOOST_TEST(!scn::compose_component_json(cnode, &parent).at("material").as_object().contains("__version"));
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_AnInlineMaterialNeedsASkyboxWithATag)
{
	auto untagged = std::dynamic_pointer_cast<scn::skybox_desc>(descs->create_instance("skybox_desc", res::tag{}));
	BOOST_REQUIRE(untagged);
	untagged->deserialize(*descs, parse(with_material(k_inline_material)));
	BOOST_TEST(!untagged->material.is_valid());
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_CopyToCarriesTheMaterial)
{
	const res::tag material = put("sky_material.desc", k_sky_material);
	auto from = make_skybox(*this, "from.desc");
	from->deserialize(*descs, parse(with_material("\"" + material.string() + "\"")));

	auto to = make_skybox(*this, "to.desc");
	from->copy_to(*to);
	BOOST_REQUIRE(to->material.is_valid());
	BOOST_TEST((to->material.get_tag() == material));
	BOOST_TEST(json::value(ser(*to)) == json::value(ser(*from)));
}

BOOST_AUTO_TEST_CASE(SkyboxDesc_SchemaDeclaresTheKeyAndThePolicy)
{
	const desc::type_schema* schema = descs->find_schema(scn::skybox_desc::__type);
	BOOST_REQUIRE(schema);
	BOOST_CHECK(schema->is_component);
	BOOST_REQUIRE_EQUAL(schema->fields.size(), 3u);

	const desc::field_schema& material = schema->fields[0];
	BOOST_TEST(material.name == "material");
	BOOST_TEST(material.key == "/material");
	BOOST_CHECK(material.kind == desc::field_kind::desc_ref);
	BOOST_TEST(material.ref_type == "material_desc");
	BOOST_CHECK(material.write == desc::write_policy::if_valid);
	BOOST_CHECK(material.default_value.is_null());
	BOOST_TEST(schema->fields[1].key == "/ambient");
	BOOST_TEST(schema->fields[2].key == "/reflection");

	// the type the field points to is a schema of its own
	BOOST_CHECK(descs->find_schema(scn::material_desc::__type) != nullptr);
}

BOOST_AUTO_TEST_SUITE_END()

// Two systems one after the other, so no fixture.
BOOST_AUTO_TEST_SUITE(ScnSkyboxDescFreshSystemTests)

BOOST_AUTO_TEST_CASE(SkyboxDesc_InlineMaterialSurvivesASaveIntoAFreshSystem)
{
	json::object saved;
	{
		test_util::scene_env first;
		auto sky = make_skybox(first);
		BOOST_REQUIRE(sky);
		sky->deserialize(*first.descs, parse(with_material(k_inline_material)));
		saved = ser(*sky);
	}
	BOOST_REQUIRE(saved.at("material").is_object());

	test_util::scene_env second;
	auto reloaded = make_skybox(second);
	BOOST_REQUIRE(reloaded);
	reloaded->deserialize(*second.descs, saved);
	BOOST_REQUIRE(reloaded->material.is_valid());
	second.pump();
	const auto material = reloaded->material.get_sync();
	BOOST_REQUIRE(material);
	BOOST_TEST((material->queue == scn::pass_queue::TRANSPARENT));
	BOOST_REQUIRE(material->uniform_floats("albedo").has_value());
	BOOST_CHECK((*material->uniform_floats("albedo") == std::vector<float>{ 0.5f, 0.25f, 0.5f, 1.0f }));
	BOOST_TEST(json::value(ser(*reloaded)) == json::value(saved));
}

BOOST_AUTO_TEST_SUITE_END()
