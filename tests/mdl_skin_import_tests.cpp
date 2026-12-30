#include <boost/test/unit_test.hpp>
#if SNK_HAS_ASSIMP
#include <snk/model_import/mdl_import.h>
#include <boost/json.hpp>
#include <cstddef>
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

// The matrices of both skins are identity, what a skin without them means.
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

std::string check_two_skins(const std::string& name, std::string_view text)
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
	return json::serialize(result.prefab);
}

}

BOOST_AUTO_TEST_SUITE(MdlSkinImport)

BOOST_AUTO_TEST_CASE(EverySkinOfAGltfWithTwoSkins_NamesEveryBoneOfTheFile)
{
	check_two_skins("two.gltf", k_two_skins_gltf);
}

// #2253: assimp read the matrices of a skin that has none.
BOOST_AUTO_TEST_CASE(AGltfSkinWithoutInverseBindMatrices_IsImportedWithIdentityOnes)
{
	std::string without{ k_two_skins_gltf };
	constexpr std::string_view matrices = R"(,"inverseBindMatrices":3)";
	for (std::size_t at = without.find(matrices); at != std::string::npos; at = without.find(matrices)) {
		without.erase(at, matrices.size());
	}
	BOOST_REQUIRE(without.size() < k_two_skins_gltf.size());

	BOOST_TEST(check_two_skins("two.gltf", without) == check_two_skins("two.gltf", k_two_skins_gltf));
}

BOOST_AUTO_TEST_CASE(EveryMeshOfAnFbxWithItsOwnBones_NamesEveryBoneOfTheFile)
{
	check_two_skins("two.fbx", k_two_skins_fbx);
}

BOOST_AUTO_TEST_SUITE_END()
#endif
