#include "edt_timeline_node_preview.h"
#include "edt_problems_component.h"
#include "edt_code_location.h"
#include "edt_game_package_component.h"
#include "edt_module_problems.h"
#include <boost/json/parse.hpp>
#include <fstream>
#include <iterator>
#include "edt_asset_component.h"
#include "edt_asset_problems.h"
#include "edt_input_actions_view.h"
#include "edt_instance_problems.h"
#include "edt_prefab_document.h"
#include "edt_problems_panel.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_shader_source_documents.h"
#include "edt_world_controller.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/desc/desc_system.h>
#include <snk/common/logger/engine_log.h>
#include <format>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_text_problems.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/level/scn_view_problems.h>
#include <imgui.h>
#include <algorithm>
#include <format>
#include <cstdint>
#include <functional>
#include <string_view>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>

namespace
{
	constexpr const char* k_instances_scope = "instances";
}

edt::problems_component::problems_component(ports from)
	: m_ports(std::move(from))
{
}

edt::problems_component::~problems_component() = default;

void edt::problems_component::install()
{
	m_connections.push_back(m_ports.context.events().document_changed.subscribe([this](document_id, std::uint64_t) { refresh_world(); }));
	m_connections.push_back(m_ports.context.events().active_world_changed.subscribe([this](document_id) { refresh_world(); }));
}

void edt::problems_component::wire(problems_panel& panel)
{
	panel.set_on_activate([this](const std::string& source, const problem& item) { go_to_problem(source, item); });
	// The idle gate of Edit > Undo (register_edit_actions): no dialog waiting, no gesture in progress.
	const auto problems_idle = [this] { return m_ports.context.dialogs().pending() == 0 && !ImGui::IsAnyItemActive(); };
	// The asset fixes are the person's own: no command, so no agent reaches them.
	panel.set_actions([this](const std::string& source, const problem& item) {
		std::vector<std::pair<std::string, std::function<void()>>> out;
		if (source == module_problem_publisher::source && m_ports.rebuild_modules) {
			out.emplace_back("Rebuild", m_ports.rebuild_modules);
			return out;
		}
		asset_component* assets = m_ports.assets();
		if (source != asset_problem_publisher::source || !assets) {
			return out;
		}
		for (problem_action& action : assets->problem_actions(item)) {
			std::string label = action.label;
			out.emplace_back(std::move(label), [this, item, action = std::move(action), layers = assets->database().layers()] {
				const fix_question ask = [this](const problem_action& asked, std::function<void(bool)> answer) {
					dialog_service& dialogs = m_ports.context.dialogs();
					if (!dialogs.can_show()) {
						return false;
					}
					dialogs.choose(asked.label, asked.confirm, { asked.label, "Cancel" },
						[answer = std::move(answer)](std::optional<std::size_t> picked) { answer(picked && *picked == 0); });
					return true;
				};
				// The answer may come after a project switch: the fix is found again only in the project it was asked for.
				auto again = [this, item, label = action.label, layers, alive = std::weak_ptr<int>(m_alive)]() -> std::optional<problem_action> {
					if (alive.expired()) {
						return std::nullopt;
					}
					asset_component* now = m_ports.assets();
					if (!now || now->database().layers() != layers) {
						return std::nullopt;
					}
					for (problem_action& found : now->problem_actions(item)) {
						if (found.label == label) {
							return std::move(found);
						}
					}
					return std::nullopt;
				};
				run_person_fix(action, ask, std::move(again));
			});
		}
		return out;
	}, problems_idle);
	panel.set_undo(
		[this]() -> std::optional<std::string> {
			asset_component* assets = m_ports.assets();
			return assets ? assets->next_undo_label() : std::nullopt;
		},
		[this] {
			asset_component* assets = m_ports.assets();
			if (!assets) {
				return;
			}
			if (const asset_fix_result result = assets->undo_last(); !result.ok) {
				egLOG_ERROR("assets", "{}", result.error);
			}
		},
		problems_idle);
}

void edt::problems_component::refresh_world()
{
	m_world.refresh(m_ports.context.problems(), m_ports.state, m_ports.services.level_set());
	refresh_instances();
}

