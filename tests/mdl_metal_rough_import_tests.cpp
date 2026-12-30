#include <boost/test/unit_test.hpp>
#if SNK_HAS_ASSIMP
#include <snk/model_import/mdl_import.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The materials of a glTF file in the metal/rough shader (#2044): every map in its slot, the factors as the parameters
// read them, and phong for what has no metal and roughness or was not asked for.

namespace {

namespace json = boost::json;
namespace tt = boost::test_tools;

class memory_files final : public mdl::file_source
{
public:
	memory_files(std::string name, std::string_view text) : m_name(std::move(name)), m_bytes(text.size())
	{
		std::memcpy(m_bytes.data(), text.data(), text.size());
	}

	mdl::opened_file open(std::string_view name) override
	{
		if (name != m_name) return {};
		return { &m_bytes, {} };
	}

	bool exists(std::string_view name) override { return name == m_name; }

private:
	std::string m_name;
	std::vector<std::byte> m_bytes;
};

struct memory_sink final : mdl::import_sink
{
	bool exists(const res::tag& tag) override { return stored.contains(std::string(tag.view())); }
	void store(const res::tag& tag, const std::vector<std::byte>& bytes) override { stored[std::string(tag.view())] = bytes; }

	std::map<std::string, std::vector<std::byte>> stored;
};

// A triangle for each material, the last of which has no name, and one without a material;
// the points of the first material are dropped by the import.
constexpr std::string_view k_model = R"GLTF({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Root","mesh":0}],
"extensionsUsed":["KHR_texture_transform","KHR_materials_unlit","KHR_materials_pbrSpecularGlossiness","KHR_materials_emissive_strength"],
"buffers":[{"byteLength":60,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/"}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}],
"images":[{"uri":"base.png"},{"uri":"metal.png"},{"uri":"normal.png"},{"uri":"glow.png"},{"uri":"shade.png"}],
"textures":[{"source":0},{"source":1},{"source":2},{"source":3},{"source":4}],
"materials":[
{"name":"Full","pbrMetallicRoughness":{"baseColorFactor":[0.5,1,0,0.25],"metallicFactor":0.75,"roughnessFactor":0.25,"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1}},"normalTexture":{"index":2,"scale":0.5},"occlusionTexture":{"index":4,"strength":0.25},"emissiveTexture":{"index":3},"emissiveFactor":[1,0.5,0],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}}},
{"name":"Bare"},
{"name":"Cutout","alphaMode":"MASK","alphaCutoff":0.25},
{"name":"Glass","alphaMode":"BLEND","pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.5]}},
{"name":"Lightmapped","occlusionTexture":{"index":4,"texCoord":1}},
{"name":"Unlit","extensions":{"KHR_materials_unlit":{}}},
{"name":"Gloss","extensions":{"KHR_materials_pbrSpecularGlossiness":{"diffuseFactor":[1,0,0,1],"glossinessFactor":0.5}}},
{"pbrMetallicRoughness":{"roughnessFactor":0.5}}],
"meshes":[{"name":"Mesh","primitives":[
{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":0},{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":1},
{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":2},{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":3},
{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":4},{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":5},
{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":6},{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":7},
{"attributes":{"POSITION":0,"TEXCOORD_0":1}},{"attributes":{"POSITION":0},"mode":0,"material":0}]}]})GLTF";

constexpr std::string_view k_phong_shader = "res://shaders/mix_opaque_trans_scene.shader.desc";
constexpr std::string_view k_metal_rough_shader = "res://shaders/pbr.shader.desc";

// k_model with other materials, of which it needs eight.
std::string with_materials(std::string_view materials)
{
	std::string model{ k_model };
	const std::size_t from = model.find(R"("materials":[)");
	const std::size_t to = model.find(R"("meshes":[)");
	return model.replace(from, to - from, std::format(R"("materials":[{}],)", materials));
}

struct import_fixture
{
	import_fixture()
	{
		options.display_name = "m.gltf";
		options.geometry_tag = res::tag{ "memory://m/m.geom.desc" };
		options.prefab_tag = res::tag{ "memory://m/m.prefab.desc" };
		options.model_tag = res::tag{ "res://models/m.gltf" };
		options.texture_folder = "m/textures/";
		options.material_folder = "m/materials/";
		options.materials = mdl::material_mode::separate_files;
		wanted.materials = mdl::material_model::metal_rough;
	}

	void run()
	{
		result = mdl::import_model("m.gltf", files, sink, options, wanted);
		BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);
	}

	json::object material(std::string_view name) const
	{
		const auto found = sink.stored.find("memory://m/materials/" + std::string(name) + ".mat.desc");
		BOOST_REQUIRE_MESSAGE(found != sink.stored.end(), name);
		return json::parse(std::string_view(reinterpret_cast<const char*>(found->second.data()), found->second.size())).as_object();
	}

	static std::string text_of(const json::object& material, std::string_view key)
	{
		return std::string(material.at(key).as_string());
	}

	static double number(const json::object& material, std::string_view name)
	{
		return material.at("uniforms").as_object().at(name).to_number<double>();
	}

	static void check_color(const json::object& material, std::string_view name, const std::vector<double>& expected)
	{
		const json::array& found = material.at("uniforms").as_object().at(name).as_array();
		BOOST_REQUIRE_EQUAL(found.size(), expected.size());
		for (std::size_t i = 0; i < expected.size(); ++i) {
			BOOST_TEST(found[i].to_number<double>() == expected[i], tt::tolerance(1e-5));
		}
	}

	memory_files files{ "m.gltf", k_model };
	memory_sink sink;
	mdl::import_options options;
	mdl::import_settings wanted;
	mdl::import_result result;
};

}

BOOST_FIXTURE_TEST_SUITE(MdlMetalRoughImport, import_fixture)

BOOST_AUTO_TEST_CASE(EveryMap_LiesInItsSlot_WithItsDefine)
{
	run();
	const json::object full = material("Full");
	BOOST_TEST(text_of(full, "shader") == k_metal_rough_shader);
	BOOST_TEST(text_of(full, "queue") == "opaque");
	const auto texture = [](std::string_view file) { return json::value("memory://m/textures/" + std::string(file) + ".txm.desc"); };
	const json::array samplers{ texture("base.png"), nullptr, texture("normal.png"), texture("metal.png"), texture("glow.png"), texture("shade.png") };
	BOOST_TEST(json::serialize(full.at("samplers")) == json::serialize(samplers));
	const json::array defines{ "USE_BASE_COLOR_MAP", "USE_NORMAL_MAP", "USE_METALLIC_ROUGHNESS_MAP", "USE_EMISSIVE_MAP", "USE_OCCLUSION_MAP" };
	BOOST_TEST(json::serialize(full.at("defines")) == json::serialize(defines));
}

// A linear 0.5 is 188 of 255 on the screen.
BOOST_AUTO_TEST_CASE(TheFactors_AreParameters_AndLinearColoursAreMadeDisplayed)
{
	run();
	const json::object full = material("Full");
	check_color(full, "albedo", { 0.7353569, 1.0, 0.0, 0.25 });
	check_color(full, "emissive", { 1.0, 0.7353569, 0.0, 0.0 });
	BOOST_TEST(number(full, "metallic") == 0.75, tt::tolerance(1e-5));
	BOOST_TEST(number(full, "roughness") == 0.25, tt::tolerance(1e-5));
	BOOST_TEST(number(full, "emissive_strength") == 4.0, tt::tolerance(1e-5));
	BOOST_TEST(number(full, "normal_scale") == 0.5, tt::tolerance(1e-5));
	BOOST_TEST(number(full, "occlusion_strength") == 0.25, tt::tolerance(1e-5));
	BOOST_TEST(!full.at("uniforms").as_object().contains("alpha_cutoff"));
}

BOOST_AUTO_TEST_CASE(AMaterialThatSaysNothing_IsWhiteRoughAndNoMetal)
{
	run();
	const json::object bare = material("Bare");
	check_color(bare, "albedo", { 1.0, 1.0, 1.0, 1.0 });
	BOOST_TEST(number(bare, "metallic") == 0.0);
	BOOST_TEST(number(bare, "roughness") == 1.0);
	BOOST_TEST(!bare.contains("samplers"));
	BOOST_TEST(bare.at("defines").as_array().empty());
}

// #2182: neither is applied or repaired, both are said.
BOOST_AUTO_TEST_CASE(AMovedMap_AndAGlowOfNoStrength_AreWarnedOf)
{
	files = memory_files{ "m.gltf", with_materials(R"({"name":"Atlas","pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"offset":[0.5,0],"scale":[0.5,0.5]}}}}},
{"name":"InPlace","pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"offset":[0,0],"scale":[1,1]}}}}},
{"name":"EmptyStrength","emissiveFactor":[1,1,1],"extensions":{"KHR_materials_emissive_strength":{}}},
{"name":"NoColour","extensions":{"KHR_materials_emissive_strength":{}}},
{"name":"A"},{"name":"B"},{"name":"C"},{"name":"D"})") };
	run();
	std::map<std::string, mdl::map_fault> warned;
	for (const mdl::map_warning& warning : result.map_warnings) warned.emplace(warning.material, warning.fault);
	BOOST_REQUIRE_EQUAL(warned.size(), 2u);
	BOOST_CHECK(warned.at("Atlas") == mdl::map_fault::transformed);
	BOOST_CHECK(warned.at("EmptyStrength") == mdl::map_fault::no_glow);
	BOOST_TEST(material("Atlas").at("samplers").as_array().at(0).is_string());
}

