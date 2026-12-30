#pragma once
#include "../controller/edt_render_pipeline_problems.h"
#include "edt_anim_problems.h"
#include "edt_atlas_problems.h"
#include "edt_data_problems.h"
#include "edt_localization_problems.h"
#include "edt_text_problems.h"
#include "edt_desc_location.h"
#include "edt_desc_problems.h"
#include "edt_font_problems.h"
#include "edt_sound_problems.h"
#include "edt_play_preflight.h"
#include "edt_shader_problems.h"
#include "edt_world_problems.h"
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aud { class audio_system; }
namespace ds { class task_system; }
namespace gs { class input_actions; }
namespace rnd { class text_services; }

namespace edt
{
	class asset_component;
	class editor_context;
	class problems_panel;
	class scene_document;
	class world_controller;
	struct editor_services;
	struct problem;

	// What the Problems panel shows and where a row leads, whole: the publishers of the sources "desc", "world", "play", "shader" (and
	// the input conflicts, "input"), what a double click on a row does (`go_to_problem`: select its node, or open its file), the fixes of
	// the source "assets" the panel offers, and the refresh of the world rows on every change of the level. The publishers live here
	// and are handed out by reference to whatever reports into them (the prefab editor, the level load, the drop of an asset, Play).
	// editor_system creates it before the prefab editor, which reports into it, and so declares it before everything that holds one
	// of those references.
	class problems_component
	{
	public:
		struct ports
		{
			editor_context& context;
			scene_document& state;
			editor_services& services;
			world_controller& worlds;
			// Null without a project (the asset database exists only with one): read when asked.
			std::function<asset_component*()> assets;
			// Opens the file a row leads to; false when nothing opens it (`quiet`: a link, not a double click).
			std::function<bool(const res::tag&, bool quiet)> open_asset;
			std::function<bool()> play_active;
			// Opens a file on the disk in the app the system gives it (a shader's row); the error, empty when it opened.
			std::function<std::string(const std::filesystem::path&)> open_file;
			// Opens a shader source in the GLSL editor at a line (1-based); false when it did not open. Late-bound: the editor is made after
			// this component. Null (or false): the row's file goes to `open_file`.
			std::function<bool(const res::tag&, int line)> open_shader_source = {};
			// Selects a node of the active world as a click in the Hierarchy does; `target` is the tail of `path` below a prefab instance.
			// Late-bound: the panels are made after this component. Null: a node below an instance is not selected.
			std::function<bool(const std::vector<std::uint64_t>& path, const std::vector<std::uint64_t>& target)> select_node = {};
			// Opens a prefab in the Prefab Editor and selects the node there. Late-bound; null: the file opens without a selection.
			std::function<void(const res::tag&, const std::vector<std::uint64_t>& path)> open_prefab_node = {};
			// Opens a data document and shows the field at `pointer`; false: the file is not one. Late-bound; null: no fields.
			std::function<bool(const res::tag&, std::string pointer)> open_field = {};
			// The fix of a row of the source "modules": builds the project's modules and loads them. Late-bound; null: no fix.
			std::function<void()> rebuild_modules = {};
			// The project's code/ folder, where the rows of a build lead. Null or nullopt: no project.
			std::function<std::optional<std::filesystem::path>()> code_dir = {};
		};

		explicit problems_component(ports from);
		~problems_component();
		problems_component(const problems_component&) = delete;
		problems_component& operator=(const problems_component&) = delete;

		// The world rows follow the level: refreshed when a document or its active world changes.
		void install();
		// The panel's double click, the fixes of the source "assets" and Edit > Undo's twin, the "Undo: <label>" button.
		void wire(problems_panel& panel);

