#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/desc/desc_json_schema.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/scene/scn_material_desc.h>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The shader program as a desc (#1199): stages and defines, read and written by its schema, loaded like every desc; the
// material refers to one (#1200).

namespace json = boost::json;
namespace fs = std::filesystem;

#ifndef SNK_CORE_RES_DIR
#error "SNK_CORE_RES_DIR must point at core/res"
#endif

namespace {

json::object ser(const desc::desc_base& d)
{
	json::object o;
	d.serialize(o);
	return o;
}

std::vector<std::byte> read_bytes(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	return test_util::to_bytes(text);
}

struct shader_desc_fixture : test_util::scene_env
{
	shader_desc_fixture()
		: adapter(*rs, *descs)
	{
		engine::render::register_render_descs(*descs);
	}

	~shader_desc_fixture()
	{
		engine::render::unregister_render_descs(*descs);
	}

	// The diagnostics of one request of `tag`, after it and what it started have settled.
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

	static rnd::shader_desc program(std::vector<std::string> defines)
	{
		rnd::shader_desc shader;
		shader.vertex = res::tag{ "res://shaders/scene.vert" };
		shader.fragment = res::tag{ "res://shaders/scene.frag" };
		shader.defines = std::move(defines);
		return shader;
	}

	core::desc::desc_adapter_t adapter;
};

// The IDs of the shipped programs: materials and projects refer to them by these (EPIC-57), so they never change.
constexpr std::pair<const char*, const char*> k_shipped_guids[] = {
	{ "scene", "77f4fc60-9a12-4df0-8471-9a57d3e400db" },
	{ "sky", "e0df66d4-e01f-43a6-81e4-c035dc7efd6a" },
	{ "mix_opaque_trans_scene", "ecb283a7-19cf-40bd-a394-675b63d0b67c" },
};

std::string guid_of(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	boost::system::error_code ec;
	const json::value parsed = json::parse(text, ec);
	if (ec || !parsed.is_object()) return {};
	const json::value* guid = parsed.as_object().if_contains("__guid");
	return guid && guid->is_string() ? std::string{ guid->as_string() } : std::string{};
}

constexpr const char* k_shipped[] = { "scene", "sky", "mix_opaque_trans_scene" };

}

BOOST_FIXTURE_TEST_SUITE(RndShaderDescTests, shader_desc_fixture)

BOOST_AUTO_TEST_CASE(RegisteredAsADocumentType)
{
	BOOST_TEST(rnd::shader_desc::__type == "shader_desc");
	const desc::type_schema* schema = descs->find_schema("shader_desc");
	BOOST_REQUIRE(schema);
	BOOST_TEST(schema->is_document);
	BOOST_TEST(descs->current_version("shader_desc") == 1);
}

BOOST_AUTO_TEST_CASE(SerializeThenDeserializeKeepsTheStagesAndTheDefines)
{
	rnd::shader_desc src;
	src.vertex = res::tag{ "res://shaders/obj.vert" };
	src.fragment = res::tag{ "res://shaders/obj.frag" };
	src.geometry = res::tag{ "res://shaders/obj.geom" };
	src.defines = { "USE_NORMAL_MAP", "LIGHTS_ENABLED" };

	const json::object written = ser(src);
	rnd::shader_desc dst;
	dst.deserialize(*descs, written);

	BOOST_TEST(dst.vertex == src.vertex);
	BOOST_TEST(dst.fragment == src.fragment);
	BOOST_TEST(dst.geometry == src.geometry);
	BOOST_TEST(dst.defines == src.defines);
	BOOST_TEST(json::value(ser(dst)) == json::value(written));
}

BOOST_AUTO_TEST_CASE(AnEmptyOptionalStageIsLeftOut_InTheOrderOfTheFields)
{
	rnd::shader_desc src;
	src.vertex = res::tag{ "res://shaders/scene.vert" };
	src.fragment = res::tag{ "res://shaders/scene.frag" };
	BOOST_TEST(json::serialize(ser(src))
		== R"({"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag","defines":[]})");

	rnd::shader_desc back;
	back.deserialize(*descs, ser(src));
	BOOST_TEST(!back.geometry.is_valid());
	BOOST_TEST(back.defines.empty());
}

// #1440: a shader says it has a transparent path; the default (none) is not written, so no shipped file changes.
BOOST_AUTO_TEST_CASE(TheTransparentFlagIsWrittenOnlyWhenSet)
{
	rnd::shader_desc src;
	src.vertex = res::tag{ "res://shaders/scene.vert" };
	src.fragment = res::tag{ "res://shaders/scene.frag" };
	BOOST_TEST(!ser(src).contains("transparent"));

	src.transparent = true;
	const json::object written = ser(src);
	BOOST_REQUIRE(written.contains("transparent"));
	BOOST_TEST(written.at("transparent").as_bool());
	rnd::shader_desc back;
	back.deserialize(*descs, written);
	BOOST_TEST(back.transparent);
}

BOOST_AUTO_TEST_CASE(ConfigHoldsTheStagesAndTheDefines)
{
	rnd::shader_desc shader;
	shader.vertex = res::tag{ "res://shaders/scene.vert" };
	shader.fragment = res::tag{ "res://shaders/scene.frag" };
	shader.defines = { "USE_NORMAL_MAP" };

	const rnd::shader_config config = shader.config();
	BOOST_TEST(config.cdata.program.get_vertex_shader() == shader.vertex);
	BOOST_TEST(config.cdata.program.get_fragment_shader() == shader.fragment);
	BOOST_TEST(!config.cdata.program.get_geometry_shader().is_valid());
	BOOST_TEST(config.cdata.program.size() == 3);
	BOOST_TEST(config.cdata.defines == shader.defines);
	BOOST_TEST(config.cdata.constants.empty());
}

// Each shipped program loads through the resource system, names stages that exist, and saves to the bytes of its file.
BOOST_AUTO_TEST_CASE(ShippedProgramsLoadAndSaveToTheirOwnBytes)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const fs::path shaders = fs::path{ SNK_CORE_RES_DIR } / "shaders";
	for (const char* name : k_shipped) {
		const std::string file = std::string{ name } + ".shader.desc";
		ram_res.files[res::tag::make("shaders/" + file)] = read_bytes(shaders / file);
	}

	for (const char* name : k_shipped) {
		const res::tag tag = res::tag::make(std::string{ "shaders/" } + name + ".shader.desc");
		BOOST_TEST_CONTEXT(tag.string()) {
			const auto shader = load<rnd::shader_desc>(tag);
			BOOST_REQUIRE(shader);
			BOOST_TEST(fs::exists(fs::path{ SNK_CORE_RES_DIR } / shader->vertex.relative()));
			BOOST_TEST(fs::exists(fs::path{ SNK_CORE_RES_DIR } / shader->fragment.relative()));
			BOOST_TEST(shader->vertex.extension() == "vert");
			BOOST_TEST(shader->fragment.extension() == "frag");
			BOOST_TEST(!shader->geometry.is_valid());
			// The mix shader splits by alpha itself, so its prepass needs ALPHA_SPLIT (#1439).
			const std::vector<std::string> expected_defines = std::string_view{ name } == "mix_opaque_trans_scene"
				? std::vector<std::string>{ "ALPHA_SPLIT" }
				: std::vector<std::string>{};
			BOOST_TEST(shader->defines == expected_defines, boost::test_tools::per_element());
			BOOST_TEST(shader->backends.empty());
			// The phong programs declare their MaterialParams block (#1461); the sky has none.
			std::vector<std::string> names;
			for (const rnd::shader_parameter& parameter : shader->parameters) {
				names.push_back(parameter.name);
			}
			const std::vector<std::string> expected_names = std::string_view{ name } == "sky"
				? std::vector<std::string>{}
				: std::vector<std::string>{ "albedo", "emissive", "shininess", "alpha_cutoff" };
			BOOST_TEST(names == expected_names, boost::test_tools::per_element());
			// What the material window calls the shader and its texture slots (#1461 PR 3).
			const bool sky = std::string_view{ name } == "sky";
			const std::string expected_title = sky ? "Sky" : std::string_view{ name } == "scene" ? "Phong" : "Phong (opaque + transparent)";
			BOOST_TEST(shader->display_name() == expected_title);
			std::vector<std::string> labels;
			for (std::uint32_t slot = 0; slot < 3; ++slot) {
				const rnd::shader_sampler* sampler = shader->sampler(slot);
				labels.push_back(sampler ? sampler->label : std::string{});
			}
			const std::vector<std::string> expected_labels = sky ? std::vector<std::string>{ "Sky cubemap", "", "" }
				: std::vector<std::string>{ "Diffuse", "Specular", "Normal" };
			BOOST_TEST(labels == expected_labels, boost::test_tools::per_element());
			// #1553: the sky's slot is a cube map, the scene shaders' slots are 2D.
			const rnd::shader_sampler* first = shader->sampler(0);
			BOOST_REQUIRE(first);
			BOOST_TEST((first->type == (sky ? rnd::sampler_type::texture_cube : rnd::sampler_type::texture_2d)));
			// #2044: the shipped phong shaders say what the engine takes for a shader that says nothing.
			for (rnd::shader_sampler phong : rnd::phong_samplers()) {
				// They also promise to read the normal map with snkNormal (#2103), which a shader that says nothing does not.
				if (phong.slot == 2) phong.type = rnd::sampler_type::normal_map;
				if (!sky) BOOST_TEST((shader->sampler(phong.slot) && *shader->sampler(phong.slot) == phong));
			}

			const std::vector<std::byte> saved = adapter.serialize(tag, shader);
			const std::vector<std::byte>& file = ram_res.files.at(tag);
			BOOST_CHECK_MESSAGE(saved == file, "run tools/desc_resave on core/res");
		}
	}
	const auto mix = load<rnd::shader_desc>(res::tag::make("shaders/mix_opaque_trans_scene.shader.desc"));
	BOOST_REQUIRE(mix);
	BOOST_TEST(mix->vertex.string() == "res://shaders/scene.vert");
	BOOST_TEST(mix->fragment.string() == "res://shaders/mix_opaque_trans_scene.frag");
}

