#pragma once
#include "edt_document_creator.h"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace scn { struct timeline_player; class context_set; class prefab_desc; }

namespace edt
{
	class document_manager;
	class selection_service;
	struct editor_services;

	// What the commands that change the scene (A5, #291) work on. All of it outlives the registrations.
	struct scene_command_sources
	{
		document_manager& documents;
		selection_service& selection;
		const editor_services& services;
		// A person's gesture is in progress (a drag, an edit waiting in a field): an agent's edit gets `busy`. Null: never.
		std::function<bool()> gesture_active;
		// Why the asset index cannot judge a guid now: an agent's edit whose references hold a guid gets `busy` with it
		// instead of a verdict from that index (#968). Null or nullopt: judged now.
		std::function<std::optional<std::string>()> asset_index_wait = {};
		// Writes a new prefab file for prefab.create_from_node (prefab_editor_component::create_file). Null: no project is open.
		std::function<document_creation(std::string_view folder, std::string_view name, const scn::prefab_desc& content, const cmd::call& call)> create_prefab = {};
		// The project's prefab_limits.nesting_depth: the new prefab is one level more.
		std::size_t prefab_nesting_limit = 16;
	};

	// scene.node.create/delete/duplicate/reparent/rename, component.add/remove/set, transform.set. A node is named by a
	// ref as in node.get; every edit is one commit of the scene, recorded under the caller's origin. An optional
	// `expected_generation` (the argument, else cmd::call::expected_generation) that is not the scene's gives `stale`.
	// Inside a prefab instance only component.set and transform.set work: they write override records.
	// prefab.create_from_node {ref, folder?, name} writes the node into a new prefab file and leaves an instance of it in its
	// place, under the same ids (#1824); an undo brings the node back and the file stays in the project.
	// timeline.preview {ref, on, time?, clip?} sets the live player's preview in Edit and changes nothing of the document.
	[[nodiscard]] std::vector<registration> register_scene_commands(cmd::command_registry& commands, scene_command_sources sources);

	// The player of the node at `path` (node ids from the world root) in the level's live world `world`; `player` null: no
	// such world, node or player. `runs_timeline`: the world lists scn::timeline, without which nothing plays.
	struct live_player
	{
		scn::timeline_player* player = nullptr;
		entt::registry* registry = nullptr;
		entt::entity entity = entt::null;
		bool runs_timeline = false;
	};
	live_player find_live_player(const editor_services& services, std::string_view world, std::span<const std::uint64_t> path);

	// A preview whose clip ended (a once clip: its player stopped) is turned off, so the Inspector's toggle shows it and the
	// next timeline.preview starts again; the world already put back what it wrote. The editor runs it every frame. How many
	// were turned off.
	std::size_t end_finished_previews(scn::context_set& level);
}