void edt::problems_component::refresh_instances()
{
	const scene_document& state = m_ports.state;
	std::vector<instance_world> worlds;
	level_worlds located;
	located.level = state.level_tag.string();
	located.names = { located.level };
	for (std::size_t i = 0; i < state.world_descs.size(); ++i) {
		const res::tag file = state.world_tag(i);
		const std::string file_name = file.is_valid() ? std::string(file.view()) : located.level;
		worlds.push_back({ &state.world_descs[i], file_name, file.is_valid() ? std::string{} : std::format("/worlds/{}", i) });
		located.worlds.push_back({ i < state.world_names.size() ? state.world_names[i] : std::string{}, &state.world_descs[i].get_root(), file_name });
	}
	const std::vector<res::diagnostic> items = instance_diagnostics(worlds, m_ports.services.assembler());
	if (items.empty()) {
		m_desc.clear(m_ports.context.problems(), k_instances_scope);
		return;
	}
	m_desc.report(m_ports.context.problems(), k_instances_scope, items, {}, {},
		[&located](const res::diagnostic& item) { return locate_desc(located, item.resource, item.json_path); });
}

void edt::problems_component::follow_input_actions(const gs::input_actions& actions)
{
	if (actions.revision() == m_input_revision) return;
	m_input_revision = actions.revision();
	auto problems = input_actions_view::conflict_problems(actions.conflicts());
	if (problems.empty()) m_ports.context.problems().clear("input");
	else m_ports.context.problems().set("input", std::move(problems));
}

void edt::problems_component::follow_shaders()
{
	m_shader.follow(m_ports.context.problems(), m_ports.context.render());
}

void edt::problems_component::follow_pipelines()
{
	const rnd::render_system& renderer = m_ports.context.render();
	m_pipelines.follow(m_ports.context.problems(), renderer.pipeline_problems_generation(),
		[&renderer] { return renderer.pipeline_problems(); }, [this](const res::tag& file) {
			const document* open = m_ports.context.documents().find_by_source(file);
			return open && open->is_dirty();
		});
}

void edt::problems_component::follow_embedded_worlds()
{
	const scn::context_set* level = m_ports.services.level_set();
	const std::uint64_t generation = level ? level->embedded_world_generation() : 0;
	if (level == m_embedded_set && generation == m_embedded_generation) return;
	m_embedded_set = level;
	m_embedded_generation = generation;
	refresh_world();
}

void edt::problems_component::follow_ui_layout()
{
	const scn::context_set* level = m_ports.services.level_set();
	// A reload can rebuild the worlds with the same generations: their names, registries and number are in the key too.
	std::uint64_t key = 14695981039346656037ull;
	const auto mix = [&key](std::uint64_t value) { key = (key ^ value) * 1099511628211ull; };
	if (level) {
		std::uint64_t worlds = 0;
		level->for_each([&](const scn::world_context& world) {
			++worlds;
			mix(std::hash<std::string_view>{}(world.get_name()));
			mix(reinterpret_cast<std::uintptr_t>(&world.state()));
			const auto* layout = world.state().ctx().find<scn::ui_layout_problems>();
			mix(layout ? layout->generation : 0);
			const auto* views = world.state().ctx().find<scn::view_problems>();
			mix(views ? views->generation : 0);
		});
		mix(worlds);
	}
	if (level == m_ui_layout_set && key == m_ui_layout_key) return;
	m_ui_layout_set = level;
	m_ui_layout_key = key;
	refresh_world();
}

