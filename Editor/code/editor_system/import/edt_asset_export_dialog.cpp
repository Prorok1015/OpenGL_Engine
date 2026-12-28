#include "edt_asset_export_dialog.h"
#include "edt_ui_metrics.h"
#include "edt_model_import_meta.h"
#include "edt_agent_source_rule.h"
#include <snk/editor/edt_job_service.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_free_name.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/common/fs_paths.h>
#include <snk/gui/gui_theme.h>
#include <snk/platform/plt_beneath.h>
#include <imgui.h>
#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

// A folder the overwrite check lists; one with more entries counts as holding every target.
constexpr std::size_t k_max_listed_entries = std::size_t{ 1 } << 16;

// Copies `text` into a fixed ImGui text buffer, truncating it, and always terminates it.
template<std::size_t N>
void copy_to_buffer(char (&dst)[N], std::string_view text)
{
	const std::size_t count = std::min(text.size(), N - 1);
	std::copy_n(text.data(), count, dst);
	dst[count] = '\0';
}

constexpr std::string_view k_prefab_suffix = ".prefab.desc";

// The prefab of the project's own layer as it is now; nullopt when it cannot be read.
std::optional<std::string> prefab_text(const std::filesystem::path& top, const res::tag& prefab)
{
	const std::filesystem::path path = fs_paths::path_from_utf8(std::string(prefab.relative()));
	platform::beneath::read_request request;
	request.root = top;
	request.folder = path.parent_path();
	request.leaf = path.filename();
	request.max_bytes = 64ull * 1024 * 1024;
	std::vector<std::byte> bytes;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, bytes);
	if (read.status != platform::beneath::read_status::ok) return std::nullopt;
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// What a failed export leaves in the project, for the person to keep or delete.
std::string written_before_text(std::vector<res::tag> written)
{
	// The `.resource` files of an asset's parts are not told to a person, only the prefab's.
	std::erase_if(written, [](const res::tag& tag) {
		return tag.view().ends_with(res::asset_meta_suffix) && !tag.view().ends_with(".prefab.desc.resource");
	});
	if (written.empty()) return "\nNo file was written.";
	constexpr std::size_t shown = 8;
	std::string text = std::format("\n{} file(s) were written before and stay in the project:", written.size());
	for (std::size_t i = 0; i < written.size() && i < shown; ++i) {
		text += std::format("\n  {}", written[i].view());
	}
	if (written.size() > shown) text += std::format("\n  ... and {} more (see the log)", written.size() - shown);
	return text;
}

}

edt::asset_export_dialog::asset_export_dialog(asset_exporter& exporter, job_service& jobs,
	res::resource_system& resources, const gui::theme_semantic_colors& colors)
	: m_exporter(exporter)
	, m_colors(colors)
	, m_jobs(jobs)
	, m_resources(resources)
{
}

edt::asset_export_dialog::~asset_export_dialog() = default;

void edt::asset_export_dialog::open(import_result result, res::tag reimport)
{
	m_import = std::move(result);
	++m_import_serial;
	m_is_open = true;
	m_exported_tag = res::tag::null;
	m_exporting = false;
	m_export_error.clear();
	m_reimport = std::move(reimport);
	m_left_over.clear();
	m_left_over_note.clear();
	m_show_report = false;
	m_scan.reset();
	m_made.reset();
	m_scanning = false;
	m_overwrite_ticked = false;
	m_check_key.reset();
	m_typed_key.reset();
	m_checked_once = false;
	m_top_existing.clear();

	if (m_reimport.is_valid()) {
		// The prefab's own name and folder: the files land where the earlier import put them.
		const std::string relative(m_reimport.relative());
		const std::size_t slash = relative.rfind('/');
		std::string file = slash == std::string::npos ? relative : relative.substr(slash + 1);
		if (file.ends_with(k_prefab_suffix)) file.resize(file.size() - k_prefab_suffix.size());
		copy_to_buffer(m_asset_name, file);
		copy_to_buffer(m_target_folder, slash == std::string::npos ? std::string{} : relative.substr(0, slash));
		start_check(m_reimport);
	} else {
		std::string name = m_import.source_path.stem().string();
		copy_to_buffer(m_asset_name, name);
		std::string folder = "assets/" + name;
		copy_to_buffer(m_target_folder, folder);
	}

	m_browse_folder = false;
	m_needs_open = true;
	m_folder_dialog.set_current_path(m_resources.get_resources_path());
	m_folder_dialog.set_select_mode(file_dialog::SELECT_MODE::FOLDERS_ONLY);
	m_folder_dialog.clear_extension_filters();
}

