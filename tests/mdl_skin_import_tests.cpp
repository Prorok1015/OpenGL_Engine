#include <boost/test/unit_test.hpp>
#if SNK_HAS_ASSIMP
#include <snk/model_import/mdl_import.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/render/geom/rnd_geometry_files.h>
#include <snk/model_codec/scn_glm_json_convert.h>
#include <glm/gtc/matrix_transform.hpp>
#include <boost/json.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// #2237: two skinned meshes on different bones. The weights number the bones of the whole file, so every skin of the
// prefab has to name that many.

namespace {

namespace json = boost::json;

class memory_model final : public mdl::file_source
{
public:
	memory_model(std::string name, std::string_view text) : m_name(std::move(name)), m_bytes(text.size())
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

struct memory_store final : mdl::import_sink
{
	bool exists(const res::tag& tag) override { return stored.contains(std::string(tag.view())); }
	void store(const res::tag& tag, const std::vector<std::byte>& bytes) override { stored[std::string(tag.view())] = bytes; }

	std::map<std::string, std::vector<std::byte>> stored;
};

// The skins carry inverse bind matrices although glTF does not ask for them: assimp reads them unchecked (#2253).
constexpr std::string_view k_two_skins_gltf = R"GLTF({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
"nodes":[{"name":"Root","children":[1,2,3,4]},{"name":"Body","mesh":0,"skin":0},{"name":"Hair","mesh":1,"skin":1},{"name":"BoneA"},{"name":"BoneB"}],
"skins":[{"joints":[3],"inverseBindMatrices":3},{"joints":[4],"inverseBindMatrices":3}],
"buffers":[{"byteLength":160,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAACAPw=="}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12},{"buffer":0,"byteOffset":48,"byteLength":48},{"buffer":0,"byteOffset":96,"byteLength":64}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"},{"bufferView":3,"componentType":5126,"count":1,"type":"MAT4"}],
"meshes":[{"name":"BodyMesh","primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2}}]},
{"name":"HairMesh","primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2}}]}]})GLTF";

// An FBX mesh lists only the bones its own clusters move, so one skeleton is enough to differ.
constexpr std::string_view k_two_skins_fbx = R"FBX(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
}
Objects:  {
	Geometry: 100, "Geometry::BodyMesh", "Mesh" {
		Vertices: *9 {
			a: 0,0,0,1,0,0,0,1,0
		}
		PolygonVertexIndex: *3 {
			a: 0,1,-3
		}
	}
	Geometry: 101, "Geometry::HairMesh", "Mesh" {
		Vertices: *9 {
			a: 0,0,1,1,0,1,0,1,1
		}
		PolygonVertexIndex: *3 {
			a: 0,1,-3
		}
	}
	Model: 200, "Model::Body", "Mesh" {
		Version: 232
	}
	Model: 201, "Model::Hair", "Mesh" {
		Version: 232
	}
	Model: 300, "Model::BoneA", "LimbNode" {
		Version: 232
	}
	Model: 301, "Model::BoneB", "LimbNode" {
		Version: 232
	}
	Deformer: 400, "Deformer::", "Skin" {
		Version: 101
	}
	Deformer: 401, "Deformer::", "Skin" {
		Version: 101
	}
	Deformer: 500, "SubDeformer::", "Cluster" {
		Version: 100
		Indexes: *3 {
			a: 0,1,2
		}
		Weights: *3 {
			a: 1,1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
	Deformer: 501, "SubDeformer::", "Cluster" {
		Version: 100
		Indexes: *3 {
			a: 0,1,2
		}
		Weights: *3 {
			a: 1,1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
}
Connections:  {
	C: "OO",200,0
	C: "OO",201,0
	C: "OO",300,0
	C: "OO",301,0
	C: "OO",100,200
	C: "OO",101,201
	C: "OO",400,100
	C: "OO",401,101
	C: "OO",500,400
	C: "OO",501,401
	C: "OO",300,500
	C: "OO",301,501
}
)FBX";

std::string base64(const std::vector<std::byte>& bytes)
{
	constexpr std::string_view digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	for (std::size_t i = 0; i < bytes.size(); i += 3) {
		std::uint32_t three = 0;
		for (std::size_t k = 0; k < 3; ++k) three = (three << 8) | (i + k < bytes.size() ? std::to_integer<std::uint32_t>(bytes[i + k]) : 0u);
		for (std::size_t k = 0; k < 4; ++k) out += i + k <= bytes.size() ? digits[(three >> (18 - 6 * k)) & 63u] : '=';
	}
	return out;
}

// One triangle twice, "Body" and "Hair", both skinned to the bones A and B with half a weight each; Hair's skin has inverse
// bind matrices of its own.
std::string two_binds_gltf(const std::array<glm::mat4, 2>& hair)
{
	std::vector<std::byte> bytes;
	const auto add = [&bytes](const auto& value) {
		const auto* at = reinterpret_cast<const std::byte*>(&value);
		bytes.insert(bytes.end(), at, at + sizeof(value));
	};
	for (const glm::vec3& position : { glm::vec3{ 0, 0, 0 }, glm::vec3{ 1, 0, 0 }, glm::vec3{ 0, 1, 0 } }) add(position);
	for (int i = 0; i < 3; ++i) add(std::array<std::uint8_t, 4>{ 0, 1, 0, 0 });
	for (int i = 0; i < 3; ++i) add(glm::vec4{ 0.5f, 0.5f, 0.f, 0.f });
	add(glm::mat4{ 1.f });
	add(glm::mat4{ 1.f });
	add(hair[0]);
	add(hair[1]);
	return std::format(R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],)"
		R"("nodes":[{{"name":"Root","children":[1,2,3,4]}},{{"name":"Body","mesh":0,"skin":0}},{{"name":"Hair","mesh":1,"skin":1}},)"
		R"({{"name":"BoneA"}},{{"name":"BoneB"}}],)"
		R"("skins":[{{"joints":[3,4],"inverseBindMatrices":3}},{{"joints":[3,4],"inverseBindMatrices":4}}],)"
		R"("buffers":[{{"byteLength":{},"uri":"data:application/octet-stream;base64,{}"}}],)"
		R"("bufferViews":[{{"buffer":0,"byteOffset":0,"byteLength":36}},{{"buffer":0,"byteOffset":36,"byteLength":12}},)"
		R"({{"buffer":0,"byteOffset":48,"byteLength":48}},{{"buffer":0,"byteOffset":96,"byteLength":128}},{{"buffer":0,"byteOffset":224,"byteLength":128}}],)"
		R"("accessors":[{{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}},)"
		R"({{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"}},{{"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"}},)"
		R"({{"bufferView":3,"componentType":5126,"count":2,"type":"MAT4"}},{{"bufferView":4,"componentType":5126,"count":2,"type":"MAT4"}}],)"
		R"("meshes":[{{"name":"BodyMesh","primitives":[{{"attributes":{{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2}}}}]}},)"
		R"({{"name":"HairMesh","primitives":[{{"attributes":{{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2}}}}]}}]}})", bytes.size(), base64(bytes));
}

struct imported_bones
{
	// name -> {palette slot, x of the bind matrix's translation}
	std::map<std::string, std::pair<int, double>> nodes;
	// The x of every vertex, Body's three and then Hair's.
	std::vector<float> xs;
	mdl::import_result result;
};

void collect_bones(const json::value& value, imported_bones& out)
{
	if (const json::array* array = value.if_array()) {
		for (const json::value& each : *array) collect_bones(each, out);
	}
	const json::object* object = value.if_object();
	if (!object) return;
	const auto* name = object->if_contains("name");
	const auto* components = object->if_contains("components");
	if (name && name->is_string() && components) {
		if (const auto* bone = components->as_object().if_contains("bone_desc")) {
			const auto& matrix = bone->as_object().at("offset_matrix");
			out.nodes[std::string(name->as_string())] = { bone->as_object().at("index").to_number<int>(),
				json::value_to<glm::mat4>(matrix)[3].x };
		}
	}
	for (const auto& [key, each] : *object) collect_bones(each, out);
}

imported_bones import_bones(const std::array<glm::mat4, 2>& hair)
{
	const std::string text = two_binds_gltf(hair);
	memory_model files{ "bind.gltf", text };
	memory_store sink;
	mdl::import_options options;
	options.display_name = "bind.gltf";
	options.geometry_tag = res::tag{ "memory://m/m.geom.desc" };
	options.prefab_tag = res::tag{ "memory://m/m.prefab.desc" };
	options.model_tag = res::tag{ "res://models/bind.gltf" };
	options.texture_folder = "m/textures/";
	options.material_folder = "m/materials/";

	imported_bones out;
	out.result = mdl::import_model("bind.gltf", files, sink, options, mdl::import_settings{});
	BOOST_REQUIRE_MESSAGE(out.result.error.empty(), out.result.error);
	collect_bones(out.result.prefab, out);

	const std::vector<std::byte>& desc = sink.stored.at("memory://m/m.geom.desc");
	rnd::geometry_desc geometry;
	const std::string refused = rnd::decode_geometry_files(options.geometry_tag,
		json::parse(std::string_view{ reinterpret_cast<const char*>(desc.data()), desc.size() }).as_object(),
		sink.stored.at("memory://m/m.geom.bin"), geometry);
	BOOST_REQUIRE_MESSAGE(refused.empty(), refused);
	const std::size_t stride = geometry.layout.get_stride();
	for (std::size_t at = 0; at + stride <= geometry.vertices.size(); at += stride) {
		float x = 0.f;
		std::memcpy(&x, geometry.vertices.data() + at, sizeof(x));
		out.xs.push_back(x);
	}
	return out;
}

void collect_bone_counts(const json::value& value, std::vector<int>& out)
{
	if (const json::array* array = value.if_array()) {
		for (const json::value& each : *array) collect_bone_counts(each, out);
	}
	const json::object* object = value.if_object();
	if (!object) return;
	for (const auto& [key, each] : *object) {
		if (key == "bone_count") out.push_back(each.to_number<int>());
		else collect_bone_counts(each, out);
	}
}

void check_two_skins(const std::string& name, std::string_view text)
{
	memory_model files{ name, text };
	memory_store sink;
	mdl::import_options options;
	options.display_name = name;
	options.geometry_tag = res::tag{ "memory://m/m.geom.desc" };
	options.prefab_tag = res::tag{ "memory://m/m.prefab.desc" };
	options.model_tag = res::tag{ "res://models/" + name };
	options.texture_folder = "m/textures/";
	options.material_folder = "m/materials/";

	const mdl::import_result result = mdl::import_model(name, files, sink, options, mdl::import_settings{});
	BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);

