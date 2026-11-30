#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// #1461 PR 2: a material keeps the values of its shader's parameters by name ("uniforms"), as its file has them; the
// compiler takes each by name or the declared default, and the instance cache lists what does not fit.

namespace json = boost::json;

void assemble_prefab_node(scn::ecs_assembler& assembler, entt::registry& reg, entt::entity e, const scn::prefab_desc::prefab_node& node);

namespace {

struct material_uniforms_fixture : test_util::scene_env
{
	material_uniforms_fixture()
		: adapter(*rs, *descs)
	{
		engine::render::register_render_descs(*descs);
	}

	~material_uniforms_fixture()
	{
		engine::render::unregister_render_descs(*descs);
	}

	std::vector<res::diagnostic> diagnostics_of(const res::tag& tag)
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		res::diagnostics_collector collector;
		collector.collect(handle.get_control_block());
		return collector.items();
	}

	static const res::diagnostic* at(const std::vector<res::diagnostic>& items, std::string_view path)
	{
		const auto it = std::ranges::find_if(items, [&](const res::diagnostic& d) { return d.json_path == path; });
		return it == items.end() ? nullptr : &*it;
	}

	core::desc::desc_adapter_t adapter;
};

// What the test spawner of material_desc saw: the problems of the material as the instance reads it, its emissive.
struct spawned_material
{
	std::vector<std::string> problems;
	std::optional<std::vector<float>> emissive;
	int spawns = 0;
};

// The engine spawns no material_desc component: a test one takes what the assembler reads for it.
struct material_spawner_scope
{
	material_spawner_scope(scn::ecs_assembler& assembler, spawned_material& seen)
		: assembler(assembler)
	{
		assembler.register_desc_spawner("material_desc", [&seen](entt::registry&, entt::entity, const desc::desc_base& d, std::string_view) {
			const auto& material = static_cast<const rnd::material_desc&>(d);
			seen.problems = rnd::material_param_problems(material, rnd::material_block{});
			seen.emissive = material.uniform_floats("emissive");
			++seen.spawns;
		});
	}
	~material_spawner_scope() { assembler.unregister_desc_spawner("material_desc"); }

	scn::ecs_assembler& assembler;
};

std::vector<std::string> names_of(const rnd::material_desc& material)
{
	std::vector<std::string> out;
	for (const rnd::material_uniform& uniform : material.uniforms) out.push_back(uniform.name);
	return out;
}

}

BOOST_FIXTURE_TEST_SUITE(RndMaterialUniformsTests, material_uniforms_fixture)

// The values go back as the file has them: their order, an integer as an integer, a name no shader of the engine declares.
BOOST_AUTO_TEST_CASE(AMaterialSavesItsUniformsToTheBytesOfItsFile)
{
	const std::string text =
		"{\n"
		"    \"__type\" : \"material_desc\",\n"
		"    \"__version\" : 3,\n"
		"    \"defines\" : [],\n"
		"    \"samplers\" : [],\n"
		"    \"queue\" : \"opaque\",\n"
		"    \"uniforms\" : {\n"
		"        \"albedo\" : [0.25, 0.5, 0.75, 1.0],\n"
		"        \"shininess\" : 32,\n"
		"        \"glow\" : 0.5\n"
		"    },\n"
		"    \"render_mode\" : \"TRIANGLE\"\n"
		"}\n";
	const res::tag tag = put("saved.desc", text);
	const auto material = load<rnd::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_TEST((names_of(*material) == std::vector<std::string>{ "albedo", "shininess", "glow" }));
	BOOST_REQUIRE(material->uniform_floats("albedo"));
	BOOST_TEST((*material->uniform_floats("albedo") == std::vector<float>{ 0.25f, 0.5f, 0.75f, 1.0f }));
	BOOST_TEST(material->uniform("shininess")->is_int64());

	const std::vector<std::byte> saved = adapter.serialize(tag, material);
	BOOST_CHECK_MESSAGE(saved == test_util::to_bytes(text), "the material did not save to its own bytes");

	rnd::material_desc empty;
	json::object written;
	empty.serialize(written);
	BOOST_TEST(!written.contains("uniforms"));
}

// A child reads its values over its parent's, by name, as a map field does: a value replaces, a new name comes after the
// parent's, a null takes the parent's away. The parent's values the file does not name come first, then the file's own in
// its order; the null stays at its place as a value that is not there.
BOOST_AUTO_TEST_CASE(AChildReadsItsUniformsOverItsParentsByName)
{
	const res::tag parent = put("parent.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"albedo":[1,1,1,1],"emissive":[0,0,0,0],"shininess":8}})");
	const res::tag child = put("child.desc", std::string(R"({"__type":"material_desc","__version":3,"__parent":")")
		+ std::string(parent.view()) + R"(","uniforms":{"emissive":[1,0,0,1],"glow":2,"shininess":null}})");
	const auto material = load<rnd::material_desc>(child);
	BOOST_REQUIRE(material);
	BOOST_TEST((names_of(*material) == std::vector<std::string>{ "albedo", "emissive", "glow", "shininess" }));
	BOOST_TEST((*material->uniform_floats("emissive") == std::vector<float>{ 1.f, 0.f, 0.f, 1.f }));
	BOOST_TEST(material->uniform("shininess") == nullptr);
	BOOST_TEST(!material->uniform_floats("shininess"));
}