void edt::asset_export_dialog::start_check(const res::tag& prefab_target)
{
	const std::uint64_t serial = ++m_scan_serial;
	m_scan.reset();
	m_made.reset();
	m_overwrite_ticked = false;
	m_scanning = false;
	std::unordered_map<res::tag, res::tag> remap;
	if (!form_problem(remap).empty() && remap.empty()) return;
	start_check_job(serial, std::move(remap), prefab_target);
}

void edt::asset_export_dialog::start_check_job(std::uint64_t serial, std::unordered_map<res::tag, res::tag> remap,
	const res::tag& prefab_target)
{
	m_scanning = true;
	struct checked_files
	{
		std::optional<made_files> made{};
		reimport_scan scan{};
	};
	const std::filesystem::path top = m_resources.get_resources_path();
	m_scan_job = m_jobs.start(ds::lane::io, { "Check " + std::string(prefab_target.view()), "export" }, m_lifetime,
		[exporter = &m_exporter, remap = std::move(remap), top, folder = std::string(m_target_folder),
		 prefab = prefab_target](ds::task_context& ctx) {
			checked_files out;
			// No record of a model import (none, another importer, unreadable): every file there is unknown.
			if (prefab.is_valid()) {
				if (const model_import_record record = read_model_import_record(top, prefab); record.ok()) {
					out.made = record.made;
				}
			}
			out.scan = exporter->scan_reimport(remap, top, folder, out.made, &ctx);
			return out;
		},
		[this, serial, prefab = prefab_target](ds::task_result<checked_files>& result) {
			if (serial != m_scan_serial) return;
			m_scanning = false;
			if (result.ok()) {
				m_made = std::move(result.value->made);
				m_scan = std::move(result.value->scan);
				add_impact(prefab);
			} else {
				m_scan = reimport_scan{};
				m_scan->error = result.error.empty() ? std::string("the files could not be checked") : result.error;
			}
		});
}

void edt::asset_export_dialog::add_impact(const res::tag& prefab)
{
	if (!m_impact_check || !m_scan || m_scan->moved_root_prefab.empty()) return;
	std::vector<res::tag> rewritten;
	for (const reimport_file_check& check : m_scan->files) rewritten.push_back(check.tag);
	m_scan->note += "\n" + m_impact_check(prefab, m_scan->moved_root_prefab, rewritten);
}

void edt::asset_export_dialog::forget_check()
{
	// The tick and the answer go with the key: a new check must be read and ticked again.
	m_check_key.reset();
	++m_scan_serial;
	m_scan.reset();
	m_made.reset();
	m_scanning = false;
	m_overwrite_ticked = false;
	m_top_existing.clear();
}

void edt::asset_export_dialog::set_name_and_folder(std::string_view name, std::string_view folder)
{
	if (m_reimport.is_valid() || m_exporting) return;
	copy_to_buffer(m_asset_name, name);
	copy_to_buffer(m_target_folder, folder);
}

bool edt::asset_export_dialog::check_current() const
{
	if (m_reimport.is_valid()) return true;
	return m_check_key && m_check_key->name == m_asset_name && m_check_key->folder == m_target_folder;
}

void edt::asset_export_dialog::update_check()
{
	if (!m_is_open || m_reimport.is_valid() || m_exporting || m_show_report || check_current()) return;
	const auto now = m_clock ? m_clock() : std::chrono::steady_clock::now();
	const check_key key{ m_asset_name, m_target_folder };
	if (!m_typed_key || !(*m_typed_key == key)) {
		// What was checked is for other files now: its answer and the tick go (#1469).
		m_typed_key = key;
		m_typed_at = now;
		forget_check();
	}
	// The first look, and the one after a failed export, runs at once; a name being typed waits until it rests.
	if (m_checked_once && now - m_typed_at < k_check_settle) return;
	m_checked_once = true;
	m_check_key = key;
	std::unordered_map<res::tag, res::tag> remap;
	if (!form_problem(remap).empty() && remap.empty()) return;
	m_top_existing = top_layer_holders(remap);
	if (m_top_existing.empty()) return;
	const auto root = remap.find(m_import.root_tag);
	const res::tag prefab_target = root == remap.end() ? res::tag{} : root->second;
	start_check_job(m_scan_serial, std::move(remap), prefab_target);
}

