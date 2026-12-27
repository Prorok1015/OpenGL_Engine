#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_inspector_panel.h"
#include "edt_level_controller.h"
#include "edt_particle_preview_component.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_ui_probe.h"
#include "edt_world_controller.h"
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_particles.h>
#include <imgui.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// #2040: an effect added to a level is an instance of an engine prefab; selected, it previews, and its controls are under
// the component in the Inspector.
namespace
{
	namespace fs = std::filesystem;

	constexpr std::uint64_t k_effect = 0xa2;

	struct effect_fixture : test_util::scene_env
	{
		effect_fixture()
		{
			fs::create_directories(content);
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ content },
				res::mount_access::read_write, res::write_policy::allow_all());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::engine, std::vector<fs::path>{ fs::path(SNK_CORE_RES_DIR) },
				res::mount_access::read_only);
			hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
			mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
			services.ctx_manager = mgr;
			services.base_descs = descs.get();
			services.base_resources = rs.get();
			services.base_assembler = assembler.get();
			services.base_sfactory = &sf;

			const res::tag tag = put("lv.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
				{"__type":"world_desc","__version":6,"name":"w0","systems":[],"children":[
					{"__id":"00000000000000a2","name":"fx","components":{"ref":"engine://particles/sparks.prefab.desc"}}]}]})");
			state.editor_tag = tag;
			auto handle = rs->require_sync<scn::level_desc>(tag);
			BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
			BOOST_REQUIRE(state.has_active_world());
			pump();
		}

		~effect_fixture()
		{
			rs->unregistrate_resolver(res::tag::engine);
			rs->unregistrate_resolver(res::tag::default_protocol());
		}

		entt::registry& world() { return mgr->level_set().get("w0").state(); }
		entt::entity effect() { return scn::node_index::get(world()).find(std::vector<std::uint64_t>{ k_effect }); }

		test_util::temp_dir dir{ "edt_particle_preview" };
		const fs::path content = dir.path() / "content";
		std::shared_ptr<scn::hot_reload_manager> hot;
		ecs::system_factory sf;
		std::shared_ptr<scn::context_manager> mgr;
		edt::editor_services services;
		edt::editor_events events;
		edt::scene_document state;
		edt::scene_editor scene_ed{ state, services };
		edt::world_controller world_ctrl{ state, services };
		edt::level_controller level_ctrl{ state, services, scene_ed, world_ctrl };
		edt::selection_service selection{ events };
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtParticlePreviewComponent, effect_fixture)

BOOST_AUTO_TEST_CASE(ASelectedEffectInstance_Previews_AndShowsRestartAndPause)
{
	BOOST_REQUIRE((effect() != entt::null));
	BOOST_REQUIRE((world().all_of<scn::particle_emitter>(effect())));

	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

	std::vector<std::string> lines;
	{
		edt::inspector_panel inspector;
		edt::particle_preview_component preview(edt::particle_preview_component::ports{ selection, services, state, inspector, {},
			std::make_shared<edt::ui_probe>([&lines](const std::string& line) { lines.push_back(line); }) });
		scn::prefab_desc::prefab_node node;
		node.node_id = k_effect;
		node.name = "fx";
		scn::prefab_desc::prefab_comp_node ref;
		ref.type_name = "prefab_desc";
		ref.overrides["name"] = "fx";
		node.components["ref"] = ref;
		inspector.set_selected_node(&node);
		selection.select(edt::selection{ .document = state.id(), .world = "w0", .path = { k_effect }, .target = {} });

		preview.tick();
		const auto* runtime = world().try_get<scn::particle_runtime>(effect());
		BOOST_REQUIRE(runtime);
		BOOST_TEST(runtime->preview);

		for (int i = 0; i < 2; ++i) {
			ImGui::NewFrame();
			ImGui::SetNextWindowSize(ImVec2(700.f, 500.f));
			inspector.render();
			ImGui::EndFrame();
		}
	}
	ImGui::DestroyContext(context);

	for (const std::string_view button : { "'Restart'", "'Pause'" }) {
		BOOST_TEST_CONTEXT(button) {
			BOOST_TEST(std::ranges::any_of(lines, [&](const std::string& line) { return line.find(button) != std::string::npos; }));
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
