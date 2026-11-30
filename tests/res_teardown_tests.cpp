// #1559: a folder under ./res removed while the scene still reads a material from it, from a fixture's destructor.
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <filesystem>
#include <fstream>

namespace {

constexpr const char* MATERIAL = "res://res_teardown_tests/a.mat.desc";

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [ { "__id": "00000000000000c2", "name": "Box" } ]
})";

constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://res_teardown_tests/a.mat.desc" } } } ] })";

std::filesystem::path material_folder() { return std::filesystem::absolute("./res/res_teardown_tests"); }

// Listed first: the folder goes again after the resource system, once no read holds it.
struct material_file
{
	material_file()
	{
		std::filesystem::create_directories(material_folder());
		std::ofstream(material_folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	}

	~material_file() { test_util::remove_tree_quietly(material_folder()); }
};

// The order of the #1533 fixture before its fix: the destructor's body removes the folder while the scene, which may still
// be reading the material (Windows: the read holds the folder, #484), is alive.
struct removed_while_read : material_file, test_util::scene_env
{
	removed_while_read()
	{
		put("model.prefab.desc", MODEL);
		auto loaded = load<scn::world_desc>(put("w0.desc", WORLD));
		BOOST_REQUIRE(loaded);
		world = *loaded;
		scn::prefab_desc::prefab_node instance;
		instance.name = "Inst";
		instance.node_id = 0xc5;
		instance.components["inst"].type_name = "prefab_desc";
		instance.components["inst"].parent_desc = require_loaded<desc::desc_base>(tag_of("model.prefab.desc"));
		world.get_root().children.push_back(instance);
		scn::spawn_world(*assembler, registry, registry.create(), world, "w0", res::tag{});
	}

	~removed_while_read() { test_util::remove_tree_quietly(material_folder()); }

	scn::world_desc world;
	entt::registry registry;
};

}

BOOST_AUTO_TEST_SUITE(ResTeardown)

// Reaching the next case is the check: a throwing remove here ended the run on MSVC Debug with "stack overflow".
BOOST_FIXTURE_TEST_CASE(AFolderRemovedFromADestructorWhileTheSceneReadsIt_EndsNoTest, removed_while_read)
{
	BOOST_TEST(std::filesystem::exists(material_folder() / "a.mat.desc"));
}

BOOST_AUTO_TEST_CASE(TheFolderIsGone_OnceTheResourceSystemThatReadItIsGone)
{
	{
		removed_while_read scene;
		BOOST_TEST(static_cast<bool>(scene.require_loaded<desc::desc_base>(res::tag{ MATERIAL }).get_sync()));
	}
	BOOST_TEST(!std::filesystem::exists(material_folder()));
}

BOOST_AUTO_TEST_CASE(RemoveTreeQuietly_SaysWhetherThePathIsGone)
{
	const test_util::temp_dir dir("remove_tree_quietly");
	const auto file = dir.write("a/b.txt", "x");
	BOOST_TEST(test_util::remove_tree_quietly(dir.path() / "a"));
	BOOST_TEST(!std::filesystem::exists(file));
	BOOST_TEST(test_util::remove_tree_quietly(dir.path() / "never_there"));
}

BOOST_AUTO_TEST_SUITE_END()