std::unordered_set<res::tag> edt::asset_export_dialog::top_layer_holders(
	const std::unordered_map<res::tag, res::tag>& remap) const
{
	// Only a file of the project's own layer is overwritten; one of a lower layer gets a copy above it. The target
	// itself is what counts (its leftover `.resource` or `.bin` alone is held_name_problem's); each folder is listed
	// once, names folded as the asset walk folds them.
	platform::beneath::pinned_root top{ m_resources.get_resources_path() };
	std::unordered_map<std::string, std::optional<std::unordered_set<std::string>>> folders;
	std::unordered_set<res::tag> held;
	for (const auto& [mem_tag, res_tag] : remap) {
		if (!m_resources.exists(res_tag)) continue;
		const std::string_view relative = res_tag.relative();
		const std::size_t slash = relative.rfind('/');
		const std::string folder(slash == std::string_view::npos ? std::string_view{} : relative.substr(0, slash));
		auto listed = folders.find(folder);
		if (listed == folders.end()) {
			const platform::beneath::list_result found = platform::beneath::list_beneath(top,
				fs_paths::path_from_utf8(folder), k_max_listed_entries);
			std::optional<std::unordered_set<std::string>> names;
			if (found.missing || (found.error.empty() && !found.truncated)) {
				names.emplace();
				for (const platform::beneath::listed_entry& entry : found.entries) {
					names->insert(res::asset_name_key(fs_paths::utf8_of(entry.name), true));
				}
			}
			listed = folders.emplace(folder, std::move(names)).first;
		}
		const std::string_view leaf = slash == std::string_view::npos ? relative : relative.substr(slash + 1);
		const auto in_top = [&listed](std::string_view name) {
			return listed->second->contains(res::asset_name_key(name, true));
		};
		// A geometry desc of a lower layer with a .bin (or .bin.new) of the top layer beside it overwrites that file.
		bool binary_in_top = false;
		if (listed->second) {
			if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(res_tag)) {
				const std::string_view binary_relative = binary->relative();
				const std::size_t binary_slash = binary_relative.rfind('/');
				const std::string binary_leaf(binary_slash == std::string_view::npos ? binary_relative
					: binary_relative.substr(binary_slash + 1));
				binary_in_top = in_top(binary_leaf) || in_top(binary_leaf + ".new");
			}
		}
		// A folder that cannot be read whole counts as holding it: the check then says why.
		if (!listed->second || in_top(leaf) || binary_in_top) {
			held.insert(res_tag);
		}
	}
	return held;
}

std::string edt::asset_export_dialog::overwrite_blocker() const
{
	if (m_reimport.is_valid()) return reimport_blocker(m_scanning, m_scan ? &*m_scan : nullptr, m_overwrite_ticked);
	if (!check_current()) return "checking the files...";
	if (m_scanning || m_scan) return reimport_blocker(m_scanning, m_scan ? &*m_scan : nullptr, m_overwrite_ticked);
	return {};
}

bool edt::asset_export_dialog::needs_overwrite_tick() const
{
	if (!m_scan) return false;
	return std::ranges::any_of(m_scan->files, [](const reimport_file_check& file) {
		return file.exists && !file.same_as_new && file.state != edit_state::unchanged;
	});
}

std::string edt::asset_export_dialog::reimport_blocker(bool checking, const reimport_scan* scan, bool ticked)
{
	if (checking || !scan) return "checking the files...";
	if (!scan->error.empty()) return scan->error + ": nothing is overwritten";
	const bool edits = std::ranges::any_of(scan->files, [](const reimport_file_check& file) {
		return file.exists && !file.same_as_new && file.state != edit_state::unchanged;
	});
	if (edits && !ticked) return "tick \"Overwrite the files listed above, losing their edits\" to export";
	return {};
}