	std::vector<int> counts;
	collect_bone_counts(result.prefab, counts);
	BOOST_TEST(counts == (std::vector<int>{ 2, 2 }), boost::test_tools::per_element());
	BOOST_REQUIRE_EQUAL(result.skin_weights.size(), 6u);
	for (std::size_t vertex = 0; vertex < result.skin_weights.size(); ++vertex) {
		BOOST_REQUIRE_EQUAL(result.skin_weights[vertex].size(), 2u);
		BOOST_TEST(result.skin_weights[vertex][0] == (vertex < 3 ? 0u : 1u), "vertex " << vertex);
	}
}

}

BOOST_AUTO_TEST_SUITE(MdlSkinImport)

BOOST_AUTO_TEST_CASE(EverySkinOfAGltfWithTwoSkins_NamesEveryBoneOfTheFile)
{
	check_two_skins("two.gltf", k_two_skins_gltf);
}

BOOST_AUTO_TEST_CASE(EveryMeshOfAnFbxWithItsOwnBones_NamesEveryBoneOfTheFile)
{
	check_two_skins("two.fbx", k_two_skins_fbx);
}

// #2242: a bind matrix is the pair's of mesh and bone.
BOOST_AUTO_TEST_CASE(AMeshBoundFromAnotherPlace_HasItsVerticesMovedThere_AndNoNodeMore)
{
	const glm::mat4 moved = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 2.f, 0.f, 0.f });
	const imported_bones out = import_bones({ moved, moved });

	BOOST_TEST(out.nodes.size() == 2u);
	BOOST_TEST((out.xs == std::vector<float>{ 0.f, 1.f, 0.f, 2.f, 3.f, 2.f }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AMeshWhoseBonesDisagree_GetsANodeUnderTheBoneForItsMatrix)
{
	const glm::mat4 moved = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 2.f, 0.f, 0.f });
	const imported_bones out = import_bones({ glm::mat4{ 1.f }, moved });

	BOOST_REQUIRE_EQUAL(out.nodes.size(), 3u);
	BOOST_TEST(out.nodes.at("BoneB~bind").first == 2);
	BOOST_TEST(out.nodes.at("BoneB~bind").second == 2.0);
	BOOST_TEST(out.nodes.at("BoneB").second == 0.0);
	BOOST_TEST((out.xs == std::vector<float>{ 0.f, 1.f, 0.f, 0.f, 1.f, 0.f }), boost::test_tools::per_element());
	// Hair's second bone is the new slot.
	BOOST_REQUIRE_EQUAL(out.result.skin_weights.size(), 6u);
	BOOST_TEST(out.result.skin_weights[0][1] == 1u);
	BOOST_TEST(out.result.skin_weights[3][1] == 2u);
}

BOOST_AUTO_TEST_SUITE_END()
#endif