		desc_problem_publisher& desc() { return m_desc; }
		play_preflight_publisher& play_preflight() { return m_play_preflight; }
		// The unknown systems of the worlds' plans as problems (#549); refreshed on every change of the level.
		void refresh_world();
		// The prefab instances of the open level (#150): overrides the editor never makes, and prefabs that instantiate themselves,
		// as the scope "instances" of the source "desc"; refreshed with the world rows.
		void refresh_instances();
		// Bindings two actions share are problems of the source "input" (the frame hook; only when the actions changed).
		void follow_input_actions(const gs::input_actions& actions);
		// The shader programs that did not build are problems of the source "shader" (the frame hook; only when the renderer's
		// problems changed).
		void follow_shaders();
		// What the renderer says of the pipelines the views draw with.
		void follow_pipelines();
		// The timeline players of every world that cannot play are problems of the source "anim" (the frame hook; only when
		// the game layer's scene_layer::timeline_problems_generation moved).
		void follow_timelines();
		// The embedded worlds the level set could not make are rows of the source "world" (#1630; the frame hook, only when
		// the set's embedded_world_generation moved).
		void follow_embedded_worlds();
		// The rows of every level world's scn::ui_layout_problems and scn::view_problems are rows of the source "world"
		// (#1635, #1624; the frame hook, only when one of their generations, or the set's worlds, changed).
		void follow_ui_layout();
		// The font files of the project that did not load, and the fallback chains that are cut, are rows of the source "fonts.files" (#1652;
		// the frame hook, only when the asset database's revision moved or a font was still loading). Nothing without FreeType (no font
		// adapter) or without a project.
		void follow_fonts();
		// The sounds of the project that do not load, and those known to be damaged, are rows of the source "audio" (#1976; the frame hook, only when the
		// asset database's revision moved or a sound is being judged). Nothing without a project.
		void follow_sounds(const aud::audio_system* audio);
		// The load warnings of the game module's data documents are rows of the source "data" (#2256; the frame hook, reads only when
		// the asset database's revision or the game layer moved, or while documents load). Nothing without a project or a module.
		void follow_data_documents(ds::task_system* tasks, bool packaging);
		void wait_for_data_check() { m_data.wait_for_check(); }
		// Drops the rows of "data" and its loads: before the game layer goes. With the context gone only the loads.
		void forget_data_documents(bool context_alive);
		// Found by an import.
		void sound_is_damaged(const res::tag& file) { m_sounds.file_is_damaged(file); }
		// What the glyph atlas reported (an atlas full, a glyph that cannot be rasterized) as rows of the source "fonts.atlas" (#1658; the frame
		// hook, only when `text.problems_generation()` moved).
		void follow_atlas(const rnd::text_services& text);
		// The texts of the level's worlds and of the open prefabs with a problem as rows of the source "fonts.texts" (#1658; the frame
		// hook, only when a world's scn::text_problems, the level or a prefab changed). Not the worlds of Play. Nothing without FreeType.
		void follow_texts();
		// The source "localization" (EPIC-76): the string tables when a file changes, the keys of the open level and prefabs.
		void follow_localization();
		// Drops the rows of "fonts.files" and the handles that keep the fonts loaded (before the font adapter goes). With the context gone
		// (`context_alive` false) only the handles: its problem list is not there to touch.
		void forget_fonts(bool context_alive);
		// The rows a Check made (#1386), next to the renderer's of the source "shader" until those change.
		void show_shader_check(std::vector<rnd::shader_problem> rows) { m_shader.set_check(std::move(rows)); }
		// What a row of Problems (double click, Enter, "Go to") leads to: its node selected in its world, or its file opened when an
		// asset kind opens it; nothing for a node that is gone or a level that is not open (#596).
		void go_to_problem(const std::string& source, const problem& item);
		void go_to(const desc_target& target);
		// A row of Package Game: its field, else its node, else its resource; a compiler's row leads to the code file.
		void go_to_package_problem(const problem& item);
		void go_to_code_problem(const problem& item);

	private:
		bool opens_in_prefab_editor(const res::tag& resource) const;

		ports m_ports;
		world_problem_publisher m_world;
		// The source "desc" (#596): the scopes "level" (load and hot reload), "drop" and "prefab" (the open preview).
		desc_problem_publisher m_desc;
		// The source "play" (#597): the last check before Play.
		play_preflight_publisher m_play_preflight;
		// The source "shader" (#1201).
		shader_problem_publisher m_shader;
		pipeline_problem_publisher m_pipelines;
		// The source "anim" (#1472 PR 3a).
		anim_problem_publisher m_anim;
		// The source "fonts.files" (#1652).
		font_problem_publisher m_fonts;
		sound_problem_publisher m_sounds;
		// The source "fonts.atlas" (#1658).
		atlas_problem_publisher m_atlas;
		// The source "fonts.texts" (#1658).
		text_problem_publisher m_texts;
		localization_problem_publisher m_localization;
		data_problem_publisher m_data;
		const void* m_embedded_set = nullptr;
		std::uint64_t m_embedded_generation = 0;
		const void* m_ui_layout_set = nullptr;
		std::uint64_t m_ui_layout_key = 0;
		// gs::input_actions::revision() the Problems of the source "input" were last made for.
		std::uint64_t m_input_revision = ~std::uint64_t{ 0 };
		// A fix's question holds it weakly: answered after this component went, it runs nothing.
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
		// Last, so the listeners go before what they call.
		std::vector<connection> m_connections;
	};
}