std::string edt::asset_export_dialog::held_name_problem(const std::vector<std::filesystem::path>& layers,
	const std::unordered_map<res::tag, res::tag>& remap, const std::function<bool(const res::tag&)>& exists)
{
	// In a fixed order, so the same files give the same text.
	std::vector<res::tag> targets;
	targets.reserve(remap.size());
	for (const auto& entry : remap) targets.push_back(entry.second);
	std::ranges::sort(targets, [](const res::tag& a, const res::tag& b) { return a.view() < b.view(); });
	for (const res::tag& target : targets) {
		if (exists && exists(target)) continue;
		const std::optional<res::name_refusal> taken = res::name_taken(layers, target.relative());
		if (!taken) continue;
		if (!taken->error.empty()) {
			return std::format("'{}' cannot be checked: {}", target.view(), without_paths(taken->error, layers, {}));
		}
		const std::string held = fs_paths::utf8_of(taken->existing.filename());
		if (taken->meta_left) {
			return std::format("'{}' was the name of a deleted asset: its '{}' is still there and would give the new "
				"file that asset's ID; remove or rename it, or choose another name or folder", target.view(), held);
		}
		return std::format("'{}' is held by '{}' in a layer of res://: remove or rename it, or choose another name or "
			"folder", target.view(), held);
	}
	return {};
}

std::string edt::asset_export_dialog::form_problem(std::unordered_map<res::tag, res::tag>& remap) const
{
	const std::string asset_name(m_asset_name);
	const std::string target_folder(m_target_folder);
	// build_remap asserts on a path holding "://", so the name and the folder are checked before it runs.
	std::string problem = asset_exporter::asset_name_problem(asset_name);
	if (problem.empty()) problem = asset_exporter::folder_problem(target_folder);
	if (!problem.empty()) return problem;
	remap = m_exporter.build_remap(m_import, asset_name, target_folder);
	problem = asset_exporter::destination_problem(remap, asset_name, target_folder);
	if (problem.empty() && m_reimport.is_valid()) {
		const auto root = remap.find(m_import.root_tag);
		if (root == remap.end() || root->second != m_reimport) {
			problem = std::format("the model's prefab would be written as {}, not over {}",
				root == remap.end() ? std::string("nothing") : std::string(root->second.view()), m_reimport.view());
		}
	}
	if (problem.empty() && !m_reimport.is_valid()) {
		const auto now = m_clock ? m_clock() : std::chrono::steady_clock::now();
		const bool same = m_held_name && m_held_name->name == asset_name && m_held_name->folder == target_folder
			&& m_held_name->import_serial == m_import_serial
			&& (m_held_name->problem.empty() || now - m_held_name->checked_at < k_held_name_recheck);
		if (!same) {
			m_held_name = held_name_check{ asset_name, target_folder, m_import_serial,
				held_name_problem(m_resources.get_resource_layers(), remap,
					[this](const res::tag& tag) { return m_resources.exists(tag); }), now };
		}
		problem = m_held_name->problem;
	}
	if (problem.empty() && m_open_with_unsaved_changes) {
		for (const auto& [mem_tag, res_tag] : remap) {
			if (!m_resources.exists(res_tag)) continue;
			if (std::string why = m_open_with_unsaved_changes(res_tag); !why.empty()) {
				problem = std::move(why);
				break;
			}
		}
	}
	return problem;
}

std::string edt::asset_export_dialog::export_blocker() const
{
	std::unordered_map<res::tag, res::tag> remap;
	std::string problem = form_problem(remap);
	if (problem.empty()) problem = overwrite_blocker();
	return problem;
}

bool edt::asset_export_dialog::render()
{
	if (!m_is_open)
		return false;

	update_check();

	if (m_needs_open) {
		ImGui::OpenPopup("Export to Project##edt_export");
		m_needs_open = false;
	}

	// Handle folder browser sub-dialog
	if (m_browse_folder) {
		bool folder_open = true;
		if (m_folder_dialog.show("Select Target Folder", &folder_open, m_colors)) {
			auto selected = m_folder_dialog.get_selected_path();
			auto base = m_resources.get_resources_path();
			auto rel = selected.lexically_relative(base);
			// A folder outside res:// keeps its own path, so the form names the problem instead of exporting somewhere else.
			// The root of res:// itself is the empty folder.
			copy_to_buffer(m_target_folder, rel == "." ? std::string{} : fs_paths::generic_utf8_of(rel.empty() ? selected : rel));
			m_browse_folder = false;
			m_needs_open = true; // re-open the export popup (ImGui closed it while folder dialog was active)
		}
		if (!folder_open) {
			m_browse_folder = false;
			m_needs_open = true;
		}
		return true;
	}

	// A check whose job was dropped unrun leaves nothing to wait for.
	if (m_scanning && !m_jobs.is_running(m_scan_job)) {
		m_scanning = false;
		m_scan = reimport_scan{};
		m_scan->error = "the files could not be checked";
	}

	bool is_open = true;

	ImGui::SetNextWindowSize(ImVec2(em(500.f), em(400.f)), ImGuiCond_FirstUseEver);
	if (ImGui::BeginPopupModal("Export to Project##edt_export", nullptr, ImGuiWindowFlags_None))
	{
		if (m_show_report)
			render_reimport_report();
		else if (m_exporting)
			render_export_progress();
		else
			render_export_form();

		ImGui::EndPopup();
	} else {
		// Popup was closed externally (only if not exporting)
		if (!m_exporting) {
			m_is_open = false;
			is_open = false;
		}
	}

	return is_open;
}