// #1461 review: a child over its parent saves to the bytes of its file - its own values in its order (not the parent's),
// the null that takes the parent's value away, an integer as an integer; the parent's values it does not change stay out.
BOOST_AUTO_TEST_CASE(AChildSavesItsOwnUniformsInItsOrder_WithItsNull)
{
	const res::tag parent = put("base.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"albedo":[1,1,1,1],"emissive":[0,0,0,0],"shininess":8}})");
	const std::string text = std::string(
		"{\n"
		"    \"__type\" : \"material_desc\",\n"
		"    \"__version\" : 3,\n"
		"    \"__parent\" : \"") + std::string(parent.view()) + "\",\n"
		"    \"uniforms\" : {\n"
		"        \"glow\" : 2,\n"
		"        \"emissive\" : [1, 0, 0, 1],\n"
		"        \"shininess\" : null\n"
		"    }\n"
		"}\n";
	const res::tag tag = put("derived.desc", text);
	const auto material = load<rnd::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_TEST((names_of(*material) == std::vector<std::string>{ "albedo", "glow", "emissive", "shininess" }));
	BOOST_TEST(material->uniform("glow")->is_int64());

	const std::vector<std::byte> saved = adapter.serialize(tag, material);
	BOOST_CHECK_MESSAGE(saved == test_util::to_bytes(text), "the child did not save to its own bytes: "
		+ std::string(reinterpret_cast<const char*>(saved.data()), saved.size()));
}

// A value the parent has for a name the shader does not declare is the parent's to answer for: the child is told only of
// its own.
BOOST_AUTO_TEST_CASE(TheProblemsOfAChild_NameOnlyItsOwnUndeclaredValues)
{
	const res::tag parent = put("other_shader.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"glow":1,"albedo":[1,1,1,1]}})");
	const auto material = load<rnd::material_desc>(put("on_phong.desc", std::string(R"({"__type":"material_desc","__version":3,"__parent":")")
		+ std::string(parent.view()) + R"(","uniforms":{"tint":[1,0,0,1]}})"));
	BOOST_REQUIRE(material);
	const std::vector<std::string> problems = rnd::material_param_problems(*material, rnd::material_block{});
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].find("'tint' is not a parameter") != std::string::npos);

	// A value the child sets itself is its own, even under a name its parent had.
	rnd::material_desc changed;
	changed.uniforms = material->uniforms;
	changed.set_uniform("glow", json::value(2));
	BOOST_TEST(rnd::material_param_problems(changed, rnd::material_block{}).size() == 2u);
}

// #1461 review: a child whose file has no "uniforms" (derived_material.desc) holds only its parent's values: none is its own.
BOOST_AUTO_TEST_CASE(AChildWithoutUniforms_OwnsNoneOfItsParentsValues)
{
	const res::tag parent = put("undeclared.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"glow":1,"albedo":[1,1,1,1]}})");
	const auto material = load<rnd::material_desc>(put("plain_child.desc", std::string(R"({"__type":"material_desc","__version":3,"__parent":")")
		+ std::string(parent.view()) + R"(","queue":"transparent"})"));
	BOOST_REQUIRE(material);
	BOOST_TEST((names_of(*material) == std::vector<std::string>{ "glow", "albedo" }));
	BOOST_TEST(std::ranges::none_of(material->uniforms, &rnd::material_uniform::own));
	BOOST_TEST(rnd::material_param_problems(*material, rnd::material_block{}).empty());
}

// An instance is read from serialize(parent) with its records merged in (ecs_assembler::assemble_and_apply): only the
// names its records change are its own, so the parent's undeclared name is not the instance's problem.
BOOST_AUTO_TEST_CASE(AnInstance_OwnsOnlyTheValuesItsRecordsChange)
{
	const res::tag parent = put("instance_base.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"glow":1,"albedo":[1,1,1,1]}})");
	const res::res_handle<desc::desc_base> handle = require_loaded<desc::desc_base>(parent);
	BOOST_REQUIRE(handle.get_sync());
	spawned_material seen;
	const material_spawner_scope spawner(*assembler, seen);
	entt::registry reg;
	const entt::entity e = reg.create();

	assembler->assemble_and_apply(reg, e, "material_desc", handle, json::parse(R"({"uniforms":{"tint":[1,0,0,1],"glow":1}})").as_object(), "mat");
	BOOST_REQUIRE_EQUAL(seen.spawns, 1);
	BOOST_REQUIRE_EQUAL(seen.problems.size(), 1u);
	BOOST_TEST(seen.problems[0].find("'tint' is not a parameter") != std::string::npos);

	assembler->assemble_and_apply(reg, e, "material_desc", handle, json::parse(R"({"uniforms":{"glow":2}})").as_object(), "mat");
	BOOST_REQUIRE_EQUAL(seen.problems.size(), 1u);
	BOOST_TEST(seen.problems[0].find("'glow' is not a parameter") != std::string::npos);
}

// An override record written before #1461 (a leaf of the material_desc v2 schema, /uniforms/emissive) still applies to a
// material whose base has no values at all: the prefab composes the base's data with the record (compose_json) and the
// material is read from it.
BOOST_AUTO_TEST_CASE(AnOldRecordBelowUniforms_AppliesToABaseWithoutValues)
{
	put("no_values.desc", R"({"__type":"material_desc","__version":3})");
	put("rig.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"mat":"memory://t/no_values.desc"}})");
	scn::prefab_desc instance;
	instance.deserialize(*descs, parse_migrated(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/rig.prefab.desc"}},
		"overrides":[{"target":[],"component":"mat","path":"/uniforms/emissive","value":[1,0.5,0,1],"version":2}]})"));
	pump();
	spawned_material seen;
	const material_spawner_scope spawner(*assembler, seen);
	entt::registry reg;
	assemble_prefab_node(*assembler, reg, reg.create(), instance.get_root());
	BOOST_REQUIRE_EQUAL(seen.spawns, 1);
	BOOST_REQUIRE(seen.emissive);
	BOOST_TEST((*seen.emissive == std::vector<float>{ 1.f, 0.5f, 0.f, 1.f }));
}

BOOST_AUTO_TEST_SUITE_END()

