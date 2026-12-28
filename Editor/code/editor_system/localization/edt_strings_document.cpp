#include "edt_strings_document.h"
#include "edt_strings_autosave.h"
#include "edt_strings_exchange_commands.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/platform/plt_beneath.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <map>
#include <utility>

namespace
{
	constexpr std::array<std::string_view, loc::k_plural_forms> k_form_names{ "one", "few", "many", "other" };
	constexpr std::size_t k_other = static_cast<std::size_t>(loc::plural_form::other);

	// Whole: the file written from these is the one place a person reads them in full.
	std::string described(const edt::edited_string& edit)
	{
		std::string entry = std::format("{} in {}:", text_escape::escaped_text(edit.key, edt::k_max_strings_autosave), edit.file.string());
		if (!edit.now) entry += "\n(removed)";
		else if (!edit.now->plural) entry += "\n" + edit.now->forms[k_other].value_or(std::string{});
		else {
			for (std::size_t form = 0; form < loc::k_plural_forms; ++form) {
				if (edit.now->forms[form]) entry += std::format("\n[{}] {}", k_form_names[form], *edit.now->forms[form]);
			}
		}
		return entry;
	}
}

edt::strings_document::strings_document(ports from)
	: m_ports(std::move(from))
	, m_manifest(std::string(loc::k_manifest))
{
}

edt::strings_document::~strings_document()
{
	unwatch();
}

std::string edt::strings_document::reload()
{
	strings_exchange::project_tables project;
	std::vector<res::tag> read_only;
	std::string manifest = manifest_text();
	if (std::string why = read_project(project, read_only); !why.empty()) {
		return why;
	}
	m_manifest_read = std::move(manifest);
	unwatch();
	m_typed.reset();
	m_left_out.clear();
	m_model.load(std::move(project), std::move(read_only));
	watch();
	m_disk_changed = false;
	m_manifest_changed = false;
	m_manifest_stale = false;
	m_conflicted = false;
	m_reload_error.clear();
	changed();
	return {};
}