void edt::asset_export_dialog::render_export_form()
{
	const bool reimport = m_reimport.is_valid();
	if (reimport) {
		const std::string target(m_reimport.view());
		ImGui::Text("Re-import %s", target.c_str());
		ImGui::TextDisabled("Asset name: %s", m_asset_name);
		ImGui::TextDisabled("Target folder: %s", m_target_folder);
	} else {
		ImGui::Text("Asset name:");
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputText("##asset_name", m_asset_name, sizeof(m_asset_name));

		ImGui::Spacing();

		ImGui::Text("Target folder (relative to res://):");
		const ImGuiStyle& style = ImGui::GetStyle();
		float browse_w = ImGui::CalcTextSize("Browse...").x + style.FramePadding.x * 2.f + style.ItemSpacing.x;
		ImGui::SetNextItemWidth(-browse_w);
		ImGui::InputText("##target_folder", m_target_folder, sizeof(m_target_folder));
		ImGui::SameLine();
		if (ImGui::Button("Browse...")) {
			m_browse_folder = true;
		}
	}

	const std::string target_folder(m_target_folder);
	const ImVec4 error_color = m_colors.error;

	std::unordered_map<res::tag, res::tag> remap;
	const std::string problem = form_problem(remap);
	const std::string hold = problem.empty() ? overwrite_blocker() : std::string{};
	if (!problem.empty()) {
		ImGui::PushStyleColor(ImGuiCol_Text, error_color);
		ImGui::TextWrapped("%s", problem.c_str());
		ImGui::PopStyleColor();
	} else if (target_folder.empty()) {
		ImGui::TextDisabled("Empty: the root of res://");
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	const bool scanned = m_scan && !m_scanning;
	const bool tick = scanned && m_scan->error.empty() && needs_overwrite_tick();
	if (scanned && !m_scan->note.empty()) {
		// The list of files an import breaks can be long: it scrolls instead of pushing the buttons away.
		ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(FLT_MAX, em(140.f)));
		if (ImGui::BeginChild("##reimport_note", ImVec2(0.f, 0.f), ImGuiChildFlags_AutoResizeY)) {
			ImGui::PushStyleColor(ImGuiCol_Text, m_colors.warning);
			ImGui::TextWrapped("%s", m_scan->note.c_str());
			ImGui::PopStyleColor();
		}
		ImGui::EndChild();
	}
	if (problem.empty()) {
		ImGui::Text("%s", reimport || !m_top_existing.empty()
			? "Files to be written ([overwrite] keeps its .resource and ID):" : "Files to be created:");
		float buttons_height =
			ImGui::GetFrameHeightWithSpacing() * (tick ? 3.f : 2.f) + ImGui::GetStyle().ItemSpacing.y * 3.f;
		if (!m_export_error.empty()) {
			const auto lines = 1 + std::ranges::count(m_export_error, '\n');
			buttons_height += ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(lines + 1);
		}
		if (!hold.empty()) buttons_height += ImGui::GetTextLineHeightWithSpacing();
		float available = ImGui::GetContentRegionAvail().y - buttons_height;
		ImGui::BeginChild("##file_list", ImVec2(0.f, std::max(available, em(80.f))),
			ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
		std::unordered_map<res::tag, const reimport_file_check*> checks;
		if (scanned) {
			for (const reimport_file_check& check : m_scan->files) checks.emplace(check.tag, &check);
		}
		for (const auto& [mem_tag, res_tag] : remap) {
			const std::string rel(res_tag.relative());
			const auto check = checks.find(res_tag);
			const bool exists = check != checks.end() ? check->second->exists
				: reimport ? m_resources.exists(res_tag) : m_top_existing.contains(res_tag);
			if (!exists) {
				ImGui::Text("%s", rel.c_str());
				continue;
			}
			// What the disk holds already is not overwritten in any way that matters.
			if (check != checks.end() && check->second->same_as_new) continue;
			ImGui::TextColored(m_colors.warning, "%s [overwrite]", rel.c_str());
			if (check == checks.end()) continue;
			if (check->second->state == edit_state::changed) {
				ImGui::TextColored(m_colors.warning, "    %s", "changed after import: edits will be lost");
			} else if (check->second->state == edit_state::unknown) {
				ImGui::TextColored(m_colors.warning, "    %s", "may hold edits made after import: they will be lost");
			}
		}
		ImGui::EndChild();
		if (tick) ImGui::Checkbox("Overwrite the files listed above, losing their edits", &m_overwrite_ticked);
		if (!hold.empty()) ImGui::TextDisabled("%s", hold.c_str());
	}

	if (!m_export_error.empty()) {
		ImGui::PushStyleColor(ImGuiCol_Text, error_color);
		ImGui::TextWrapped("Export failed: %s", m_export_error.c_str());
		ImGui::PopStyleColor();
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	const float bw = em(110.f);
	const float avail = ImGui::GetContentRegionAvail().x;
	ImGui::SetCursorPosX((avail - bw * 2.f - ImGui::GetStyle().ItemSpacing.x) * 0.5f);

	const bool can_export = problem.empty() && hold.empty();

	if (!can_export) ImGui::BeginDisabled();
	if (ImGui::Button("Export", { bw, 0.f })) {
		start_export();
	}
	if (!can_export) ImGui::EndDisabled();

	ImGui::SameLine();

	if (ImGui::Button("Cancel", { bw, 0.f }) ||
		(ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
		 ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
		m_is_open = false;
		ImGui::CloseCurrentPopup();
	}
}

bool edt::asset_export_dialog::start_export()
{
	if (!m_is_open || m_exporting || m_show_report) return false;
	std::unordered_map<res::tag, res::tag> remap;
	if (!form_problem(remap).empty()) return false;
	const bool reimport = m_reimport.is_valid();
	update_check();
	if (!overwrite_blocker().empty()) return false;
	// Over files the check looked at (#1469), the export runs as a re-import does: each is hashed again before it
	// is overwritten, and once writing began it runs to its end.
	m_finish_once = reimport || (m_scan && std::ranges::any_of(m_scan->files,
		[](const reimport_file_check& file) { return file.exists; }));
	const bool finish_once = m_finish_once;

	m_export_progress = std::make_shared<export_progress>();
	m_exporting = true;
	m_export_done = false;
	m_export_error.clear();

	// Capture by value for the background thread
	auto import_copy = m_import;
	auto progress_ptr = m_export_progress;
	auto* exporter_ptr = &m_exporter;
	m_written = std::make_shared<std::vector<res::tag>>();
	auto written = m_written;
	m_left_over_result = std::make_shared<no_longer_made_list>();
	auto left_over = m_left_over_result;
	m_job_returned = std::make_shared<std::atomic<int>>(0);
	auto returned = m_job_returned;
	const std::filesystem::path top = m_resources.get_resources_path();
	const res::tag reimport_target = m_reimport;
	const std::string target_folder(m_target_folder);
	// What the check saw: a file that is something else by the time it would be overwritten stops the export.
	std::optional<std::unordered_map<res::tag, std::string>> seen;
	if (m_scan) seen = m_scan->seen;
	const std::optional<made_files> made = m_made;
	paths_of_guid_fn paths_of_guid = m_guid_paths ? m_guid_paths() : paths_of_guid_fn{};
	// What no check showed the person is created in the top layer, never written over (#1505): a file there by then
	// refuses the export; a target only a lower layer has gets its copy above it.
	std::unordered_set<res::tag> create_only;
	for (const auto& [mem_tag, res_tag] : remap) {
		std::vector<res::tag> files{ res_tag };
		const bool geometry = res_tag.view().ends_with(".geom.desc");
		if (geometry) {
			if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(res_tag)) files.push_back(*binary);
		}
		const bool shown = seen && std::ranges::any_of(files, [&seen](const res::tag& file) {
			const auto was = seen->find(file);
			return was != seen->end() && !was->second.empty();
		});
		if (shown) continue;
		create_only.insert(files.begin(), files.end());
	}

	// io lane: the work is writing files to the project; the exporter reports through export_progress.
	// wait_for_writes: a write the resource system refuses ends the export with its reason instead of a "successful"
	// one.
	m_export_job = m_jobs.start(ds::lane::io, { "Export " + std::string(m_asset_name), "export" }, m_lifetime,
		[exporter_ptr, import_copy = std::move(import_copy), remap = std::move(remap), progress_ptr, written,
		 left_over, returned, top, reimport_target, target_folder, seen = std::move(seen),
		 made, paths_of_guid = std::move(paths_of_guid), finish_once,
		 create_only = std::move(create_only)](ds::task_context& ctx) {
			ctx.throw_if_stopped();
			// The prefab as the earlier import left it, read before it is overwritten.
			const std::optional<std::string> before =
				reimport_target.is_valid() ? prefab_text(top, reimport_target) : std::nullopt;
			// An overwrite heeds a stop only until it begins writing: exit waits for the rest.
			const bool done = exporter_ptr->export_to_project(import_copy, remap, progress_ptr.get(), &ctx,
				written.get(), true, {}, {}, true, seen ? &*seen : nullptr, finish_once, {}, paths_of_guid,
				&create_only);
			if (done && reimport_target.is_valid()) {
				*left_over = asset_exporter::no_longer_made(made, before, target_folder, remap);
			}
			returned->store(done ? 1 : 2);
			return done;
		},
		[this](ds::task_result<bool>& result) {
			if (!result.ok()) {
				finish_export(result.error.empty() ? std::string("the export stopped (see the log)") : result.error,
					false);
			} else {
				finish_export({}, *result.value);
			}
		});
	if (finish_once) {
		// Also against job.cancel from the job list: once writing, the overwrite runs to its end.
		m_jobs.set_cancel_veto(m_export_job, cancel_veto(progress_ptr));
	}
	return true;
}

std::function<std::optional<std::string>(bool)> edt::asset_export_dialog::cancel_veto(
	std::shared_ptr<export_progress> progress)
{
	return [progress = std::move(progress)](bool) -> std::optional<std::string> {
		if (may_cancel_export(true, progress->writing.load())) return std::nullopt;
		return std::string("the export has begun overwriting files: it runs to its end");
	};
}

void edt::asset_export_dialog::announce_written() const
{
	if (!m_written) return;
	for (const res::tag& tag : *m_written) m_resources.signal_changed(tag);
}

void edt::asset_export_dialog::finish_export(const std::string& job_error, bool returned)
{
	const std::shared_ptr<std::vector<res::tag>> written = m_written;
	const std::shared_ptr<no_longer_made_list> left_over = m_left_over_result;
	announce_written();
	// What the export wrote may hold a name now.
	++m_import_serial;
	if (!job_error.empty()) {
		m_export_error = job_error;
	} else if (!returned || !m_export_progress || !m_export_progress->success.load()) {
		m_export_error = m_export_progress && !m_export_progress->error.empty()
			? m_export_progress->error : std::string("a file could not be written (see the log)");
	} else if (!m_export_progress->skipped.empty()) {
		m_exported_tag = m_export_progress->exported_tag;
		std::string missing;
		for (const res::tag& tag : m_export_progress->skipped) missing += std::format("\n  {}", tag.view());
		egLOG_WARN("edt/export", "Exported {} without {} file(s) the model refers to but the import did not "
			"find:{}", m_exported_tag.view(), m_export_progress->skipped.size(), missing);
	} else {
		m_exported_tag = m_export_progress->exported_tag;
		egLOG("edt/export", "Export successful: {}", m_exported_tag.view());
	}
	if (m_export_error.empty() && m_reimport.is_valid()) {
		for (const res::tag& tag : left_over->tags) {
			if (m_resources.exists(tag)) m_left_over.push_back(tag);
		}
		m_left_over_note = left_over->note;
		std::string listed;
		for (const res::tag& tag : m_left_over) listed += std::format("\n  {}", tag.view());
		if (!m_left_over.empty()) {
			egLOG_WARN("edt/export", "Re-imported {}; no longer made by the model, they stay in the "
				"project:{}", m_reimport.view(), listed);
		}
		if (!m_left_over_note.empty()) {
			egLOG_WARN("edt/export", "Re-imported {}; {}", m_reimport.view(), m_left_over_note);
		}
		m_show_report = !m_left_over.empty() || !m_left_over_note.empty();
	}
	if (!m_export_error.empty()) {
		// Not taken back: a written file may have replaced one the project had, which is gone by now.
		m_export_error += written_before_text(*written);
		egLOG_ERROR("edt/export", "Export failed: {}", m_export_error);
		// What is on the disk now is what the next attempt must be checked against, at the next look: the settle
		// time is for a name being typed, not for files an export just changed.
		if (m_reimport.is_valid()) start_check(m_reimport);
		else {
			forget_check();
			m_checked_once = false;
		}
	}
	m_export_done = true;
}

void edt::asset_export_dialog::export_stopped()
{
	m_export_done = true;
	++m_import_serial;
	if (!m_finish_once) {
		announce_written();
		egLOG("edt/export", "Export cancelled");
		return;
	}
	// The job is no longer running: what it wrote is all it will write. A cancel taken before it began writing may
	// still have met work that ran to its end: that outcome is reported as any other.
	if (const int returned = m_job_returned ? m_job_returned->load() : 0; returned != 0) {
		finish_export({}, returned == 1);
		return;
	}
	m_export_error = m_reimport.is_valid() ? "The re-import was cancelled part way"
		: "The export was cancelled part way";
	announce_written();
	m_export_error += written_before_text(m_written ? *m_written : std::vector<res::tag>{});
	egLOG_ERROR("edt/export", "{}", m_export_error);
	// As after a failed export: the files are checked again at the next look.
	if (m_reimport.is_valid()) start_check(m_reimport);
	else {
		forget_check();
		m_checked_once = false;
	}
}

void edt::asset_export_dialog::render_export_progress()
{
	int done = m_export_progress->done.load();
	int total = m_export_progress->total.load();

	ImGui::Text("Exporting assets...");
	ImGui::Spacing();

	float fraction = (total > 0) ? static_cast<float>(done) / static_cast<float>(total) : 0.f;
	char overlay[64];
	snprintf(overlay, sizeof(overlay), "%d / %d", done, total);
	ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 0.f), overlay);

	ImGui::Spacing();

	// The job was cancelled and its result discarded: nothing more will arrive.
	if (!m_export_done && !m_jobs.is_running(m_export_job))
		export_stopped();

	const bool may_cancel = !m_export_done && may_cancel_export(m_finish_once, m_export_progress->writing.load());
	if (!may_cancel) ImGui::BeginDisabled();
	const bool cancel = ImGui::Button("Cancel", { em(110.f), 0.f });
	if (!may_cancel) ImGui::EndDisabled();
	if (may_cancel && (cancel || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
		ImGui::IsKeyPressed(ImGuiKey_Escape, false)))) {
		// An overwrite waits for its job to stop, then reports what it wrote.
		if (m_jobs.cancel(m_export_job) && !m_finish_once) {
			egLOG("edt/export", "Export cancelled");
			m_export_done = true;
		}
	}

	if (m_export_done) {
		m_exporting = false;
		m_export_progress.reset();
		// A failed export goes back to the form with the reason; the files it wrote before stay (see export_to_project).
		if (m_export_error.empty() && !m_show_report) {
			m_is_open = false;
			ImGui::CloseCurrentPopup();
		}
	}
}

void edt::asset_export_dialog::render_reimport_report()
{
	const std::string target(m_reimport.view());
	ImGui::Text("Re-imported %s.", target.c_str());
	if (!m_left_over_note.empty()) ImGui::TextColored(m_colors.warning, "%s", m_left_over_note.c_str());
	if (!m_left_over.empty()) ImGui::TextWrapped("%s", "No longer made by the model; they stay in the project:");
	const float list_height = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.f,
		em(80.f));
	ImGui::BeginChild("##no_longer_made", ImVec2(0.f, list_height), ImGuiChildFlags_Borders,
		ImGuiWindowFlags_HorizontalScrollbar);
	for (const res::tag& tag : m_left_over) {
		const std::string text(tag.view());
		ImGui::TextUnformatted(text.c_str());
	}
	ImGui::EndChild();
	const bool escape = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
		&& ImGui::IsKeyPressed(ImGuiKey_Escape, false);
	if (ImGui::Button("Close", { em(110.f), 0.f }) || escape) {
		m_show_report = false;
		m_is_open = false;
		ImGui::CloseCurrentPopup();
	}
}