void edt::problems_component::follow_timelines()
{
	// The game layer's counter; a new layer starts it again, so its generation is part of the key.
	const auto manager = m_ports.services.ctx_manager.lock();
	const scn::scene_layer* layer = manager ? manager->game_layer() : nullptr;
	const std::uint64_t layer_generation = manager ? manager->game_layer_generation() : 0;
	const std::uint64_t problems = layer ? layer->timeline_problems_generation() : 0;
	const std::uint64_t key = (layer_generation << 40) ^ problems ^ (layer ? 1u : 0u);
	m_anim.follow(m_ports.context.problems(), key, [this] {
		std::vector<scn::timeline_player_problem> items;
		const auto manager = m_ports.services.ctx_manager.lock();
		if (!manager) {
			return items;
		}
		manager->for_each_set([&items](scn::context_set& set) {
			set.for_each([&items](scn::world_context& world) {
				std::vector<scn::timeline_player_problem> found = scn::timeline_player_problems(world.state());
				drop_mirror_problems(found);
				items.insert(items.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
			});
		});
		return items;
	});
}

namespace
{
#if SNK_HAS_FREETYPE
	// Changes with the bytes of the file; empty: no such file.
	std::string stamp_of(const edt::asset_database& database, const res::tag& tag)
	{
		const edt::asset_record* record = database.find_any_case(tag);
		if (!record) return {};
		return std::format("{}:{}:{}:{}:{}", record->size, record->mtime, record->meta_size, record->meta_mtime, record->content_hash);
	}
#endif

	std::vector<res::tag> files_named(const edt::asset_database& database, std::string_view suffix)
	{
		std::vector<res::tag> out;
		for (const auto& [path, record] : database.records()) {
			if (path.ends_with(suffix)) out.push_back(record.path);
		}
		return out;
	}
}

void edt::problems_component::follow_sounds(const aud::audio_system* audio)
{
	if (audio) {
		for (const res::tag& file : audio->damaged_files()) m_sounds.file_is_damaged(file);
	}
	asset_component* assets = m_ports.assets ? m_ports.assets() : nullptr;
	if (!assets) {
		m_sounds.clear(m_ports.context.problems());
		return;
	}
	const asset_database& database = assets->database();
	m_sounds.follow(m_ports.context.problems(), database.revision(), m_ports.context.resources(),
		[&database] { return files_named(database, ".sound.desc"); }, [&database](const res::tag& tag) -> std::string {
			// Without the hash, which comes later than the file: it would have every sound loaded twice.
			const asset_record* record = database.find_any_case(tag);
			return record ? std::format("{}:{}", record->size, record->mtime) : std::string{};
		});
}

void edt::problems_component::follow_data_documents(ds::task_system* tasks)
{
	asset_component* assets = m_ports.assets ? m_ports.assets() : nullptr;
	const desc::desc_system* layer = m_ports.services.descs();
	const desc::desc_system* base = m_ports.services.base_descs;
	const std::shared_ptr<scn::context_manager> manager = m_ports.services.ctx_manager.lock();
	if (!assets || !manager || !layer || !base || layer == base) {
		m_data.clear(m_ports.context.problems());
		return;
	}
	const asset_database& database = assets->database();
	m_data.follow(m_ports.context.problems(), database.revision(), manager->game_layer_generation(),
		[&database, layer, base] {
			const std::vector<std::string> engine = base->document_types();
			std::vector<std::string> module_types;
			std::ranges::set_difference(layer->document_types(), engine, std::back_inserter(module_types));
			std::vector<res::tag> out;
			for (const auto& [path, record] : database.records()) {
				if (record.desc_type && std::ranges::binary_search(module_types, *record.desc_type)) out.push_back(record.path);
			}
			return out;
		},
		[&database](const res::tag& tag) -> std::string {
			const asset_record* record = database.find_any_case(tag);
			return record ? std::format("{}:{}", record->size, record->mtime) : std::string{};
		},
		[this](const res::tag& tag, bool again) {
			res::resource_system& resources = *m_ports.services.resources();
			if (again) resources.evict_cached(tag);
			return resources.require<desc::desc_base>(tag);
		},
		{ .descs = layer, .tasks = tasks, .paused = m_ports.play_active() });
}

void edt::problems_component::forget_data_documents(bool context_alive)
{
	if (context_alive) m_data.clear(m_ports.context.problems());
	else m_data.drop_loads();
}

void edt::problems_component::follow_fonts()
{
#if SNK_HAS_FREETYPE
	asset_component* assets = m_ports.assets ? m_ports.assets() : nullptr;
	if (!assets) {
		m_fonts.clear(m_ports.context.problems());
		return;
	}
	asset_database& database = assets->database();
	m_fonts.follow(m_ports.context.problems(), database.revision(),
		[&database] { return files_named(database, ".font.desc"); },
		[this](const res::tag& tag) { return load_font(m_ports.context.resources(), tag); },
		[&database](const res::tag& tag) { return stamp_of(database, tag); });
#endif
}

void edt::problems_component::follow_atlas(const rnd::text_services& text)
{
	m_atlas.follow(m_ports.context.problems(), text.problems_generation(), text.problems(),
		[&text](std::uint64_t id) { return text.glyph_font_tag(id); });
}

void edt::problems_component::follow_texts()
{
#if SNK_HAS_FREETYPE
	const scn::context_set* level = m_ports.services.level_set();
	std::uint64_t key = 14695981039346656037ull;
	const auto mix = [&key](std::uint64_t value) { key = (key ^ value) * 1099511628211ull; };
	const auto mix_world = [&mix](const entt::registry& world) {
		mix(reinterpret_cast<std::uintptr_t>(&world));
		const auto* texts = world.ctx().find<scn::text_problems>();
		mix(texts ? texts->generation : 0);
	};
	// The names and the paths of the nodes are in the rows too: any edit asks again.
	mix(m_ports.state.generation());
	// Save As moves the level to another file without an edit.
	mix(std::hash<std::string_view>{}(m_ports.state.level_tag.view()));
	if (level) {
		level->for_each([&](const scn::world_context& world) {
			mix(std::hash<std::string_view>{}(world.get_name()));
			mix_world(world.state());
		});
	}
	const auto for_each_prefab = [this](const auto& visit) {
		m_ports.context.documents().for_each([&visit](document& open) {
			auto* prefab = dynamic_cast<prefab_document*>(&open);
			const entt::registry* world = prefab && prefab->is_open() ? prefab->get_registry() : nullptr;
			if (world) visit(*prefab, *world);
		});
	};
	for_each_prefab([&](const prefab_document& prefab, const entt::registry& world) {
		mix(prefab.id());
		mix(prefab.generation());
		mix_world(world);
	});
	if (!m_texts.moved(key)) return;
	std::vector<text_problem_world> worlds;
	if (level) {
		level->for_each([&](const scn::world_context& world) {
			worlds.push_back({ &world.state(), std::string(world.get_name()), m_ports.state.level_tag.string(), {} });
		});
		// The nodes of an embedded world are those of its prefab, not of the level.
		level->for_each([&](const scn::world_context& holder) {
			for (const auto [entity, asked] : holder.state().view<const scn::embedded_world>().each()) {
				const scn::world_context* made = level->embedded_world_of(holder, entity);
				if (!made) continue;
				const auto listed = std::ranges::find(worlds, &made->state(), &text_problem_world::state);
				if (listed != worlds.end()) listed->prefab = asked.content.string();
			}
		});
	}
	for_each_prefab([&](const prefab_document& prefab, const entt::registry& world) {
		worlds.push_back({ &world, prefab.prefab_name(), {}, prefab.source_tag().string() });
	});
	m_texts.publish(m_ports.context.problems(), key, worlds);
#endif
}

void edt::problems_component::follow_localization()
{
	asset_component* assets = m_ports.assets ? m_ports.assets() : nullptr;
	if (!assets) {
		m_localization.clear(m_ports.context.problems());
		return;
	}
	// The worlds of the level and the open prefabs, not those of Play, as follow_texts takes them.
	const auto for_each_world = [this](const auto& visit) {
		if (const scn::context_set* level = m_ports.services.level_set()) {
			level->for_each([&](const scn::world_context& world) { visit(world.state(), m_ports.state.level_tag.string()); });
		}
		m_ports.context.documents().for_each([&visit](document& open) {
			auto* prefab = dynamic_cast<prefab_document*>(&open);
			const entt::registry* world = prefab && prefab->is_open() ? prefab->get_registry() : nullptr;
			if (world) visit(*world, prefab->source_tag().string());
		});
	};
	// Of the keys as they are in the worlds now, so a row never lags behind a world that is rebuilt later in the frame.
	std::uint64_t keys_version = 14695981039346656037ull;
	const auto mix = [&keys_version](std::uint64_t value) { keys_version = (keys_version ^ value) * 1099511628211ull; };
	for_each_world([&mix](const entt::registry& world, const std::string& file) {
		for (const auto [entity, named] : world.view<const scn::text_key>().each()) {
			mix(std::hash<std::string_view>{}(file));
			mix(std::hash<std::string_view>{}(named.key));
		}
	});
	const std::uint64_t tables_revision = assets->database().revision();
	if (!m_localization.moved(tables_revision, keys_version)) return;
	std::vector<loc::named_key> keys;
	for_each_world([&keys](const entt::registry& world, const std::string& file) {
		for (const auto [entity, named] : world.view<const scn::text_key>().each()) {
			if (!named.key.empty()) keys.push_back({ file, named.key });
		}
	});
	m_localization.publish(m_ports.context.problems(), tables_revision, keys_version,
		[this] { return load_string_tables(m_ports.context.resources(), res::tag{ loc::k_manifest }); }, keys);
}

void edt::problems_component::forget_fonts(bool context_alive)
{
	if (context_alive) {
		m_texts.clear(m_ports.context.problems());
		m_localization.clear(m_ports.context.problems());
		m_atlas.clear(m_ports.context.problems());
		m_fonts.clear(m_ports.context.problems());
	} else {
		m_fonts.drop_handles();
	}
}

void edt::problems_component::go_to_problem(const std::string& source, const problem& item)
{
	if (source == game_package_component::k_problem_source) {
		go_to_package_problem(item);
		return;
	}
	if (source == font_problem_publisher::source || source == sound_problem_publisher::source || source == atlas_problem_publisher::source) {
		if (item.file.empty()) return;
		desc_target target;
		target.resource = item.file;
		go_to(target);
		return;
	}
	if (source == text_problem_publisher::source) {
		if (const auto target = m_texts.target_of(item)) go_to(*target);
		return;
	}
	if (source == data_problem_publisher::source) {
		if (item.file.empty()) return;
		if (!item.notes.empty() && m_ports.open_field && m_ports.open_field(res::tag{ item.file }, item.notes.front())) return;
		desc_target target;
		target.resource = item.file;
		go_to(target);
		return;
	}
	if (source == shader_problem_publisher::source) {
		if (m_ports.open_shader_source && !item.file.empty() && !shader_preview_id_of(item.file).empty()) {
			// A suffix the editor opens: when it fails the reason has been shown, and the system's app is not tried instead.
			m_ports.open_shader_source(res::tag{ item.file }, item.line);
			return;
		}
		// Not one the editor opens (an upper-case suffix, none): the file opens in the app the system gives it, at its top.
		const auto disk_path = [this](const res::tag& file) -> std::optional<std::filesystem::path> {
			const std::optional<res::disk_file> on_disk = m_ports.context.resources().disk_file_of(file);
			return on_disk ? std::optional<std::filesystem::path>{ on_disk->file } : std::nullopt;
		};
		open_shader_problem_file(item, disk_path, m_ports.open_file);
		return;
	}
	// The compiler's and CMake's rows (Build Game, a live reload).
	if (source == "build" || source == "reload") {
		go_to_code_problem(item);
		return;
	}
	if (source == desc_problem_publisher::source) {
		if (const auto target = m_desc.target_of(item)) go_to(*target);
		return;
	}
	if (source == play_preflight_publisher::source) {
		if (const auto target = m_play_preflight.target_of(item)) go_to(*target);
		return;
	}
	if (source == asset_problem_publisher::source) {
		asset_component* assets = m_ports.assets();
		const std::optional<std::string> file = assets ? assets->problem_file(item) : std::nullopt;
		if (!file) {
			return;
		}
		desc_target target;
		target.resource = *file;
		go_to(target);
		return;
	}
	if (source == world_problem_publisher::source) {
		const auto world = m_world.world_of(item);
		if (!world) return;
		desc_target target;
		target.level = m_ports.state.level_tag.string();
		target.world = *world;
		go_to(target);
	}
}

bool edt::problems_component::opens_in_prefab_editor(const res::tag& resource) const
{
	if (dynamic_cast<const prefab_document*>(m_ports.context.documents().find_by_source(resource))) return true;
	// The content of an embedded world may be a world's file, which the Prefab Editor refuses.
	const asset_kind_desc* kind = m_ports.context.asset_kinds().kind_for_open(resource.relative());
	return kind && kind->id == "prefab";
}

void edt::problems_component::go_to_code_problem(const problem& item)
{
	const std::optional<std::filesystem::path> code = m_ports.code_dir ? m_ports.code_dir() : std::nullopt;
	if (!code) return;
	if (const std::string refused = open_code_row(item, *code, m_ports.open_file); !refused.empty()) {
		m_ports.context.dialogs().message(message_level::info, refused);
	}
}

void edt::problems_component::go_to_package_problem(const problem& item)
{
	// A compiler's row names a file on the disk, not a resource.
	if (item.file.find("://") == std::string::npos) {
		go_to_code_problem(item);
		return;
	}
	desc_target target;
	target.resource = item.file;
	const std::string_view pointer = package_pointer(item);
	const res::tag tag{ item.file };
	const bool prefab = item.file.ends_with(".prefab.desc");
	const bool level = !prefab && item.file == m_ports.state.level_tag.string();
	if ((prefab || level) && !pointer.empty()) {
		const std::optional<res::disk_file> on_disk = m_ports.context.resources().disk_file_of(tag);
		std::ifstream in(on_disk ? on_disk->file : std::filesystem::path{}, std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		boost::system::error_code ec;
		const boost::json::value document = boost::json::parse(text, ec);
		if (!ec) {
			const package_node node = package_node_of(document, pointer);
			target.path = node.path;
			if (level && node.world && *node.world < m_ports.state.world_names.size()) {
				target.level = item.file;
				target.world = m_ports.state.world_names[*node.world];
			} else if (level) {
				target.path.clear();
			}
		}
	} else if (!pointer.empty() && m_ports.open_field && m_ports.open_field(tag, std::string(pointer))) {
		return;
	}
	go_to(target);
}

void edt::problems_component::go_to(const desc_target& target)
{
	scene_document& state = m_ports.state;
	if (!target.world.empty()) {
		if (target.level != state.level_tag.string()) {
			egLOG_INFO("editor", "open the level '{}' to go to the node", target.level);
			return;
		}
		if (m_ports.play_active()) {
			egLOG_INFO("editor", "stop Play to go to the node");
			return;
		}
		const auto found = std::ranges::find(state.world_names, target.world);
		const auto index = static_cast<std::size_t>(found - state.world_names.begin());
		if (found == state.world_names.end() || index >= state.world_descs.size()) {
			egLOG_INFO("editor", "the world '{}' is no longer in the level", target.world);
			return;
		}
		// The tail of the path below a prefab instance.
		std::vector<std::uint64_t> inside;
		if (!target.path.empty()) {
			auto address = scene_editor::resolve_node_path(state.world_descs[index].get_root().children, target.path);
			inside = std::move(address.target);
			if (!address.owner || (!inside.empty() && !m_ports.select_node)) {
				egLOG_INFO("editor", "the node of this problem is no longer in the world '{}'", target.world);
				return;
			}
		}
		if (state.active_world_idx != static_cast<int>(index)) {
			m_ports.worlds.select_world(static_cast<int>(index));
			// A world the level set does not build is refused: the selection must not point into an inactive world.
			if (state.active_world_idx != static_cast<int>(index)) {
				egLOG_INFO("editor", "the world '{}' could not be made active", target.world);
				return;
			}
		}
		if (target.path.empty()) return;
		if (!inside.empty()) {
			if (!m_ports.select_node(target.path, inside)) {
				egLOG_INFO("editor", "the node of this problem is no longer in the prefab of its instance in the world '{}'", target.world);
			}
			return;
		}
		selection value;
		value.document = state.id();
		value.world = target.world;
		value.path = target.path;
		m_ports.context.selection().select(std::move(value));
		return;
	}
	if (target.resource.empty()) return;
	const res::tag resource{ target.resource };
	// A world's file has no editor of its own: the node of the level that embeds it is where it is changed.
	if (!opens_in_prefab_editor(resource)) {
		if (const std::optional<desc_target> node = embedding_node(state, resource)) {
			go_to(*node);
			return;
		}
	}
	if (!target.path.empty() && m_ports.open_prefab_node && opens_in_prefab_editor(resource)) {
		m_ports.open_prefab_node(resource, target.path);
		return;
	}
	if (!m_ports.open_asset(resource, true)) {
		m_ports.context.dialogs().message(message_level::info,
			std::format("'{}' cannot be opened: the editor does not edit this file, and no node of the open level embeds it "
				"(it may be embedded inside a prefab)", target.resource));
	}
}