// #2209
BOOST_AUTO_TEST_CASE(OnlyAMaterialWithGltfsDefaultsOfMetal_IsTakenForNoMetal_AndNamed)
{
	files = memory_files{ "m.gltf", with_materials(R"({"name":"Painted","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},
{"name":"Polished","pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.3}},
{"name":"Mapped","pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":1}}},
{"name":"Plastic","pbrMetallicRoughness":{"metallicFactor":0}},
{"name":"Written","pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":1}},
{"name":"Worn","pbrMetallicRoughness":{"metallicFactor":0.5}},
{"name":"SecondUv","pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":1,"texCoord":1}}},
{"name":"Satin","pbrMetallicRoughness":{"roughnessFactor":0.5}})") };
	run();
	const std::map<std::string, double> expected{ { "Painted", 0.0 }, { "Polished", 1.0 }, { "Mapped", 1.0 }, { "Plastic", 0.0 },
		{ "Written", 0.0 }, { "Worn", 0.5 }, { "SecondUv", 1.0 }, { "Satin", 1.0 } };
	for (const auto& [name, metallic] : expected) {
		BOOST_TEST(number(material(name), "metallic") == metallic, name);
	}
	// The mesh without a material is no metal too, and nobody has to hear of it.
	const std::vector<std::string> named{ "Painted", "Written" };
	BOOST_TEST(result.unstated_metals == named, tt::per_element());
	BOOST_TEST(result.unstated_metals_not_listed == 0u);
}

