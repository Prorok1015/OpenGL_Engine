#include <snk/editor/edt_search_sources.h>
#include <snk/command/cmd_registry.h>
#include <string>
#include <unordered_set>

namespace {
	std::uint64_t hash_of(std::uint64_t seed, std::string_view text)
	{
		for (const char c : text) {
			seed ^= static_cast<unsigned char>(c);
			seed *= 0x100000001b3ull;
		}
		return seed * 0x100000001b3ull ^ 0xff;
	}
}

edt::registration edt::add_command_search_source(search_index& index, action_registry& actions)
{
	search_source_desc desc;
	desc.name = "Commands";
	desc.revision = [&actions] {
		return actions.commands().generation() * 1024 + actions.menus().size();
	};
	desc.collect = [&actions](const search_emit& emit) {
		std::unordered_set<std::string> seen;
		for (const std::string& menu : actions.menus()) {
			for (const menu_item_info& item : actions.items(menu)) {
				search_result result;
				result.id = item.id;
				result.title = item.label;
				result.path = { menu };
				result.kind = search_kind::command;
				result.keywords.push_back(item.id);
				if (!item.shortcut_text.empty()) result.keywords.push_back(item.shortcut_text);
				if (const cmd::command_desc* command = actions.find(item.id); command && !command->summary.empty()) {
					result.keywords.push_back(command->summary);
				}
				result.command = item.id;
				seen.insert(item.id);
				emit(std::move(result));
			}
		}
		for (const cmd::command_desc* command : actions.commands().list()) {
			if (seen.contains(command->id)) continue;
			search_result result;
			result.id = command->id;
			result.title = command->summary.empty() ? command->id : command->summary;
			result.path = { "Commands" };
			result.kind = search_kind::command;
			result.keywords.push_back(command->id);
			result.command = command->id;
			emit(std::move(result));
		}
	};
	return index.add_source(std::move(desc));
}

edt::registration edt::add_panel_search_source(search_index& index, panel_registry& panels)
{
	search_source_desc desc;
	desc.name = "Windows";
	desc.revision = [&panels] {
		std::uint64_t hash = 0xcbf29ce484222325ull;
		for (const panel_info& panel : panels.panels()) {
			hash = hash_of(hash, panel.id);
			hash = hash_of(hash, panel.title);
		}
		return hash;
	};
	desc.collect = [&panels](const search_emit& emit) {
		for (const panel_info& panel : panels.panels()) {
			search_result result;
			result.id = panel.id;
			result.title = panel.title;
			result.path = { std::string{ view_menu_name } };
			result.kind = search_kind::panel;
			result.keywords = { panel.id, "window", "panel" };
			result.reveal = [&panels, id = panel.id] { return panels.set_open(id, true); };
			emit(std::move(result));
		}
	};
	return index.add_source(std::move(desc));
}