// #2044.
BOOST_AUTO_TEST_CASE(TheMetalRoughPrograms_NameTheirNumbersAndMaps_AndSaveToTheirOwnBytes)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	for (const char* name : { "pbr", "pbr_mix" }) {
		BOOST_TEST_CONTEXT(name) {
			const std::string file = std::string{ "shaders/" } + name + ".shader.desc";
			const res::tag tag = res::tag::make(file);
			ram_res.files[tag] = read_bytes(fs::path{ SNK_CORE_RES_DIR } / file);
			BOOST_TEST(diagnostics_of(tag).empty());
			const auto shader = load<rnd::shader_desc>(tag);
			BOOST_REQUIRE(shader);
			BOOST_TEST(shader->transparent == (std::string_view{ name } == "pbr_mix"));
			BOOST_TEST(shader->pass("depth_only"));
			// The numbers a file of glTF leaves out are 1.
			for (const char* number : { "metallic", "roughness" }) {
				const auto declared = std::ranges::find(shader->parameters, number, &rnd::shader_parameter::name);
				BOOST_REQUIRE((declared != shader->parameters.end()));
				BOOST_TEST((declared->default_value == std::vector<float>{ 1.f }));
			}
			BOOST_TEST(rnd::map_define(shader.get(), rnd::bindings::diffuse_slot) == "USE_BASE_COLOR_MAP");
			BOOST_TEST(rnd::map_define(shader.get(), rnd::bindings::metallic_roughness_slot) == "USE_METALLIC_ROUGHNESS_MAP");
			BOOST_TEST(rnd::map_define(shader.get(), rnd::bindings::emissive_slot) == "USE_EMISSIVE_MAP");
			BOOST_TEST(rnd::map_define(shader.get(), rnd::bindings::occlusion_slot) == "USE_OCCLUSION_MAP");
			BOOST_CHECK_MESSAGE(adapter.serialize(tag, shader) == ram_res.files.at(tag), "run tools/desc_resave on core/res");
		}
	}
}

BOOST_AUTO_TEST_CASE(ARewrittenFileReloadsIntoANewConfig)
{
	const res::tag tag = put("hot.shader.desc", R"({"__type":"shader_desc","__version":1,
		"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag","defines":[]})");
	const auto before = load<rnd::shader_desc>(tag);
	BOOST_REQUIRE(before);
	const rnd::shader_config old_config = before->config();

	put("hot.shader.desc", R"({"__type":"shader_desc","__version":1,
		"vertex":"res://shaders/scene.vert","fragment":"res://shaders/mix_opaque_trans_scene.frag",
		"defines":["USE_NORMAL_MAP"]})");
	rs->signal_changed(tag);
	pump();
	const auto after = load<rnd::shader_desc>(tag);
	BOOST_REQUIRE(after);
	const rnd::shader_config new_config = after->config();

	BOOST_TEST(!(new_config == old_config));
	BOOST_TEST(new_config.cdata.program.get_fragment_shader().string() == "res://shaders/mix_opaque_trans_scene.frag");
	BOOST_TEST((new_config.cdata.defines == std::vector<std::string>{ "USE_NORMAL_MAP" }));
	BOOST_TEST(old_config.cdata.defines.empty());
}

BOOST_AUTO_TEST_CASE(TheShippedProgramsKeepTheirIds)
{
	const fs::path shaders = fs::path{ SNK_CORE_RES_DIR } / "shaders";
	for (const auto& [name, guid] : k_shipped_guids) {
		BOOST_TEST_CONTEXT(name) {
			const std::string file = std::string{ name } + ".shader.desc";
			BOOST_TEST(guid_of(shaders / file) == guid);
			BOOST_TEST(guid_of(shaders / (file + ".resource")) == guid);
		}
	}
}

// #1200: the material's defines join the shader's: sorted, each once, so one set of defines is one variant.
BOOST_AUTO_TEST_CASE(ConfigMergesTheExtraDefines_SortedWithoutDuplicates)
{
	const rnd::shader_config config = program({ "USE_NORMAL_MAP", "LIGHTS 4" }).config({ "USE_SPECULAR_MAP", "USE_NORMAL_MAP" });
	BOOST_TEST((config.cdata.defines == std::vector<std::string>{ "LIGHTS 4", "USE_NORMAL_MAP", "USE_SPECULAR_MAP" }));

	BOOST_TEST((program({ "B", "A", "B" }).config().cdata.defines == std::vector<std::string>{ "A", "B" }));
	BOOST_TEST(program({}).config().cdata.defines.empty());
}

BOOST_AUTO_TEST_CASE(ConfigKeepsTheMaterialsDefine_WhenBothNameTheSameMacro)
{
	const rnd::shader_config config = program({ "LIGHTS 4", "USE_NORMAL_MAP" }).config({ "LIGHTS 8" });
	BOOST_TEST((config.cdata.defines == std::vector<std::string>{ "LIGHTS 8", "USE_NORMAL_MAP" }));

	// "LIGHTS" alone and "LIGHTS 8" define the same macro too.
	BOOST_TEST((program({ "LIGHTS" }).config({ "LIGHTS 8" }).cdata.defines == std::vector<std::string>{ "LIGHTS 8" }));
	BOOST_TEST((program({ "LIGHTS 8" }).config({ "LIGHTS" }).cdata.defines == std::vector<std::string>{ "LIGHTS" }));
	// A longer name that starts with the same letters is another macro.
	BOOST_TEST((program({ "LIGHTS_ON" }).config({ "LIGHTS 8" }).cdata.defines == std::vector<std::string>{ "LIGHTS 8", "LIGHTS_ON" }));
}

// operator== of constant_data reads the defines in order, variant_hash does not: the merge makes them agree.
BOOST_AUTO_TEST_CASE(ConfigOfTheSameDefinesIsEqualWhateverTheirOrderAndSide)
{
	const rnd::shader_config::constant_data a = program({ "B", "A" }).config().cdata;
	const rnd::shader_config::constant_data b = program({ "A" }).config({ "B" }).cdata;
	const rnd::shader_config::constant_data c = program({}).config({ "B", "A", "A" }).cdata;
	BOOST_CHECK(a == b);
	BOOST_CHECK(a == c);
	BOOST_TEST(a.variant_hash() == b.variant_hash());
	BOOST_TEST(a.variant_hash() == c.variant_hash());
}