BOOST_AUTO_TEST_CASE(ManyMaterialsWithDefaultMetal_AreNamedUpToALimit_AndPhongOnesAreNot)
{
	const std::string model = with_materials(R"({"name":"A"},{"name":"B"},{"name":"C"},{"name":"D"},{"name":"E"},{"name":"F"},{"name":"G"},{"name":"H"})");
	files = memory_files{ "m.gltf", model };
	run();
	const std::vector<std::string> named{ "A", "B", "C" };
	BOOST_TEST(result.unstated_metals == named, tt::per_element());
	BOOST_TEST(result.unstated_metals_not_listed == 5u);

	wanted.materials = mdl::material_model::phong;
	run();
	BOOST_TEST(result.unstated_metals.empty());
	BOOST_TEST(result.unstated_metals_not_listed == 0u);
}

BOOST_AUTO_TEST_CASE(TheAlphaMode_PicksTheShader_AndTheCutoff)
{
	run();
	const json::object cutout = material("Cutout");
	BOOST_TEST(text_of(cutout, "shader") == k_metal_rough_shader);
	BOOST_TEST(number(cutout, "alpha_cutoff") == 0.25, tt::tolerance(1e-5));
	const json::object glass = material("Glass");
	BOOST_TEST(text_of(glass, "shader") == "res://shaders/pbr_mix.shader.desc");
	BOOST_TEST(text_of(glass, "queue") == "mix");
}

