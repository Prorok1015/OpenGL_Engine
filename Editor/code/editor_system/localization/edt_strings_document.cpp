#include "edt_strings_document.h"
#include "edt_strings_exchange_commands.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <utility>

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
	if (std::string why = load_project_tables(m_ports.resources, m_ports.descs, m_ports.layout(), project, read_only); !why.empty()) {
		return why;
	}
	unwatch();
	m_typed.reset();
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
	++m_generation;
	if (m_events) m_events->document_changed.emit(id(), m_generation);
}

edt::save_result edt::strings_document::write(bool over)
{
	if (const std::string why = flush(); !why.empty()) return save_result::failure(why);
	const desc_file_layout layout = m_ports.layout();
	if (layout.write_blocker) {
		if (const std::optional<std::string> why = layout.write_blocker()) return save_result::failure(*why);
	}
	strings_model::save_plan plan = m_model.changes();
	if (!plan.error.empty()) return save_result::failure(plan.error);
	if (plan.files.empty()) return save_result::ok();

	for (strings_exchange::changed_table& file : plan.files) {
		if (m_ports.edited_elsewhere && m_ports.edited_elsewhere(file.file)) {
			return save_result::failure(std::format("{} is open with unsaved changes in another window: save or discard them first",
				file.file.string()));
		}
		const desc_file_read read = read_desc_file(m_ports.resources, m_ports.descs, layout, file.file);
		if (!read.error.empty()) return save_result::failure(read.error);
		std::string current(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
		if (!over && current != file.previous) {
			m_conflicted = true;
			changed();
			return save_result::failure(std::format("{} changed on disk: reload it or overwrite it", file.file.string()));
		}
		file.previous = std::move(current);
	}
	const std::string failed = strings_exchange::write_tables(plan.files, [this](const res::tag& file, const std::string& text) {
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		if (!m_ports.resources.store_sync(file, std::vector<std::byte>(data, data + text.size()))) return false;
		m_ports.resources.signal_changed(file);
		return true;
	});
	if (!failed.empty()) return save_result::failure(failed);
	m_model.mark_saved(plan.files);
	m_conflicted = false;
	changed();
	if (m_manifest_stale) read_again();
	return save_result::ok();
}
