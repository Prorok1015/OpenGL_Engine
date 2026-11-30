#pragma once
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_desc_file_commands.h"
#include "edt_inspector_panel.h"
#include "edt_instance_material.h"
#include "edt_node_patch.h"
#include "edt_override_edit.h"
#include "edt_data_document_view.h"
#include "edt_desc_problems.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <cstdint>
#include <entt/entt.hpp>
#include <filesystem>
#include <fstream>
#include <format>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <system_error>

// #1403 (EPIC-82 c, PR 3b): the material an instance gives a node, as the value of an embedded data document and the sink that writes it
// back as the one `set /material` record of the instance node.

namespace {

using prefab_node = scn::prefab_desc::prefab_node;
namespace json = boost::json;

// A parent of a data document is a file of the project (res://), so the material of the prefab lives there.
constexpr const char* BASE_MATERIAL = "res://instance_material_tests/a.mat.desc";

constexpr std::uint64_t INST_ID = 0xc5;
constexpr std::uint64_t MESH_ID = 0xe1;

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [ { "__id": "00000000000000c2", "name": "Box" } ]
})";

constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://instance_material_tests/a.mat.desc" } } } ] })";

// A base class listed before scene_env, so the file goes after the resource system that read it.
struct instance_files
{
	instance_files()
	{
		std::filesystem::create_directories(base_folder());
		std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	}

	~instance_files() { test_util::remove_tree_quietly(base_folder()); }

	static std::filesystem::path base_folder() { return std::filesystem::absolute("./res/instance_material_tests"); }
};

struct instance_fixture : instance_files, test_util::scene_env
{
	instance_fixture()
	{
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		put("model.prefab.desc", MODEL);
		auto loaded = load<scn::world_desc>(put("w0.desc", WORLD));
		BOOST_REQUIRE(loaded);
		scene.world_descs.push_back(*loaded);
		scene.world_names.emplace_back("w0");
		scene.active_world_idx = 0;
		scene.set_pusher([] { return true; });
		scene.set_world_reloader([](std::size_t) { return true; });
		scene.set_node_patcher([this](std::span<const edt::scene_node_edit> edits) {
			++patches;
			return edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, edits);
		});

		prefab_node instance;
		instance.name = "Inst";
		instance.node_id = INST_ID;
		instance.components["inst"].type_name = "prefab_desc";
		instance.components["inst"].parent_desc = require_loaded<desc::desc_base>(tag_of("model.prefab.desc"));
		scene.world_descs[0].get_root().children.push_back(instance);
		scene.commit("Add instance");
		deep_root = deep.create();
		scn::spawn_world(*assembler, deep, deep_root, scene.world_descs[0], "w0", res::tag{});
		pump();
	}

	~instance_fixture()
	{
		deep.clear();
	}

	edt::instance_material_site site() const { return { "w0", { INST_ID }, { MESH_ID }, "mesh" }; }

	entt::entity live_mesh() { return scn::node_index::get(deep).find(std::vector<std::uint64_t>{ INST_ID, MESH_ID }); }

	scn::pass_queue live_queue()
	{
		const entt::entity mesh = live_mesh();
		BOOST_REQUIRE(deep.valid(mesh));
		const auto material = deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync();
		BOOST_REQUIRE(material);
		return material->queue;
	}

	static edt::desc_file_layout project_layout()
	{
		edt::desc_file_layout layout;
		layout.top_layer = [] { return std::filesystem::absolute("./res"); };
		layout.layers = [] { return std::vector<std::filesystem::path>{ std::filesystem::absolute("./res") }; };
		layout.open_level_files = [] { return std::vector<std::string>{}; };
		return layout;
	}

	std::unique_ptr<edt::data_document> window(edt::instance_material_value&& opened)
	{
		auto document = std::make_unique<edt::data_document>(services, project_layout());
		const edt::open_result result = document->open_embedded(std::move(opened.value));
		BOOST_REQUIRE_MESSAGE(result.opened, result.error);
		return document;
	}

	// The material's window opened from the asset browser: the file itself.
	std::unique_ptr<edt::data_document> asset_window()
	{
		auto document = std::make_unique<edt::data_document>(services, project_layout());
		const edt::open_result result = document->open(res::tag{ BASE_MATERIAL });
		BOOST_REQUIRE_MESSAGE(result.opened, result.error);
		return document;
	}

	static std::string read_text(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	static std::string base_file_text() { return read_text(base_folder() / "a.mat.desc"); }

	// The level as level_controller::level_file_json writes it.
	json::value written_level(const std::vector<scn::world_desc>& worlds)
	{
		json::value level{ scn::level_desc::build_json("lvl", worlds, *descs, {}) };
		edt::override_edit::write_record_references(*descs, *assembler, worlds, std::span<const res::tag>{}, level);
		descs->write_references(level);
		return level;
	}

	json::value written_record()
	{
		const json::value level = written_level(scene.world_descs);
		const json::value* written = nullptr;
		for (const json::value& node : level.at("worlds").as_array().at(0).at("children").as_array()) {
			if (node.at("__id").as_string() == "00000000000000c5") {
				written = &node.at("overrides").as_array().at(0).at("value");
			}
		}
		BOOST_REQUIRE(written != nullptr);
		return *written;
	}

	static bool set_queue(edt::data_document& document, std::string_view queue)
	{
		return document.edit([queue](json::value& shown) {
			shown.as_object()["queue"] = std::string(queue);
			return true;
		});
	}

	prefab_node& instance() { return scene.world_descs[0].get_root().children.back(); }

	json::object canonical(std::string_view queue) const
	{
		return json::parse(std::format(R"({{ "__type": "material_desc", "__version": {}, "__parent": "{}", "queue": "{}" }})",
			descs->current_version("material_desc"), BASE_MATERIAL, queue)).as_object();
	}

	std::size_t records() { return instance().overrides.size(); }

	edt::editor_services services;
	edt::scene_document scene;
	entt::registry deep;
	entt::entity deep_root = entt::null;
	int patches = 0;
};

}