BOOST_AUTO_TEST_CASE(AMapByTheSecondUvSet_IsLeftOut)
{
	run();
	const json::object lightmapped = material("Lightmapped");
	BOOST_TEST(!lightmapped.contains("samplers"));
	BOOST_TEST(lightmapped.at("defines").as_array().empty());
	BOOST_REQUIRE_EQUAL(result.map_warnings.size(), 1u);
	BOOST_TEST(result.map_warnings[0].material == "Lightmapped");
	BOOST_TEST(result.map_warnings[0].map == "occlusion");
	BOOST_CHECK(result.map_warnings[0].fault == mdl::map_fault::other_uv_set);
}

BOOST_AUTO_TEST_CASE(AMeshWithoutAMaterial_IsWhiteAndNoMetal_AndNoNamelessMaterialTakesItsFile)
{
	run();
	const json::object none = material("no_material");
	check_color(none, "albedo", { 1.0, 1.0, 1.0, 1.0 });
	BOOST_TEST(number(none, "metallic") == 0.0);
	BOOST_TEST(number(none, "roughness") == 1.0);
	const json::object nameless = material("material_7");
	BOOST_TEST(number(nameless, "metallic") == 1.0);
	BOOST_TEST(number(nameless, "roughness") == 0.5, tt::tolerance(1e-5));
}

BOOST_AUTO_TEST_CASE(ANormalMapWithoutTangents_KeepsItsSlot_AndIsOff)
{
	wanted.meshes.tangents = false;
	run();
	const json::object full = material("Full");
	BOOST_TEST(full.at("samplers").as_array().at(2).is_string());
	const json::array defines{ "USE_BASE_COLOR_MAP", "USE_METALLIC_ROUGHNESS_MAP", "USE_EMISSIVE_MAP", "USE_OCCLUSION_MAP" };
	BOOST_TEST(json::serialize(full.at("defines")) == json::serialize(defines));
	const auto warned = std::ranges::find(result.map_warnings, "Full", &mdl::map_warning::material);
	BOOST_REQUIRE(warned != result.map_warnings.end());
	BOOST_CHECK(warned->fault == mdl::map_fault::no_tangents);
}

BOOST_AUTO_TEST_CASE(AMaterialWithoutMetalAndRoughness_StaysPhong)
{
	run();
	for (const char* name : { "Unlit", "Gloss" }) {
		BOOST_TEST(text_of(material(name), "shader") == k_phong_shader, name);
	}
}

BOOST_AUTO_TEST_CASE(WithoutTheSetting_EveryMaterialIsPhong_WithTheNumbersOfTheFile)
{
	result = mdl::import_model("m.gltf", files, sink, options);
	BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);
	const json::object full = material("Full");
	BOOST_TEST(text_of(full, "shader") == k_phong_shader);
	check_color(full, "albedo", { 0.5, 1.0, 0.0, 0.25 });
	BOOST_TEST(full.at("samplers").as_array().size() == 3u);
}