std::string edt::strings_document::manifest_text() const
{
	const desc_file_read read = read_desc_file(m_ports.resources, m_ports.descs, m_ports.layout(), m_manifest);
	return std::string(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
}

std::string edt::strings_document::read_project(strings_exchange::project_tables& project, std::vector<res::tag>& read_only)
{
	// The watcher tells of a change made outside some time after it.
	if (manifest_text() != m_manifest_read) m_ports.resources.signal_changed(m_manifest);
	return load_project_tables(m_ports.resources, m_ports.descs, m_ports.layout(), project, read_only);
}

void edt::strings_document::leave_out(const edited_string& edit)
{
	const bool kept = std::ranges::any_of(m_left_out, [&](const edited_string& each) {
		return each.file == edit.file && each.key == edit.key && each.was == edit.was && each.now == edit.now;
	});
	if (!kept) m_left_out.push_back(edit);
}

void edt::strings_document::watch()
{
	m_watched = m_model.files();
	for (const res::tag& file : m_watched) {
		m_ports.resources.watch(file, this, [this](const res::tag&) { m_disk_changed = true; });
	}
	m_ports.resources.watch(m_manifest, this, [this](const res::tag&) { m_manifest_changed = true; });
	m_watched.push_back(m_manifest);
}

void edt::strings_document::unwatch()
{
	for (const res::tag& file : m_watched) m_ports.resources.unwatch(file, this);
	m_watched.clear();
}

bool edt::strings_document::differs_from_disk() const
{
	const desc_file_layout layout = m_ports.layout();
	return std::ranges::any_of(m_model.files(), [&](const res::tag& file) {
		const desc_file_read read = read_desc_file(m_ports.resources, m_ports.descs, layout, file);
		const std::string* known = m_model.file_text(file);
		return known && *known != std::string_view(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
	});
}

void edt::strings_document::tick()
{
	const bool manifest = std::exchange(m_manifest_changed, false);
	// A save of its own is told too: only what differs from what was read or written counts.
	const bool differs = std::exchange(m_disk_changed, false) && differs_from_disk();
	// A reading would take a redo away: with one, the banner's button decides.
	const bool nothing_to_lose = !is_dirty() && m_model.redo_label().empty();
	// Undone to clean under the banner: the files are read again, once; a failed reading waits for the next change on disk.
	if (!differs && !manifest && !(m_conflicted && nothing_to_lose && m_reload_error.empty())) return;
	// Before the field closes for the banner: what it holds is an edit that can be undone.
	flush();
	m_manifest_stale = m_manifest_stale || manifest;
	if (!is_dirty() && m_model.redo_label().empty()) {
		read_again();
		return;
	}
	m_reload_error.clear();
	m_conflicted = true;
	changed();
}

void edt::strings_document::read_again()
{
	m_reload_error = reload();
	if (!m_reload_error.empty()) egLOG_WARN("editor", "the string tables were not read again: {}", m_reload_error);
}

void edt::strings_document::type(std::string_view language, const std::string& key, std::size_t form, const std::string& text)
{
	if (m_typed && (m_typed->language != language || m_typed->key != key || m_typed->form != form)) flush();
	m_typed = typed_cell{ std::string(language), key, form, text };
	// Typing is an edit of the document: what follows its generation (the autosave) sees it. No string reads otherwise yet.
	++m_generation;
	if (m_events) m_events->document_changed.emit(id(), m_generation);
}

void edt::strings_document::drop_typed()
{
	if (std::exchange(m_typed, std::nullopt)) changed();
}

bool edt::strings_document::typed_differs() const
{
	return m_typed && m_model.value(m_typed->language, m_typed->key, m_typed->form).value_or(std::string{}) != m_typed->text;
}

std::string edt::strings_document::flush()
{
	const bool differs = typed_differs();
	const std::optional<typed_cell> typed = std::exchange(m_typed, std::nullopt);
	return differs ? set(typed->language, typed->key, typed->form, typed->text) : std::string{};
}

edt::autosave_snapshot edt::strings_document::autosave_capture() const
{
	std::vector<edited_string> edits = m_model.unsaved();
	if (m_typed) {
		if (const std::optional<edited_string> typed = m_model.preview(m_typed->language, m_typed->key, m_typed->form, m_typed->text)) {
			std::map<std::pair<std::string, std::string>, std::size_t> at;
			for (std::size_t i = 0; i < edits.size(); ++i) at.emplace(std::pair{ edits[i].file.string(), edits[i].key }, i);
			const auto found = at.find({ typed->file.string(), typed->key });
			if (found == at.end()) edits.push_back(*typed);
			else edits[found->second].now = typed->now;
		}
	}
	std::erase_if(edits, [](const edited_string& each) { return each.was == each.now; });
	// Beside the edits of the same keys, never in their place: these texts are nowhere else.
	edits.insert(edits.end(), m_left_out.begin(), m_left_out.end());

	autosave_snapshot out;
	out.bytes = write_strings_autosave(edits);
	if (out.bytes.size() > k_max_strings_autosave) {
		out.bytes.clear();
		out.error = "the unsaved strings are larger than an autosave takes";
	}
	return out;
}

edt::strings_document::restored edt::strings_document::restore(std::span<const std::byte> bytes)
{
	restored out;
	read_strings_autosave_result read = read_strings_autosave(bytes);
	if (!read.error.empty()) {
		out.error = std::move(read.error);
		return out;
	}
	flush();
	const std::vector<edited_string> refused = m_model.restore(read.edits, "recovered edits");
	for (const edited_string& edit : refused) {
		out.left_out.push_back(described(edit));
		leave_out(edit);
	}
	if (!refused.empty() && !m_model.dirty()) {
		out.error = "nothing of it goes into the tables as they are now";
		return out;
	}
	changed();
	autosave_snapshot now = autosave_capture();
	// An empty record in the place of the old one would be the loss of both: the old one stays.
	if (!now.error.empty()) out.error = std::move(now.error);
	else out.content = std::move(now.bytes);
	return out;
}

bool edt::strings_document::has_unsaved(const res::tag& file) const
{
	return m_model.dirty(file) || (typed_differs() && m_model.file_of(m_typed->language, m_typed->key) == file);
}

std::string edt::strings_document::read_only_reason(std::string_view language, const std::string& key) const
{
	std::string why = m_model.read_only_reason(language, key);
	if (!why.empty() || !m_ports.edited_elsewhere) return why;
	const res::tag file = m_model.file_of(language, key);
	if (m_ports.edited_elsewhere(file)) why = std::format("{} has unsaved changes in another window", file.string());
	return why;
}

std::string edt::strings_document::set(std::string_view language, const std::string& key, std::size_t form, const std::string& text)
{
	std::string why = m_model.set(language, key, form, text);
	if (why.empty()) changed();
	return why;
}

std::string edt::strings_document::add_key(const std::string& key, const std::string& base_text, bool plural,
	const res::tag& table)
{
	flush();
	std::string why = m_model.add_key(key, base_text, plural, table);
	if (why.empty()) changed();
	return why;
}

bool edt::strings_document::undo()
{
	flush();
	if (!m_model.undo()) return false;
	changed();
	return true;
}

bool edt::strings_document::redo()
{
	flush();
	if (!m_model.redo()) return false;
	changed();
	return true;
}

std::optional<edt::history_entry> edt::strings_document::next_undo_entry() const
{
	const std::string label = typed_differs() ? std::format("{} ({})", m_typed->key, m_typed->language) : m_model.undo_label();
	return label.empty() ? std::nullopt : std::optional<history_entry>{ { label, cmd::origin::ui() } };
}

std::optional<edt::history_entry> edt::strings_document::next_redo_entry() const
{
	const std::string label = m_model.redo_label();
	return label.empty() ? std::nullopt : std::optional<history_entry>{ { label, cmd::origin::ui() } };
}

void edt::strings_document::changed()
{
	++m_revision;
	++m_generation;
	if (m_events) m_events->document_changed.emit(id(), m_generation);
}

edt::strings_document::merged edt::strings_document::keep_edits(const std::optional<answer>& answered,
	const left_out_writer& write_left_out)
{
	if (std::string why = flush(); !why.empty()) return { std::move(why) };
	strings_exchange::project_tables project;
	std::vector<res::tag> read_only;
	std::string manifest = manifest_text();
	if (std::string why = read_project(project, read_only); !why.empty()) return { std::move(why) };
	// A table gone from disk (another branch checked out) is taken as last read: a save makes it again.
	for (strings_exchange::table_file& table : project.tables) {
		const std::string* known = m_model.file_text(table.file);
		if (!known || m_ports.resources.exists(table.file)) continue;
		table.text = *known;
		table.error.clear();
		std::erase(read_only, table.file);
	}
	strings_model fresh;
	fresh.load(std::move(project), std::move(read_only));

	merged out;
	std::vector<edited_string> take;
	std::vector<edited_string> lost;
	std::vector<clash> clashes;
	for (edited_string edit : m_model.unsaved()) {
		if (!fresh.can_take(edit.file, edit.key) || fresh.language_of(edit.file) != m_model.language_of(edit.file)) {
			lost.push_back(std::move(edit));
			continue;
		}
		const std::optional<loc::string_entry> disk = fresh.entry_in(edit.file, edit.key);
		if (disk != edit.was && disk != edit.now) {
			clashes.push_back({ edit.file, edit.key, edit.now, disk });
			if (!answered || !answered->mine_wins) continue;
			edit.was = disk;
		}
		take.push_back(std::move(edit));
	}
	if (!clashes.empty() && (!answered || answered->asked != clashes)) {
		out.clashes = std::move(clashes);
		return out;
	}
	if (!lost.empty()) {
		std::vector<std::string> texts;
		for (const edited_string& edit : lost) texts.push_back(described(edit));
		out.left_out_file = write_left_out(texts);
		if (out.left_out_file.empty()) return { "the edits no table takes now could not be written beside the project: nothing is changed" };
	}
	if (!fresh.restore(take, "kept edits").empty()) return { "the edits could not be put on the tables as they are now" };

	unwatch();
	m_model = std::move(fresh);
	watch();
	for (const edited_string& edit : lost) leave_out(edit);
	m_manifest_read = std::move(manifest);
	m_disk_changed = false;
	m_manifest_changed = false;
	m_manifest_stale = false;
	m_conflicted = false;
	m_reload_error.clear();
	changed();
	return out;
}

bool edt::strings_document::remove_table(const res::tag& file)
{
	const std::filesystem::path relative = fs_paths::path_from_utf8(file.relative());
	platform::beneath::pinned_root root{ m_ports.layout().top_layer() };
	if (!platform::beneath::remove_beneath(root, relative.parent_path(), relative.filename(), true).empty()) return false;
	m_ports.resources.signal_changed(file);
	return true;
}

edt::save_result edt::strings_document::write()
{
	if (const std::string why = flush(); !why.empty()) return save_result::failure(why);
	const desc_file_layout layout = m_ports.layout();
	if (layout.write_blocker) {
		if (const std::optional<std::string> why = layout.write_blocker()) return save_result::failure(*why);
	}
	strings_model::save_plan plan = m_model.changes();
	if (!plan.error.empty()) return save_result::failure(plan.error);
	if (plan.files.empty()) return save_result::ok();

	strings_exchange::project_tables project;
	std::vector<res::tag> read_only;
	const std::string unread = read_project(project, read_only);
	for (const strings_exchange::changed_table& file : plan.files) {
		const bool named = unread.empty() && std::ranges::any_of(project.tables, [&](const strings_exchange::table_file& table) {
			return table.file == file.file && table.language == m_model.language_of(file.file);
		});
		if (named) continue;
		m_conflicted = true;
		changed();
		return save_result::failure(unread.empty()
			? std::format("the manifest no longer names {}: press Reload or Keep my edits", file.file.string()) : unread);
	}

	for (strings_exchange::changed_table& file : plan.files) {
		if (m_ports.edited_elsewhere && m_ports.edited_elsewhere(file.file)) {
			return save_result::failure(std::format("{} is open with unsaved changes in another window: save or discard them first",
				file.file.string()));
		}
		// A file that is gone is made again; a save that fails later takes it away.
		if (!m_ports.resources.exists(file.file)) {
			file.previous.clear();
			continue;
		}
		const desc_file_read read = read_desc_file(m_ports.resources, m_ports.descs, layout, file.file);
		if (!read.error.empty()) return save_result::failure(read.error);
		std::string current(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
		if (current != file.previous) {
			m_conflicted = true;
			changed();
			return save_result::failure(std::format("{} changed on disk: press Reload or Keep my edits", file.file.string()));
		}
		file.previous = std::move(current);
	}
	const std::string failed = strings_exchange::write_tables(plan.files, [this](const res::tag& file, const std::string& text) {
		if (text.empty()) return remove_table(file);
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		if (!m_ports.resources.store_sync(file, std::vector<std::byte>(data, data + text.size()))) return false;
		m_ports.resources.signal_changed(file);
		return true;
	});
	if (!failed.empty()) return save_result::failure(failed);
	m_model.mark_saved(plan.files);
	m_left_out.clear();
	m_conflicted = false;
	changed();
	if (m_manifest_stale) read_again();
	return save_result::ok();
}
