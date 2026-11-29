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
#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// #1461 PR 2: a material keeps the values of its shader's parameters by name ("uniforms"), as its file has them; the
// compiler takes each by name or the declared default, and the instance cache lists what does not fit.

namespace json = boost::json;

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

// An override record written before #1461 (a leaf of the old schema, /uniforms/emissive) still applies to a material whose
// base has no values at all: the prefab composes the base's data, sets the record's pointer (the object is created on the
// way) and reads the material from it, as compose_json does.
BOOST_AUTO_TEST_CASE(AnOldRecordBelowUniforms_AppliesToABaseWithoutValues)
{
	const desc::type_schema* schema = descs->find_schema("material_desc");
	BOOST_REQUIRE(schema);
	BOOST_TEST(scn::override_names_a_field(*schema, "/uniforms/emissive"));

	rnd::material_desc base;
	json::object written;
	base.serialize(written);
	BOOST_REQUIRE(!written.contains("uniforms"));
	json::value composed(std::move(written));
	BOOST_REQUIRE(desc::json_pointer_set(composed, "/uniforms/emissive", json::value(json::array{ 1, 0.5, 0, 1 })));

	rnd::material_desc material;
	material.deserialize(*descs, composed.as_object());
	BOOST_REQUIRE(material.uniform_floats("emissive"));
	BOOST_TEST((*material.uniform_floats("emissive") == std::vector<float>{ 1.f, 0.5f, 0.f, 1.f }));
	BOOST_TEST((names_of(material) == std::vector<std::string>{ "emissive" }));
}

// A value that is no number or array of 1 to 4 numbers is kept, as the file has it, with a warning at its pointer.
BOOST_AUTO_TEST_CASE(AValueThatIsNoNumbers_IsKeptWithAWarning)
{
	const res::tag tag = put("bad_value.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"albedo":"red","tint":[1,2,3,4,5],"glow":1}})");
	const auto items = diagnostics_of(tag);
	BOOST_TEST(at(items, "/uniforms/albedo") != nullptr);
	BOOST_TEST(at(items, "/uniforms/tint") != nullptr);
	BOOST_TEST(at(items, "/uniforms/glow") == nullptr);
	const auto material = load<rnd::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_REQUIRE(material->uniform("albedo"));
	BOOST_TEST(material->uniform("albedo")->is_string());
	BOOST_TEST(!material->uniform_floats("albedo"));
	BOOST_TEST(!material->uniform_floats("tint"));
}

// A cutoff above 1 would discard every fragment (#1439): it is read as 1.
BOOST_AUTO_TEST_CASE(AnAlphaCutoffOutsideZeroToOne_IsClamped)
{
	const auto material = load<rnd::material_desc>(put("cutoff.desc",
		R"({"__type":"material_desc","__version":3,"uniforms":{"alpha_cutoff":3}})"));
	BOOST_REQUIRE(material);
	BOOST_REQUIRE(material->uniform_floats("alpha_cutoff"));
	BOOST_TEST(material->uniform_floats("alpha_cutoff")->front() == 1.0f);
}

BOOST_AUTO_TEST_CASE(SetUniform_AppendsReplacesAndTakesAway)
{
	rnd::material_desc material;
	material.set_uniform("glow", json::value(1));
	material.set_uniform("albedo", json::value(json::array{ 1, 0, 0, 1 }));
	material.set_uniform("glow", json::value(0.5));
	BOOST_TEST((names_of(material) == std::vector<std::string>{ "glow", "albedo" }));
	BOOST_TEST(material.uniform_floats("glow")->front() == 0.5f);
	material.set_uniform("glow", json::value());
	BOOST_TEST((names_of(material) == std::vector<std::string>{ "albedo" }));
}

// What does not fit the block: a name the shader does not declare (kept), a value of another type and a value that is no
// numbers (the default is used). Without a declaration the block is phong's.
BOOST_AUTO_TEST_CASE(TheProblemsOfTheValues_NameEachValueThatDoesNotFit)
{
	rnd::material_desc material;
	material.set_uniform("albedo", json::value(json::array{ 1, 1, 1, 1 }));
	material.set_uniform("shininess", json::value(json::array{ 1, 2 }));
	material.set_uniform("glow", json::value(1));
	material.set_uniform("emissive", json::value("red"));

	const std::vector<std::string> phong = rnd::material_param_problems(material, rnd::material_block{});
	BOOST_REQUIRE_EQUAL(phong.size(), 3u);
	BOOST_TEST(phong[0].find("'shininess' is a float") != std::string::npos);
	BOOST_TEST(phong[1].find("'glow' is not a parameter") != std::string::npos);
	BOOST_TEST(phong[2].find("'emissive' is no number") != std::string::npos);

	const rnd::material_block declared = rnd::layout_material_block({ { "glow", rnd::param_type::f32, 0 } });
	const std::vector<std::string> own = rnd::material_param_problems(material, declared);
	BOOST_REQUIRE_EQUAL(own.size(), 3u);
	BOOST_TEST(own[0].find("'albedo' is not a parameter") != std::string::npos);
	BOOST_TEST(own[1].find("'shininess' is not a parameter") != std::string::npos);
	BOOST_TEST(own[2].find("'emissive' is not a parameter") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()