// What the editor shows a person before it reads the files.
BOOST_AUTO_TEST_CASE(TheListOfFiles_HoldsTheMapsTheSettingReads)
{
	const auto listed = [&](const mdl::import_settings& settings) {
		std::vector<std::string> names = mdl::list_referenced_files("m.gltf", files, options, settings).textures;
		std::ranges::sort(names);
		const auto repeated = std::ranges::unique(names);
		names.erase(repeated.begin(), repeated.end());
		return names;
	};
	BOOST_TEST(listed(wanted) == (std::vector<std::string>{ "base.png", "glow.png", "metal.png", "normal.png", "shade.png" }), tt::per_element());
	BOOST_TEST(listed({}) == (std::vector<std::string>{ "base.png", "normal.png" }), tt::per_element());
}

// #2148: materials without a name, or with one name, are not all the first one's file.
BOOST_AUTO_TEST_CASE(MaterialsOfOneNameThatDiffer_GetAFileEach_AndEqualOnesShareOne)
{
	memory_files named{ "m.gltf", with_materials(R"(
{"pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}},{"pbrMetallicRoughness":{"baseColorFactor":[0,1,0,1]}},
{"name":"Red","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}},{"name":"Red","pbrMetallicRoughness":{"baseColorFactor":[0.5,0,0,1]}},
{"name":"Red","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}},{"name":"Red_2"},
{"name":"red","pbrMetallicRoughness":{"baseColorFactor":[0,0,1,1]}},{"name":"Other"})") };
	wanted.materials = mdl::material_model::phong;
	result = mdl::import_model("m.gltf", named, sink, options, wanted);
	BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);

	const auto diffuse = [this](std::string_view name) { return json::serialize(material(name).at("uniforms")); };
	BOOST_TEST(diffuse("unnamed") != diffuse("unnamed_2"));
	BOOST_TEST(diffuse("Red") != diffuse("Red_3"));
	// "Red_2" is the model's own, and the second material equal to "Red" has no file of its own.
	BOOST_TEST(text_of(material("Red_2"), "name") == "Red_2");
	// "red" would be the file of "Red" on Windows.
	BOOST_TEST(text_of(material("red_4"), "name") == "red");
	BOOST_TEST(!sink.stored.contains("memory://m/materials/red.mat.desc"));
}

// The second "material" would be material_2, the file of the nameless one after it.
BOOST_AUTO_TEST_CASE(AMaterialWithoutAName_SharesNoFileWithASecondOfOneName)
{
	const std::string model = with_materials(R"(
{"name":"material","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}},{"name":"material","pbrMetallicRoughness":{"baseColorFactor":[0,1,0,1]}},
{"pbrMetallicRoughness":{"baseColorFactor":[0,0,1,1]}},{"name":"A"},{"name":"B"},{"name":"C"},{"name":"D"},{"name":"E"})");
	std::string nameless_first = model;
	// assimp numbers the materials as the meshes name them first: "A" goes before the nameless one, which stays the third.
	const std::size_t second = nameless_first.find(R"("material":1})");
	const std::size_t other = nameless_first.find(R"("material":3})");
	BOOST_REQUIRE(second != std::string::npos);
	BOOST_REQUIRE(other != std::string::npos);
	std::swap(nameless_first[second + 11], nameless_first[other + 11]);

	for (const std::string& text : { model, nameless_first }) {
		sink.stored.clear();
		memory_files named{ "m.gltf", text };
		result = mdl::import_model("m.gltf", named, sink, options, wanted);
		BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);
		check_color(material("material"), "albedo", { 1.0, 0.0, 0.0, 1.0 });
		check_color(material("material_2"), "albedo", { 0.0, 0.0, 1.0, 1.0 });
		check_color(material("material_3"), "albedo", { 0.0, 1.0, 0.0, 1.0 });
	}
}

BOOST_AUTO_TEST_SUITE_END()
#endif