BOOST_AUTO_TEST_CASE(AStageThatIsMissingOrOfAnotherKind_IsAWarningAtItsKey)
{
	put("no_vertex.shader.desc", R"({"__type":"shader_desc","fragment":"res://shaders/a.frag"})");
	const auto missing = diagnostics_of(tag_of("no_vertex.shader.desc"));
	const res::diagnostic* vertex = at(missing, "/vertex");
	BOOST_REQUIRE_MESSAGE(vertex, "no diagnostic at /vertex");
	BOOST_TEST((vertex->severity == res::diagnostic_severity::warning));
	BOOST_TEST(vertex->kind == res::diagnostic_kind::schema);
	BOOST_TEST(vertex->reason.find("missing") != std::string::npos);
	BOOST_TEST(!at(missing, "/fragment"));

	put("swapped.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.frag","fragment":"res://shaders/a.frag",
		"geometry":"res://shaders/a.vert"})");
	const auto swapped = diagnostics_of(tag_of("swapped.shader.desc"));
	const res::diagnostic* wrong = at(swapped, "/vertex");
	BOOST_REQUIRE_MESSAGE(wrong, "no diagnostic at /vertex");
	BOOST_TEST(wrong->reason.find("res://shaders/a.frag") != std::string::npos);
	BOOST_TEST(wrong->reason.find(".vert") != std::string::npos);
	BOOST_TEST(at(swapped, "/geometry"));
	BOOST_TEST(!at(swapped, "/fragment"));
	// The values stay as written: the file says what it says.
	const auto shader = load<rnd::shader_desc>(tag_of("swapped.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->vertex.string() == "res://shaders/a.frag");

	put("fine.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"geometry":"res://shaders/a.geom"})");
	BOOST_TEST(diagnostics_of(tag_of("fine.shader.desc")).empty());
}

// #1200: a material refers to a program by its tag or a {guid, path} reference; an inline program is refused.
BOOST_AUTO_TEST_CASE(AMaterialRefersToAProgram)
{
	put("ref.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"})");
	put("by_tag.mat.desc", R"({"__type":"material_desc","shader":"memory://t/ref.shader.desc"})");
	put("by_reference.mat.desc", R"({"__type":"material_desc","shader":{"path":"memory://t/ref.shader.desc"}})");
	for (const char* name : { "by_tag.mat.desc", "by_reference.mat.desc" }) {
		BOOST_TEST_CONTEXT(name) {
			const auto material = load<scn::material_desc>(tag_of(name));
			BOOST_REQUIRE(material);
			BOOST_TEST(material->shader.get_tag().string() == "memory://t/ref.shader.desc");
			BOOST_REQUIRE(material->shader.is_ready());
			BOOST_TEST(material->shader.get()->fragment.string() == "res://shaders/scene.frag");
			BOOST_TEST(!at(diagnostics_of(tag_of(name)), "/shader"));
		}
	}
	const auto by_tag = load<scn::material_desc>(tag_of("by_tag.mat.desc"));
	BOOST_REQUIRE(by_tag);
	BOOST_TEST(ser(*by_tag).at("shader").as_string() == "memory://t/ref.shader.desc");
}

// Emptied instead, the material would be saved without its shader and lose it for good.
BOOST_AUTO_TEST_CASE(AnInlineProgramInAMaterial_RefusesTheLoad)
{
	put("inline.mat.desc", R"({"__type":"material_desc","queue":"transparent","shader":{"__type":"shader_desc",
		"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"}})");
	BOOST_TEST(!load<scn::material_desc>(tag_of("inline.mat.desc")));

	const auto items = diagnostics_of(tag_of("inline.mat.desc"));
	const res::diagnostic* refused = at(items, "/shader");
	BOOST_REQUIRE_MESSAGE(refused, "no diagnostic at /shader");
	BOOST_TEST((refused->severity == res::diagnostic_severity::error));
	BOOST_TEST(refused->kind == res::diagnostic_kind::reference);
	BOOST_TEST(refused->reason.find("inline shader_desc") != std::string::npos);
}

// #2047: what a parent promises of its vertex stage is no promise of another one.
BOOST_AUTO_TEST_CASE(AVertexStageOfItsOwn_DoesNotInheritTheCullingOfItsParent)
{
	put("parent.shader.desc", R"({"__type":"shader_desc","vertex":"res://a.vert","fragment":"res://a.frag","culling":"bounds"})");
	put("child.shader.desc", R"({"__type":"shader_desc","__parent":"memory://t/parent.shader.desc","fragment":"res://b.frag"})");
	put("moved.shader.desc", R"({"__type":"shader_desc","__parent":"memory://t/parent.shader.desc","vertex":"res://wave.vert"})");
	put("promised.shader.desc", R"({"__type":"shader_desc","__parent":"memory://t/parent.shader.desc","vertex":"res://c.vert",
		"culling":"bounds"})");
	const auto culling_of = [&](const char* name) {
		const auto desc = load<rnd::shader_desc>(tag_of(name));
		BOOST_REQUIRE(desc);
		return desc->culling;
	};
	BOOST_TEST((culling_of("parent.shader.desc") == rnd::shader_culling::bounds));
	BOOST_TEST((culling_of("child.shader.desc") == rnd::shader_culling::bounds));
	BOOST_TEST((culling_of("moved.shader.desc") == rnd::shader_culling::none));
	BOOST_TEST((culling_of("promised.shader.desc") == rnd::shader_culling::bounds));
}

// #1623: refused, not cut: a save would lose the rects past the samplers for good.
BOOST_AUTO_TEST_CASE(MoreUvRectsThanSamplers_RefuseTheLoad_AlsoAParentsOverAShorterList)
{
	put("long.mat.desc", R"({"__type":"material_desc","samplers":["res://a.png"],"sampler_uv_rects":[[0,0,1,1],[0,0,1,1]]})");
	put("atlas.mat.desc", R"({"__type":"material_desc","samplers":["res://a.png","res://b.png"],
		"sampler_uv_rects":[[0,0,0.5,0.5],[0.5,0,0.5,0.5]]})");
	put("short.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/atlas.mat.desc","samplers":["res://a.png"]})");
	put("cut.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/atlas.mat.desc","samplers":["res://a.png"],
		"sampler_uv_rects":[[0,0,0.5,0.5]]})");
	for (const char* name : { "long.mat.desc", "short.mat.desc" }) {
		BOOST_TEST_CONTEXT(name) {
			BOOST_TEST(!load<scn::material_desc>(tag_of(name)));
			const auto items = diagnostics_of(tag_of(name));
			const res::diagnostic* refused = at(items, "/sampler_uv_rects");
			BOOST_REQUIRE_MESSAGE(refused, "no diagnostic at /sampler_uv_rects");
			BOOST_TEST((refused->severity == res::diagnostic_severity::error));
			BOOST_TEST(refused->kind == res::diagnostic_kind::schema);
			const bool inherited = std::string_view{ name } == "short.mat.desc";
			BOOST_TEST((refused->reason.find("2 uv rects for 1 samplers") != std::string::npos) == !inherited);
			// The rects are of another file: which one, and what this one can do about it.
			BOOST_TEST((refused->reason.find("the parent 'memory://t/atlas.mat.desc' gives 2 uv rects") != std::string::npos) == inherited);
			BOOST_TEST((refused->reason.find("its own \"sampler_uv_rects\"") != std::string::npos) == inherited);
			BOOST_TEST((refused->reason.find("or null") != std::string::npos) == inherited);
		}
	}
	// Both ways out the message names.
	put("none.mat.desc", R"({"__type":"material_desc","__parent":"memory://t/atlas.mat.desc","samplers":["res://a.png"],
		"sampler_uv_rects":null})");
	const auto none = load<scn::material_desc>(tag_of("none.mat.desc"));
	BOOST_REQUIRE(none);
	BOOST_TEST(none->sampler_uv_rects.empty());
	BOOST_TEST(load<scn::material_desc>(tag_of("atlas.mat.desc")) != nullptr);
	const auto cut = load<scn::material_desc>(tag_of("cut.mat.desc"));
	BOOST_REQUIRE(cut);
	BOOST_TEST(cut->sampler_uv_rects.size() == 1u);
}

// An agent is told and checked the same way (#1200): the shader of a material is a reference to a file, never inline.
BOOST_AUTO_TEST_CASE(TheShaderOfAMaterial_IsAReferenceOnly_InTheSchemaAndItsChecks)
{
	const desc::type_schema* material = descs->find_schema("material_desc");
	BOOST_REQUIRE(material);
	const desc::field_schema* shader = material->find_field("/shader");
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->reference_only);

	const json::object document = desc::to_json_schema(*material, descs->schemas());
	const json::object& property = document.at("properties").as_object().at("shader").as_object();
	BOOST_REQUIRE(property.contains("oneOf"));
	const json::object& as_object = property.at("oneOf").as_array().at(1).as_object();
	BOOST_TEST(as_object.at("additionalProperties").as_bool() == false);
	BOOST_TEST(!as_object.at("properties").as_object().contains("__type"));

	const auto check = [&](std::string_view patch) {
		return desc::check_override_object(*material, json::parse(patch).as_object(), nullptr, &descs->schemas()).status;
	};
	BOOST_TEST((check(R"({"shader":"res://shaders/scene.shader.desc"})") == desc::override_status::valid));
	BOOST_TEST((check(R"({"shader":{"guid":"77f4fc60-9a12-4df0-8471-9a57d3e400db","path":"res://shaders/scene.shader.desc"}})") == desc::override_status::valid));
	BOOST_TEST((check(R"({"shader":{"__type":"shader_desc","vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"}})")
		== desc::override_status::bad_value));
}

// #1203: a file with per-backend overrides saves to its own bytes: the backends by name, in each only the stages it names.
BOOST_AUTO_TEST_CASE(BackendOverridesSaveToTheBytesOfTheirFile)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const std::string text =
		"{\n"
		"    \"__type\" : \"shader_desc\",\n"
		"    \"__version\" : 1,\n"
		"    \"vertex\" : \"res://shaders/scene.vert\",\n"
		"    \"fragment\" : \"res://shaders/scene.frag\",\n"
		"    \"defines\" : [],\n"
		"    \"backends\" : {\n"
		"        \"metal\" : {\n"
		"            \"vertex\" : \"res://shaders/metal/scene.vert\",\n"
		"            \"fragment\" : \"res://shaders/metal/scene.frag\"\n"
		"        },\n"
		"        \"vulkan\" : {\n"
		"            \"fragment\" : \"res://shaders/vulkan/scene.frag\"\n"
		"        }\n"
		"    }\n"
		"}\n";
	const res::tag tag = res::tag::make("shaders/over.shader.desc");
	ram_res.files[tag] = test_util::to_bytes(text);

	const auto shader = load<rnd::shader_desc>(tag);
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->backends.size(), 2u);
	BOOST_TEST(shader->backends.at("metal").vertex.string() == "res://shaders/metal/scene.vert");
	BOOST_TEST(!shader->backends.at("metal").geometry.is_valid());
	BOOST_TEST(!shader->backends.at("vulkan").vertex.is_valid());
	BOOST_TEST(shader->backends.at("vulkan").fragment.string() == "res://shaders/vulkan/scene.frag");

	const std::vector<std::byte> saved = adapter.serialize(tag, shader);
	BOOST_CHECK_MESSAGE(saved == ram_res.files.at(tag), "the file with backends did not save to its own bytes");
}

BOOST_AUTO_TEST_CASE(StagesFor_PutsTheStagesABackendNamesOverTheSharedOnes)
{
	rnd::shader_desc shader;
	shader.vertex = res::tag{ "res://shaders/scene.vert" };
	shader.fragment = res::tag{ "res://shaders/scene.frag" };
	shader.backends["vulkan"] = rnd::shader_stage_sources{ .vertex = res::tag{}, .fragment = res::tag{ "res://shaders/vk.frag" }, .geometry = res::tag{} };
	shader.backends["metal"] = rnd::shader_stage_sources{ .vertex = res::tag{ "res://shaders/mtl.vert" },
		.fragment = res::tag{ "res://shaders/mtl.frag" }, .geometry = res::tag{ "res://shaders/mtl.geom" } };
	shader.backends["webgpu"] = rnd::shader_stage_sources{ .vertex = res::tag{ "res://shaders/w.vert" }, .fragment = res::tag{}, .geometry = res::tag{} };

	const rnd::shader_stage_sources shared = shader.stages_for("opengl");
	BOOST_TEST(shared.vertex == shader.vertex);
	BOOST_TEST(shared.fragment == shader.fragment);
	BOOST_TEST(!shared.geometry.is_valid());

	const rnd::shader_stage_sources partial = shader.stages_for("vulkan");
	BOOST_TEST(partial.vertex == shader.vertex);
	BOOST_TEST(partial.fragment.string() == "res://shaders/vk.frag");
	BOOST_TEST(!partial.geometry.is_valid());

	const rnd::shader_stage_sources full = shader.stages_for("metal");
	BOOST_TEST(full.vertex.string() == "res://shaders/mtl.vert");
	BOOST_TEST(full.fragment.string() == "res://shaders/mtl.frag");
	BOOST_TEST(full.geometry.string() == "res://shaders/mtl.geom");

	// A name outside the known list is still an override; a name no entry has is the shared stages.
	BOOST_TEST(shader.stages_for("webgpu").vertex.string() == "res://shaders/w.vert");
	const rnd::shader_stage_sources unknown = shader.stages_for("d3d12");
	BOOST_TEST(unknown.vertex == shader.vertex);
	BOOST_TEST(unknown.fragment == shader.fragment);
	BOOST_TEST(!unknown.geometry.is_valid());

	// The runtime reads the shared stages only (#1029).
	BOOST_TEST(shader.config().cdata.program.get_fragment_shader() == shader.fragment);
}

BOOST_AUTO_TEST_CASE(ABackendOverride_IsCheckedLikeTheSharedStages_AndAnUnknownOrEmptyOneIsAWarning)
{
	put("over.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"backends":{"vulkan":{"fragment":"res://shaders/a.vert"},"webgpu":{"vertex":"res://shaders/w.vert"},"metal":{}}})");
	const auto items = diagnostics_of(tag_of("over.shader.desc"));
	const res::diagnostic* wrong = at(items, "/backends/vulkan/fragment");
	BOOST_REQUIRE_MESSAGE(wrong, "no diagnostic at /backends/vulkan/fragment");
	BOOST_TEST((wrong->severity == res::diagnostic_severity::warning));
	BOOST_TEST(wrong->kind == res::diagnostic_kind::schema);
	BOOST_TEST(wrong->reason.find(".frag") != std::string::npos);
	const res::diagnostic* unknown = at(items, "/backends/webgpu");
	BOOST_REQUIRE_MESSAGE(unknown, "no diagnostic at /backends/webgpu");
	BOOST_TEST(unknown->reason.find("unknown backend 'webgpu'") != std::string::npos);
	BOOST_TEST(!at(items, "/backends/webgpu/vertex"));
	const res::diagnostic* empty = at(items, "/backends/metal");
	BOOST_REQUIRE_MESSAGE(empty, "no diagnostic at /backends/metal");
	BOOST_TEST(empty->reason.find("names no stage") != std::string::npos);
	BOOST_TEST(!at(items, "/vertex"));
	BOOST_TEST(!at(items, "/fragment"));
	BOOST_TEST(items.size() == 3u);
	// The values stay as written.
	const auto shader = load<rnd::shader_desc>(tag_of("over.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->backends.at("webgpu").vertex.string() == "res://shaders/w.vert");
	BOOST_TEST(shader->backends.at("vulkan").fragment.string() == "res://shaders/a.vert");

	put("fine_over.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"backends":{"opengl":{"geometry":"res://shaders/a.geom"},"d3d12":{"vertex":"res://shaders/d.vert","fragment":"res://shaders/d.frag"}}})");
	BOOST_TEST(diagnostics_of(tag_of("fine_over.shader.desc")).empty());
}

BOOST_AUTO_TEST_CASE(TheOverridesAreAMapOfARegisteredStructure)
{
	const desc::type_schema* schema = descs->find_schema("shader_desc");
	BOOST_REQUIRE(schema);
	BOOST_TEST(schema->is_document);
	const desc::field_schema* backends = schema->find_field("/backends");
	BOOST_REQUIRE(backends);
	BOOST_TEST((backends->kind == desc::field_kind::map));
	BOOST_TEST((backends->element == desc::field_kind::structure));
	BOOST_TEST(backends->ref_type == "shader_stage_sources");
	const desc::type_schema* stages = descs->find_schema("shader_stage_sources");
	BOOST_REQUIRE(stages);
	BOOST_TEST((stages->kind == desc::schema_kind::structure));
	BOOST_TEST(stages->fields.size() == 3u);
}

// The schema drops a key the structure does not have, and a save would lose it: the load says so.
BOOST_AUTO_TEST_CASE(AKeyOfAnOverrideThatIsNoStage_IsAWarningAtItsKey)
{
	put("typo.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"backends":{"vulkan":{"fragmnet":"res://shaders/v.frag","fragment":"res://shaders/v.frag"},"metal":{"compute":"res://shaders/m.comp"}}})");
	const auto items = diagnostics_of(tag_of("typo.shader.desc"));
	const res::diagnostic* typo = at(items, "/backends/vulkan/fragmnet");
	BOOST_REQUIRE_MESSAGE(typo, "no diagnostic at /backends/vulkan/fragmnet");
	BOOST_TEST((typo->severity == res::diagnostic_severity::warning));
	BOOST_TEST(typo->kind == res::diagnostic_kind::schema);
	BOOST_TEST(typo->reason == "unknown stage 'fragmnet' in the override of 'vulkan'");
	const res::diagnostic* compute = at(items, "/backends/metal/compute");
	BOOST_REQUIRE_MESSAGE(compute, "no diagnostic at /backends/metal/compute");
	BOOST_TEST(compute->reason == "unknown stage 'compute' in the override of 'metal'");
	// With its only key unknown, the metal override names no stage either.
	BOOST_TEST(at(items, "/backends/metal"));
	BOOST_TEST(!at(items, "/backends/vulkan"));
	BOOST_TEST(!at(items, "/backends/vulkan/fragment"));
}

// A null is no map: the schema's own warning at the key, and the overrides stay empty.
BOOST_AUTO_TEST_CASE(NullBackends_LoadAsNone_WithTheSchemasWarning)
{
	put("null.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag","backends":null})");
	const auto shader = load<rnd::shader_desc>(tag_of("null.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->backends.empty());
	BOOST_TEST(!ser(*shader).contains("backends"));
	const auto items = diagnostics_of(tag_of("null.shader.desc"));
	const res::diagnostic* null_value = at(items, "/backends");
	BOOST_REQUIRE_MESSAGE(null_value, "no diagnostic at /backends");
	BOOST_TEST(null_value->reason.find("does not fit") != std::string::npos, null_value->reason);
	BOOST_TEST(items.size() == 1u);
}

BOOST_AUTO_TEST_CASE(EmptyBackends_AreLeftOutOnSave)
{
	put("empty.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag","backends":{}})");
	const auto shader = load<rnd::shader_desc>(tag_of("empty.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->backends.empty());
	BOOST_TEST(!ser(*shader).contains("backends"));
	BOOST_TEST(diagnostics_of(tag_of("empty.shader.desc")).empty());
}

// A backend name is a JSON object key: "/" and "~" are escaped in the warnings' pointers, and the name round-trips.
BOOST_AUTO_TEST_CASE(ABackendNameWithSlashAndTilde_IsEscapedInPointers_AndRoundTrips)
{
	put("escaped.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"backends":{"a/b~c":{"fragment":"res://shaders/x.vert","x/y~z":"res://shaders/x.frag"}}})");
	const auto items = diagnostics_of(tag_of("escaped.shader.desc"));
	const res::diagnostic* unknown = at(items, "/backends/a~1b~0c");
	BOOST_REQUIRE_MESSAGE(unknown, "no diagnostic at /backends/a~1b~0c");
	BOOST_TEST(unknown->reason == "unknown backend 'a/b~c'");
	BOOST_TEST(at(items, "/backends/a~1b~0c/fragment"));
	const res::diagnostic* stage = at(items, "/backends/a~1b~0c/x~1y~0z");
	BOOST_REQUIRE_MESSAGE(stage, "no diagnostic at /backends/a~1b~0c/x~1y~0z");
	BOOST_TEST(stage->reason == "unknown stage 'x/y~z' in the override of 'a/b~c'");

	const auto shader = load<rnd::shader_desc>(tag_of("escaped.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->stages_for("a/b~c").fragment.string() == "res://shaders/x.vert");
	const json::object written = ser(*shader);
	BOOST_TEST(written.at("backends").as_object().contains("a/b~c"));
	rnd::shader_desc back;
	back.deserialize(*descs, written);
	BOOST_TEST(json::value(ser(back)) == json::value(written));
}

BOOST_AUTO_TEST_CASE(ABackendNameThatDiffersOnlyInCase_GetsAHint)
{
	put("case.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"backends":{"Vulkan":{"fragment":"res://shaders/v.frag"}}})");
	const auto items = diagnostics_of(tag_of("case.shader.desc"));
	const res::diagnostic* named = at(items, "/backends/Vulkan");
	BOOST_REQUIRE_MESSAGE(named, "no diagnostic at /backends/Vulkan");
	BOOST_TEST(named->reason == "unknown backend 'Vulkan': did you mean 'vulkan'?");
	const auto shader = load<rnd::shader_desc>(tag_of("case.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->stages_for("vulkan").fragment.string() == "res://shaders/a.frag");
}

// #1461: "parameters" is written only when the list has entries, in its order, a one-component default as a number and a
// float as its shortest text (0.01, not 0.009999999776482582).
BOOST_AUTO_TEST_CASE(AParameterListSavesToTheBytesOfItsFile)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const std::string text =
		"{\n"
		"    \"__type\" : \"shader_desc\",\n"
		"    \"__version\" : 1,\n"
		"    \"vertex\" : \"res://shaders/scene.vert\",\n"
		"    \"fragment\" : \"res://shaders/scene.frag\",\n"
		"    \"defines\" : [],\n"
		"    \"parameters\" : [\n"
		"        {\n"
		"            \"name\" : \"glow\",\n"
		"            \"type\" : \"float\",\n"
		"            \"default\" : 0.25,\n"
		"            \"range\" : [0.0, 1.0, 0.01],\n"
		"            \"label\" : \"Glow\"\n"
		"        },\n"
		"        {\n"
		"            \"name\" : \"tint\",\n"
		"            \"type\" : \"color\",\n"
		"            \"default\" : [1.0, 0.5, 0.0, 1.0]\n"
		"        },\n"
		"        {\n"
		"            \"name\" : \"offset\",\n"
		"            \"type\" : \"vec3\",\n"
		"            \"default\" : [0.0, 0.0, 0.0]\n"
		"        }\n"
		"    ]\n"
		"}\n";
	const res::tag tag = res::tag::make("shaders/params.shader.desc");
	ram_res.files[tag] = test_util::to_bytes(text);

	const auto shader = load<rnd::shader_desc>(tag);
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->parameters.size(), 3u);
	BOOST_TEST(shader->parameters[0].name == "glow");
	BOOST_TEST((shader->parameters[0].type == rnd::param_type::f32));
	BOOST_TEST((shader->parameters[0].range == std::vector<float>{ 0.0f, 1.0f, 0.01f }));
	BOOST_TEST(shader->parameters[0].label == "Glow");
	BOOST_TEST((shader->parameters[1].type == rnd::param_type::vec4));
	BOOST_TEST(shader->parameters[1].color);
	BOOST_TEST((shader->parameters[1].default_value == std::vector<float>{ 1.0f, 0.5f, 0.0f, 1.0f }));
	BOOST_TEST((shader->parameters[2].type == rnd::param_type::vec3));
	BOOST_TEST(shader->parameters[2].label.empty());

	// A file from before #1461 PR 3 (no "name", no "samplers") gets neither on save.
	BOOST_TEST(shader->name.empty());
	BOOST_TEST(shader->samplers.empty());
	BOOST_TEST(shader->display_name() == "params");

	const std::vector<std::byte> saved = adapter.serialize(tag, shader);
	BOOST_CHECK_MESSAGE(saved == ram_res.files.at(tag), "the file with parameters did not save to its own bytes");

	BOOST_TEST(!ser(program({})).contains("parameters"));
}

// An entry with a problem is a warning at its pointer and is kept as written, so a save loses nothing the person wrote;
// what cannot be a member of the block is no member of it.
BOOST_AUTO_TEST_CASE(AParameterWithAProblem_IsAWarningAtItsPointer_AndIsKeptAsWritten)
{
	put("bad.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"parameters":[
			{"name":"2fast","type":"float"},
			{"name":"gl_Color","type":"float"},
			{"name":"ok","type":"float","default":0.5,"range":[1,0]},
			{"name":"ok","type":"vec2"},
			{"name":"spin","type":"quat"},
			{"name":"tint","type":"color","default":[1,1,1]},
			{"name":"far","type":"float","default":5,"range":[0,1],"unit":"m"},
			7
		]})");
	const auto items = diagnostics_of(tag_of("bad.shader.desc"));
	for (const char* pointer : { "/parameters/0/name", "/parameters/1/name", "/parameters/2/range", "/parameters/3/name",
		"/parameters/4/type", "/parameters/5/default", "/parameters/6/default", "/parameters/6/unit", "/parameters/7" }) {
		BOOST_TEST_CONTEXT(pointer) {
			const res::diagnostic* item = at(items, pointer);
			BOOST_REQUIRE_MESSAGE(item, "no diagnostic");
			BOOST_TEST((item->severity == res::diagnostic_severity::warning));
		}
	}
	BOOST_TEST(at(items, "/parameters/3/name")->reason.find("declared twice") != std::string::npos);

	const auto shader = load<rnd::shader_desc>(tag_of("bad.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->parameters.size(), 8u);
	std::vector<std::string> usable;
	for (const rnd::shader_parameter& parameter : shader->parameters) {
		if (parameter.usable) usable.push_back(parameter.name);
	}
	BOOST_TEST((usable == std::vector<std::string>{ "ok", "far" }));
	BOOST_TEST(shader->parameters[2].range.empty());
	BOOST_TEST((shader->parameters[6].range == std::vector<float>{ 0.0f, 1.0f }));
	const rnd::material_block block = shader->material();
	BOOST_REQUIRE_EQUAL(block.members.size(), 2u);
	BOOST_TEST(block.members[1].name == "far");

	// An entry that is no member goes back as it was read; a usable one is written from its fields, so an edit of them is
	// what a save keeps (its dropped range and unknown key go).
	shader->parameters[6].label = "Far plane";
	const json::value written = ser(*shader).at("parameters");
	const json::value read = json::parse(R"([{"name":"2fast","type":"float"},{"name":"gl_Color","type":"float"},
		{"name":"ok","type":"float","default":0.5,"range":[1,0]},{"name":"ok","type":"vec2"},{"name":"spin","type":"quat"},
		{"name":"tint","type":"color","default":[1,1,1]},{"name":"far","type":"float","default":5,"range":[0,1],"unit":"m"},7])");
	BOOST_REQUIRE(written.is_array());
	BOOST_REQUIRE_EQUAL(written.as_array().size(), 8u);
	for (const std::size_t index : { 0u, 1u, 3u, 4u, 5u, 7u }) {
		BOOST_TEST_CONTEXT(index) {
			BOOST_TEST(shader->parameters[index].written == read.as_array()[index]);
			BOOST_TEST(json::serialize(written.as_array()[index]) == json::serialize(read.as_array()[index]));
		}
	}
	BOOST_TEST(shader->parameters[2].written.is_null());
	BOOST_TEST(written.as_array()[2] == json::parse(R"({"name":"ok","type":"float","default":0.5})"));
	const json::object& far = written.as_array()[6].as_object();
	BOOST_TEST(far.at("label").as_string() == "Far plane");
	BOOST_TEST(!far.contains("unit"));
}

// #1461 PR 3: "name" and "samplers" are read and written back; a sampler with a problem is a warning at its pointer, kept
// as written and not usable; a shader without them writes neither and is called by its file name.
BOOST_AUTO_TEST_CASE(NameAndSamplers_AreReadAndWrittenBack_ASamplerWithAProblemIsKeptAsWritten)
{
	put("named.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"name":"Glass",
		"samplers":[
			{"slot":0,"name":"tint","label":"Tint map"},
			{"slot":6,"name":"far"},
			{"slot":0,"name":"again"},
			{"slot":1,"name":"tint"},
			{"slot":2,"name":"2bad"},
			{"slot":2,"name":"mask","unit":"x"},
			"x"
		]})");
	const auto items = diagnostics_of(tag_of("named.shader.desc"));
	for (const char* pointer : { "/samplers/1/slot", "/samplers/2/slot", "/samplers/3/name", "/samplers/4/name", "/samplers/5/unit",
		"/samplers/6" }) {
		BOOST_TEST_CONTEXT(pointer) {
			const res::diagnostic* item = at(items, pointer);
			BOOST_REQUIRE_MESSAGE(item, "no diagnostic");
			BOOST_TEST((item->severity == res::diagnostic_severity::warning));
		}
	}
	BOOST_TEST(!at(items, "/samplers/0/slot"));
	BOOST_TEST(at(items, "/samplers/2/slot")->reason.find("declared twice") != std::string::npos);

	const auto shader = load<rnd::shader_desc>(tag_of("named.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(shader->display_name() == "Glass");
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 7u);
	BOOST_REQUIRE(shader->sampler(0));
	BOOST_TEST(shader->sampler(0)->name == "tint");
	BOOST_TEST(shader->sampler(0)->label == "Tint map");
	BOOST_TEST(!shader->sampler(1));
	BOOST_REQUIRE(shader->sampler(2));
	BOOST_TEST(shader->sampler(2)->name == "mask");
	BOOST_TEST(shader->sampler(2)->label.empty());

	const json::value written = ser(*shader).at("samplers");
	const json::value read = json::parse(R"([{"slot":0,"name":"tint","label":"Tint map"},{"slot":6,"name":"far"},
		{"slot":0,"name":"again"},{"slot":1,"name":"tint"},{"slot":2,"name":"2bad"},{"slot":2,"name":"mask"},"x"])");
	BOOST_TEST(written == read);
	BOOST_TEST(ser(*shader).at("name").as_string() == "Glass");

	const json::object plain = ser(program({}));
	BOOST_TEST(!plain.contains("name"));
	BOOST_TEST(!plain.contains("samplers"));
	put("plain_named.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag"})");
	const auto unnamed = load<rnd::shader_desc>(tag_of("plain_named.shader.desc"));
	BOOST_REQUIRE(unnamed);
	BOOST_TEST(unnamed->display_name() == "plain_named");
	BOOST_TEST(!unnamed->sampler(0));
}

// #2042.
BOOST_AUTO_TEST_CASE(TheColorOfASampler_IsReadAndWrittenBack_AWrongOneIsAWarning)
{
	put("colored.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"samplers":[{"slot":0,"name":"mask","color":false},{"slot":1,"name":"paint","color":true},{"slot":2,"name":"odd","color":"yes"}]})");
	const auto items = diagnostics_of(tag_of("colored.shader.desc"));
	BOOST_TEST(items.size() == 1u);
	BOOST_REQUIRE(at(items, "/samplers/2/color"));
	const auto shader = load<rnd::shader_desc>(tag_of("colored.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 3u);
	BOOST_TEST((shader->samplers[0].color == std::optional<bool>{ false }));
	BOOST_TEST((shader->samplers[1].color == std::optional<bool>{ true }));
	BOOST_TEST(!shader->samplers[2].color.has_value());
	BOOST_TEST(ser(*shader).at("samplers") == json::parse(
		R"([{"slot":0,"name":"mask","color":false},{"slot":1,"name":"paint","color":true},{"slot":2,"name":"odd","color":"yes"}])"));
}

// #2044: a wrong define is a warning at its pointer, is not used, and stays in the file.
BOOST_AUTO_TEST_CASE(TheDefineOfASampler_IsReadAndWrittenBack_AWrongOneIsAWarningAndNotUsed)
{
	const char* samplers = R"([{"slot":0,"name":"base","define":"USE_BASE_MAP"},{"slot":1,"name":"again","define":"USE_BASE_MAP"},
		{"slot":2,"name":"spaced","define":"USE A"},{"slot":3,"name":"engines","define":"OPAQUE"},
		{"slot":4,"name":"param","type":"2d","define":"glow"},{"slot":5,"name":"phong","define":"shininess"}])";
	put("mapped.shader.desc", std::string{ R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"parameters":[{"name":"glow","type":"float","default":1.0}],"samplers":)" } + samplers + "}");
	const auto items = diagnostics_of(tag_of("mapped.shader.desc"));
	BOOST_TEST(items.size() == 5u);
	const auto shader = load<rnd::shader_desc>(tag_of("mapped.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 6u);
	BOOST_TEST(shader->samplers[0].define == "USE_BASE_MAP");
	for (std::size_t i = 1; i < shader->samplers.size(); ++i) {
		BOOST_TEST_CONTEXT(i) {
			BOOST_TEST(at(items, std::format("/samplers/{}/define", i)));
			BOOST_TEST(shader->samplers[i].usable);
			BOOST_TEST(shader->samplers[i].define.empty());
		}
	}
	BOOST_TEST(ser(*shader).at("samplers") == json::parse(samplers));
}

// The map would turn on what the shader has for a pass, or could not turn off what is always on.
BOOST_AUTO_TEST_CASE(TheDefineOfASampler_ThatTheShaderSetsItself_IsAWarningAndNotUsed)
{
	const char* samplers = R"([{"slot":3,"name":"wear","define":"DEPTH_ONLY"},{"slot":4,"name":"dust","define":"DUSTY"},
		{"slot":5,"name":"moss","define":"USE_MOSS_MAP"}])";
	put("own_defines.shader.desc", std::string{ R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"defines":["DUSTY 2"],"passes":{"depth_only":{"defines":["DEPTH_ONLY\t1"]}},"samplers":)" } + samplers + "}");
	const auto items = diagnostics_of(tag_of("own_defines.shader.desc"));
	BOOST_TEST(items.size() == 2u);
	BOOST_TEST(at(items, "/samplers/0/define"));
	BOOST_TEST(at(items, "/samplers/1/define"));
	const auto shader = load<rnd::shader_desc>(tag_of("own_defines.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 3u);
	BOOST_TEST(shader->samplers[0].define.empty());
	BOOST_TEST(shader->samplers[1].define.empty());
	BOOST_TEST(shader->samplers[2].define == "USE_MOSS_MAP");
	BOOST_TEST(ser(*shader).at("samplers") == json::parse(samplers));
}

BOOST_AUTO_TEST_CASE(TheDefinesTheEngineOrGlslOwns_AreNoDefinesOfASampler)
{
	for (const char* define : { "ALPHA_TEST", "LIGHTS_ENABLED", "USE_ANIMATION", "LINEAR_OUTPUT", "PREMULTIPLIED_TEXTURE", "PASS_PARAM_curve",
		"SNK_MAP", "samplerUv", "texture", "vec4", "gl_Map", "GL_map", "defined", "A__B", "" }) {
		BOOST_TEST_CONTEXT(define) {
			std::vector<rnd::shader_sampler> read;
			const json::value in = json::parse(std::format(R"([{{"slot":0,"name":"map","define":"{}"}}])", define));
			BOOST_REQUIRE(rnd::shader_samplers_from_json(read, in, ""));
			BOOST_REQUIRE_EQUAL(read.size(), 1u);
			BOOST_TEST(read[0].define.empty());
		}
	}
}

BOOST_AUTO_TEST_CASE(TheDefineOfASlot_IsTheShaders_ElseThatOfPhong_AndACubeHasNone)
{
	const auto with = [](std::vector<rnd::shader_sampler> samplers) {
		rnd::shader_desc shader = program({});
		shader.samplers = std::move(samplers);
		return shader;
	};
	BOOST_TEST(rnd::map_define(nullptr, 0) == "USE_TXM_AS_DIFFUSE");
	BOOST_TEST(rnd::map_define(nullptr, 1) == "USE_SPECULAR_MAP");
	for (std::uint32_t slot = 2; slot < rnd::bindings::material_texture_count; ++slot) BOOST_TEST(rnd::map_define(nullptr, slot).empty());
	const rnd::shader_desc named = with({ { .slot = 0, .name = "base" }, { .slot = 4, .name = "glow", .define = "USE_GLOW_MAP" } });
	BOOST_TEST(rnd::map_define(&named, 0) == "USE_TXM_AS_DIFFUSE");
	BOOST_TEST(rnd::map_define(&named, 1) == "USE_SPECULAR_MAP");
	BOOST_TEST(rnd::map_define(&named, 4) == "USE_GLOW_MAP");
	const rnd::shader_desc sky = with({ { .slot = 0, .name = "sky", .type = rnd::sampler_type::texture_cube } });
	BOOST_TEST(rnd::map_define(&sky, 0).empty());
	// Named by another slot: emptying slot 0 must not turn that one's map off.
	const rnd::shader_desc moved = with({ { .slot = 0, .name = "mask" }, { .slot = 3, .name = "base", .define = "USE_TXM_AS_DIFFUSE" } });
	BOOST_TEST(rnd::map_define(&moved, 0).empty());
	BOOST_TEST(rnd::map_define(&moved, 3) == "USE_TXM_AS_DIFFUSE");
	const rnd::shader_desc alone = with({ { .slot = 3, .name = "base", .define = "USE_TXM_AS_DIFFUSE" } });
	BOOST_TEST(rnd::map_define(&alone, 0).empty());
}

// #1553: "type" of a sampler is "2d" or "cube", absent is 2d. A cube is written back with its type, a 2D sampler without one, so
// a file from before this field is saved as it was; another value (a letter case, a number, a later version's type) is a warning at
// its pointer, the sampler reads as 2D and the entry is written back as the file had it.
BOOST_AUTO_TEST_CASE(ASamplerType_IsReadAndWrittenBack_AFileWithoutOneIsSavedAsItWas)
{
	put("typed.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"samplers":[
			{"slot":0,"name":"sky","type":"cube"},
			{"slot":1,"name":"flat","type":"2d"},
			{"slot":2,"name":"plain"},
			{"slot":3,"name":"bumps","type":"normal"}
		]})");
	BOOST_TEST(diagnostics_of(tag_of("typed.shader.desc")).empty());
	const auto shader = load<rnd::shader_desc>(tag_of("typed.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 4u);
	BOOST_TEST((shader->sampler(3)->type == rnd::sampler_type::normal_map));
	BOOST_TEST((shader->sampler(0)->type == rnd::sampler_type::texture_cube));
	BOOST_TEST((shader->sampler(1)->type == rnd::sampler_type::texture_2d));
	BOOST_TEST((shader->sampler(2)->type == rnd::sampler_type::texture_2d));
	const json::value expected = json::parse(R"([{"slot":0,"name":"sky","type":"cube"},{"slot":1,"name":"flat"},{"slot":2,"name":"plain"},{"slot":3,"name":"bumps","type":"normal"}])");
	BOOST_TEST(ser(*shader).at("samplers") == expected);

	put("untyped.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"samplers":[{"slot":0,"name":"tint","label":"Tint map"},{"slot":2,"name":"mask"}]})");
	BOOST_TEST(diagnostics_of(tag_of("untyped.shader.desc")).empty());
	const auto untyped = load<rnd::shader_desc>(tag_of("untyped.shader.desc"));
	BOOST_REQUIRE(untyped);
	const json::value untyped_samplers = ser(*untyped).at("samplers");
	BOOST_TEST(untyped_samplers == json::parse(R"([{"slot":0,"name":"tint","label":"Tint map"},{"slot":2,"name":"mask"}])"));
	for (const json::value& sampler : untyped_samplers.as_array()) {
		BOOST_TEST(!sampler.as_object().contains("type"));
	}
	BOOST_TEST((rnd::sampler_type_name(rnd::sampler_type::texture_2d) == "2d"));
	BOOST_TEST((rnd::sampler_type_name(rnd::sampler_type::texture_cube) == "cube"));
	BOOST_TEST((rnd::sampler_type_name(rnd::sampler_type::normal_map) == "normal"));
}

// A "type" this version does not know (another letter case, a number, a later version's word) is a warning at its pointer; the
// sampler stays usable and reads as 2D, and a save writes the entry as the file had it.
BOOST_AUTO_TEST_CASE(AnUnknownSamplerType_IsAWarning_ReadsAs2D_AndSurvivesASave)
{
	for (const char* value : { "\"volume\"", "\"Cube\"", "3", "null", "[\"cube\"]" }) {
		BOOST_TEST_CONTEXT(value) {
			const std::string entry = std::format(R"({{"slot":0,"name":"odd","type":{}}})", value);
			put("odd_type.shader.desc", std::format(R"({{"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
				"samplers":[{}]}})", entry));
			const auto items = diagnostics_of(tag_of("odd_type.shader.desc"));
			const res::diagnostic* item = at(items, "/samplers/0/type");
			BOOST_REQUIRE_MESSAGE(item, "no diagnostic");
			BOOST_TEST((item->severity == res::diagnostic_severity::warning));
			const auto shader = load<rnd::shader_desc>(tag_of("odd_type.shader.desc"));
			BOOST_REQUIRE(shader);
			BOOST_REQUIRE(shader->sampler(0));
			BOOST_TEST((shader->sampler(0)->type == rnd::sampler_type::texture_2d));
			BOOST_TEST(shader->sampler(0)->usable);
			BOOST_TEST(ser(*shader).at("samplers") == json::parse(std::format("[{}]", entry)));
		}
	}
}

// #1461 PR 3 review: a slot that is negative, fractional, a text, past the last texture slot or absent makes the sampler
// unusable (a warning at the slot, the entry kept as written); the other samplers stay usable.
BOOST_AUTO_TEST_CASE(ASlotThatIsNoSlotNumber_LeavesTheSamplerUnusable_AndKeptAsWritten)
{
	put("slots.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"samplers":[
			{"slot":-1,"name":"negative"},
			{"slot":1.5,"name":"fraction"},
			{"slot":"2","name":"text"},
			{"slot":99,"name":"far"},
			{"name":"absent"},
			{"slot":2,"name":"fine"}
		]})");
	const auto items = diagnostics_of(tag_of("slots.shader.desc"));
	for (const char* pointer : { "/samplers/0/slot", "/samplers/1/slot", "/samplers/2/slot", "/samplers/3/slot", "/samplers/4/slot" }) {
		BOOST_TEST_CONTEXT(pointer) {
			const res::diagnostic* item = at(items, pointer);
			BOOST_REQUIRE_MESSAGE(item, "no diagnostic");
			BOOST_TEST((item->severity == res::diagnostic_severity::warning));
		}
	}
	const auto shader = load<rnd::shader_desc>(tag_of("slots.shader.desc"));
	BOOST_REQUIRE(shader);
	BOOST_REQUIRE_EQUAL(shader->samplers.size(), 6u);
	for (std::size_t i = 0; i < 5; ++i) BOOST_TEST(!shader->samplers[i].usable);
	BOOST_TEST(!shader->sampler(1));
	BOOST_REQUIRE(shader->sampler(2));
	BOOST_TEST(shader->sampler(2)->name == "fine");

	const json::value written = ser(*shader).at("samplers");
	BOOST_TEST(written == json::parse(R"([{"slot":-1,"name":"negative"},{"slot":1.5,"name":"fraction"},{"slot":"2","name":"text"},
		{"slot":99,"name":"far"},{"name":"absent"},{"slot":2,"name":"fine"}])"));
}

// The phong library reads albedo, emissive, shininess and alpha_cutoff with their phong types, also in the z prepass of any
// material: declared with another type, they are no member.
BOOST_AUTO_TEST_CASE(APhongNameOfAnotherType_IsNoMember)
{
	put("phong_types.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"parameters":[
			{"name":"albedo","type":"float"},
			{"name":"emissive","type":"vec3"},
			{"name":"shininess","type":"vec2"},
			{"name":"alpha_cutoff","type":"color"},
			{"name":"albedo","type":"color","default":[1,1,1,1]},
			{"name":"shininess","type":"float","default":8}
		]})");
	const auto items = diagnostics_of(tag_of("phong_types.shader.desc"));
	for (const char* pointer : { "/parameters/0/type", "/parameters/1/type", "/parameters/2/type", "/parameters/3/type" }) {
		BOOST_TEST_CONTEXT(pointer) {
			const res::diagnostic* item = at(items, pointer);
			BOOST_REQUIRE(item);
			BOOST_TEST(item->reason.find("phong library") != std::string::npos);
		}
	}
	const auto shader = load<rnd::shader_desc>(tag_of("phong_types.shader.desc"));
	BOOST_REQUIRE(shader);
	const rnd::material_block block = shader->material();
	BOOST_REQUIRE_EQUAL(block.members.size(), 2u);
	BOOST_TEST(block.members[0].name == "albedo");
	BOOST_TEST((block.members[0].type == rnd::param_type::vec4));
	BOOST_TEST(block.members[1].name == "shininess");
}

// A member of MaterialParams is a global name of the program: a GLSL word, a built-in function, a name the engine's shaders
// declare and the engine's prefix cannot be one; a number that is no finite float is no default and no range.
BOOST_AUTO_TEST_CASE(AReservedNameOrANumberThatIsNoFloat_IsNoMember)
{
	put("reserved.shader.desc", R"({"__type":"shader_desc","vertex":"res://shaders/a.vert","fragment":"res://shaders/a.frag",
		"parameters":[
			{"name":"float","type":"float"},
			{"name":"texture","type":"float"},
			{"name":"sample","type":"float"},
			{"name":"cameraPosition","type":"vec3"},
			{"name":"SNK_glow","type":"float"},
			{"name":"snk_glow","type":"float"},
			{"name":"sampler2D","type":"float"},
			{"name":"dmat3x4","type":"float"},
			{"name":"huge","type":"float","default":1e39},
			{"name":"wide","type":"float","default":0.5,"range":[0,1e39]},
			{"name":"samplerCount","type":"float"},
			{"name":"textured","type":"float"},
			{"name":"param_glow","type":"float"},
			{"name":"own_param_glow","type":"float"},
			{"name":"_glow","type":"float"}
		]})");
	const auto items = diagnostics_of(tag_of("reserved.shader.desc"));
	for (const char* pointer : { "/parameters/0/name", "/parameters/1/name", "/parameters/2/name", "/parameters/3/name",
		"/parameters/4/name", "/parameters/5/name", "/parameters/6/name", "/parameters/7/name", "/parameters/8/default",
		"/parameters/9/range", "/parameters/12/name", "/parameters/13/name",
		"/parameters/14/name" }) {
		BOOST_TEST_CONTEXT(pointer) {
			BOOST_TEST(at(items, pointer) != nullptr);
		}
	}
	BOOST_TEST(at(items, "/parameters/1/name")->reason.find("built-in function") != std::string::npos);
	BOOST_TEST(at(items, "/parameters/3/name")->reason.find("engine's shaders") != std::string::npos);
	BOOST_TEST(at(items, "/parameters/4/name")->reason.find("snk_") != std::string::npos);
	BOOST_TEST(at(items, "/parameters/10/name") == nullptr);

	const auto shader = load<rnd::shader_desc>(tag_of("reserved.shader.desc"));
	BOOST_REQUIRE(shader);
	const rnd::material_block block = shader->material();
	std::vector<std::string> members;
	for (const rnd::material_block_member& member : block.members) members.push_back(member.name);
	// "wide" keeps its default, its range is dropped; a sampler word is a type only with a dimension, Cube or Buffer after it.
	BOOST_TEST((members == std::vector<std::string>{ "wide", "samplerCount", "textured" }));
	BOOST_TEST(shader->parameters[9].range.empty());
}

// The global names a GLSL file declares, as far as a member of MaterialParams can clash with them: #define names, and at
// file scope (outside parentheses) the names of functions, variables, structs and blocks, and the members of uniform and
// buffer blocks. Comments and other directives are skipped; struct members and locals are not global.
static std::vector<std::string> global_names_of(const std::string& text)
{
	std::string code;
	code.reserve(text.size());
	for (std::size_t at = 0; at < text.size();) {
		if (text.compare(at, 2, "/*") == 0) {
			const std::size_t end = text.find("*/", at + 2);
			at = end == std::string::npos ? text.size() : end + 2;
			code += ' ';
		} else if (text.compare(at, 2, "//") == 0) {
			at = text.find('\n', at);
			if (at == std::string::npos) at = text.size();
		} else {
			code += text[at++];
		}
	}
	std::vector<std::string> names;
	std::string body;
	std::size_t start = 0;
	while (start <= code.size()) {
		std::size_t end = code.find('\n', start);
		if (end == std::string::npos) end = code.size();
		std::string line = code.substr(start, end - start);
		const std::size_t first = line.find_first_not_of(" \t\r");
		if (first != std::string::npos && line[first] == '#') {
			std::istringstream words(line.substr(first + 1));
			std::string directive, name;
			words >> directive >> name;
			if (directive == "define") names.push_back(name.substr(0, name.find('(')));
		} else {
			body += line;
		}
		body += '\n';
		start = end + 1;
	}
	const auto is_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
	std::vector<std::string> tokens;
	for (std::size_t at = 0; at < body.size();) {
		if (std::isspace(static_cast<unsigned char>(body[at]))) {
			++at;
		} else if (is_word(body[at])) {
			std::size_t end = at;
			while (end < body.size() && is_word(body[end])) ++end;
			tokens.push_back(body.substr(at, end - at));
			at = end;
		} else {
			tokens.push_back(std::string(1, body[at++]));
		}
	}
	std::vector<bool> uniform_blocks;
	std::vector<std::string> statement;
	int parentheses = 0;
	for (std::size_t index = 0; index < tokens.size(); ++index) {
		const std::string& token = tokens[index];
		const std::string next = index + 1 < tokens.size() ? tokens[index + 1] : std::string{};
		const std::size_t depth = uniform_blocks.size();
		if (token == "{") {
			const auto said = [&](std::string_view word) { return std::find(statement.begin(), statement.end(), word) != statement.end(); };
			const bool block = depth == 0 && (said("uniform") || said("buffer"));
			uniform_blocks.push_back(block);
			statement.clear();
			continue;
		}
		if (token == "}") {
			if (!uniform_blocks.empty()) uniform_blocks.pop_back();
			statement.clear();
			continue;
		}
		if (token == ";") {
			statement.clear();
			continue;
		}
		if (token == "(") ++parentheses;
		if (token == ")") --parentheses;
		statement.push_back(token);
		if (!is_word(token.front()) || std::isdigit(static_cast<unsigned char>(token.front())) || parentheses != 0) continue;
		const bool at_file_scope = depth == 0 && (next == "(" || next == ";" || next == "=" || next == "[" || next == "{");
		const bool block_member = depth == 1 && uniform_blocks.front() && (next == ";" || next == "[");
		if (at_file_scope || block_member) names.push_back(token);
	}
	return names;
}

// The engine's list of names a parameter cannot take holds every global name of the programs a material draws with:
// their stages and what they include, read from the files (the phong members aside, which are declared with their type).
BOOST_AUTO_TEST_CASE(EveryGlobalNameOfTheMaterialProgramsIsNoParameterName)
{
	const fs::path dir = fs::path{ SNK_CORE_RES_DIR } / "shaders";
	std::vector<std::string> files{ "scene.vert", "scene.frag", "z_prepass.vert", "z_prepass.frag", "mix_opaque_trans_scene.frag",
		"pbr.frag" };
	std::set<std::string> names;
	for (std::size_t index = 0; index < files.size(); ++index) {
		std::ifstream in(dir / files[index], std::ios::binary);
		BOOST_REQUIRE_MESSAGE(in, files[index]);
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		for (std::size_t at = text.find("#include \""); at != std::string::npos; at = text.find("#include \"", at + 1)) {
			const std::size_t begin = at + 10;
			const std::string included = text.substr(begin, text.find('"', begin) - begin);
			if (included != "snk_material_params.glsl" && std::ranges::find(files, included) == files.end()) files.push_back(included);
		}
		for (const std::string& name : global_names_of(text)) names.insert(name);
	}
	BOOST_REQUIRE(names.contains("cameraPosition"));
	BOOST_REQUIRE(names.contains("fragWeight"));
	BOOST_REQUIRE(names.contains("pbrShade"));
	json::array entries;
	std::vector<std::string> checked;
	for (const std::string& name : names) {
		const bool phong = std::ranges::any_of(rnd::phong_params, [&](const rnd::param_decl& decl) { return decl.name == name; });
		if (phong) continue;
		entries.push_back(json::object{ { "name", name }, { "type", "float" } });
		checked.push_back(name);
	}
	// And the macros the engine and the materials define.
	for (const char* macro : { "OPAQUE", "ALPHA_TEST", "ALPHA_SPLIT", "LIGHTS_ENABLED", "MAX_LIGHT_COUNT", "USE_ANIMATION", "USE_NORMAL_MAP" }) {
		entries.push_back(json::object{ { "name", macro }, { "type", "float" } });
		checked.push_back(macro);
	}
	std::vector<rnd::shader_parameter> parameters;
	BOOST_REQUIRE(rnd::shader_parameters_from_json(parameters, json::value(entries), "/parameters"));
	BOOST_REQUIRE_EQUAL(parameters.size(), checked.size());
	for (std::size_t index = 0; index < checked.size(); ++index) {
		BOOST_TEST_CONTEXT(checked[index]) { BOOST_TEST(!parameters[index].usable); }
	}
}

// The block of the declaration is in the program's key: the same stages with other parameters are another program.
BOOST_AUTO_TEST_CASE(TheDeclaredBlockIsPartOfTheProgram)
{
	rnd::shader_desc plain = program({});
	rnd::shader_desc declared = program({});
	declared.parameters = {
		{ "albedo", rnd::param_type::vec4, true, { 1.0f, 1.0f, 1.0f, 1.0f }, {}, {}, {}, true },
		{ "glow", rnd::param_type::f32, false, { 0.0f }, {}, {}, {}, true },
	};
	const rnd::shader_config::constant_data with = declared.config().cdata;
	BOOST_REQUIRE_EQUAL(with.material.members.size(), 2u);
	BOOST_TEST(with.material.members[1].name == "glow");
	BOOST_TEST(with.material.members[1].offset == 16u);
	BOOST_TEST(with.material.size == 32u);
	BOOST_TEST(plain.config().cdata.material.empty());

	BOOST_TEST(!(with == plain.config().cdata));
	BOOST_TEST(with.variant_hash() != plain.config().cdata.variant_hash());
	rnd::shader_desc renamed = declared;
	renamed.parameters[1].name = "pulse";
	BOOST_TEST(renamed.config().cdata.variant_hash() != with.variant_hash());

	// The desc that declared it names the block's warnings, but is not part of the program.
	rnd::material_block elsewhere = with.material;
	elsewhere.declared_in = res::tag::make("shaders/other.shader.desc");
	BOOST_TEST((elsewhere == with.material));
}

// #1620: named pass modes ("passes": { "depth_only": { "defines": [...] }, "shadow": { "defines": [...] } }).
BOOST_AUTO_TEST_CASE(PassesAreOmittedWhenEmpty_AndRoundTripInDeterministicOrder)
{
	rnd::shader_desc empty = program({});
	BOOST_TEST(!ser(empty).contains("passes"));
	BOOST_TEST(empty.pass("depth_only") == nullptr);

	rnd::shader_desc with_passes = program({ "ALPHA_SPLIT" });
	with_passes.passes.emplace("shadow", rnd::shader_pass_entry{ { "SHADOW_PASS", "ALPHA_TEST" } });
	with_passes.passes.emplace("depth_only", rnd::shader_pass_entry{ { "DEPTH_ONLY" } });

	const json::object written = ser(with_passes);
	BOOST_REQUIRE(written.contains("passes"));
	const json::object& passes_obj = written.at("passes").as_object();
	BOOST_REQUIRE_EQUAL(passes_obj.size(), 2u);
	// Sorted by mode name: depth_only first, shadow second.
	auto it = passes_obj.begin();
	BOOST_TEST(std::string_view{ it->key() } == "depth_only");
	++it;
	BOOST_TEST(std::string_view{ it->key() } == "shadow");

	rnd::shader_desc back;
	back.deserialize(*descs, written);
	BOOST_TEST((back.passes == with_passes.passes));
	BOOST_REQUIRE(back.pass("depth_only") != nullptr);
	BOOST_TEST((back.pass("depth_only")->defines == std::vector<std::string>{ "DEPTH_ONLY" }));
	BOOST_REQUIRE(back.pass("shadow") != nullptr);
	BOOST_TEST((back.pass("shadow")->defines == (std::vector<std::string>{ "SHADOW_PASS", "ALPHA_TEST" })));
	BOOST_TEST(back.pass("outline") == nullptr);
	BOOST_TEST(json::value(ser(back)) == json::value(written));

	rnd::shader_pass_entry a{ { "DEPTH_ONLY" } };
	rnd::shader_pass_entry b{ { "DEPTH_ONLY" } };
	rnd::shader_pass_entry c{ { "SHADOW_PASS" } };
	BOOST_TEST((a == b));
	BOOST_TEST(!(a == c));
}

BOOST_AUTO_TEST_CASE(PassesSchemaIsRegistered_AndSupportsParentMergeAndWarnings)
{
	const desc::type_schema* entry_schema = descs->find_schema("shader_pass_entry");
	BOOST_REQUIRE(entry_schema != nullptr);
	BOOST_TEST((entry_schema->kind == desc::schema_kind::structure));
	BOOST_TEST(entry_schema->find_field("/defines") != nullptr);

	const desc::type_schema* shader_schema = descs->find_schema("shader_desc");
	BOOST_REQUIRE(shader_schema != nullptr);
	BOOST_TEST(shader_schema->is_document);
	const desc::field_schema* passes_field = shader_schema->find_field("/passes");
	BOOST_REQUIRE(passes_field != nullptr);
	BOOST_TEST((passes_field->kind == desc::field_kind::map));
	BOOST_TEST((passes_field->element == desc::field_kind::structure));
	BOOST_TEST(passes_field->ref_type == "shader_pass_entry");

	put("base_passes.shader.desc", R"({"__type":"shader_desc","__version":1,
		"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag","defines":[],
		"passes":{"depth_only":{"defines":["DEPTH_ONLY"]},"shadow":{"defines":["SHADOW_BASE"]}}})");
	const res::tag child_tag = put("child_passes.shader.desc", R"({"__type":"shader_desc","__version":1,
		"__parent":"memory://t/base_passes.shader.desc",
		"passes":{"depth_only":null,"shadow":{"defines":["SHADOW_CHILD"]},"custom":{"defines":["CUSTOM"],"typo":1}}})");

	const auto child = load<rnd::shader_desc>(child_tag);
	BOOST_REQUIRE(child);
	BOOST_TEST(child->pass("depth_only") == nullptr);
	BOOST_REQUIRE(child->pass("shadow") != nullptr);
	BOOST_TEST((child->pass("shadow")->defines == std::vector<std::string>{ "SHADOW_CHILD" }));
	BOOST_REQUIRE(child->pass("custom") != nullptr);
	BOOST_TEST((child->pass("custom")->defines == std::vector<std::string>{ "CUSTOM" }));

	const auto items = diagnostics_of(child_tag);
	const res::diagnostic* warning = at(items, "/passes/custom/typo");
	BOOST_REQUIRE(warning != nullptr);
	BOOST_TEST((warning->severity == res::diagnostic_severity::warning));
}

BOOST_AUTO_TEST_SUITE_END()
