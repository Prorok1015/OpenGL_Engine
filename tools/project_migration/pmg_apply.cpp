#include <snk/project_migration/pmg_apply.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/platform/plt_beneath.h>
#include <snk/project/prj_code.h>
#include <snk/project/prj_json_text.h>
#include <snk/project/prj_manifest.h>
#include <snk/project/prj_project.h>
#include <snk/project/prj_version.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_pretty_json.h>
#include <boost/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <set>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
namespace json = boost::json;

// Not in the anonymous namespace: the ASan unit_tests does not link with a catch of a TU-local type (cmake/Sanitizers.cmake).
namespace pmg_apply_detail
{
	// apply_context::on_main refused: the migration fails (rolled back), never falls back to the migrated JSON.
	struct main_thread_refused : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};
}

namespace
{
	using namespace prj::migration;
	using pmg_apply_detail::main_thread_refused;

	constexpr std::uint64_t k_max_file_bytes = std::uint64_t{ 64 } << 20;
	constexpr std::string_view k_migrations_dir = ".snk/migrations";
	constexpr std::string_view k_manifest_path = prj::k_manifest_file_name;
	// hash_after of a file a project step deleted: no hash_of() is ever this.
	constexpr std::string_view k_removed = "removed";

	std::string hash_of(std::string_view bytes)
	{
		return std::format("{:016x}", desc::schema_id(bytes));
	}

	created_check check_of(std::string_view text)
	{
		return created_check{ hash_of(text), text.size() };
	}

	// What hash_of gives: 16 lowercase hex digits.
	bool is_hash_text(std::string_view text)
	{
		return text.size() == 16 && std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	}

	// A whole number of a journal (journal_format, size_after); nullopt for anything else, a negative one too.
	std::optional<std::uint64_t> whole_number(const json::value& value)
	{
		if (value.is_uint64()) return value.get_uint64();
		if (value.is_int64() && value.get_int64() >= 0) return static_cast<std::uint64_t>(value.get_int64());
		return std::nullopt;
	}

	// Why a journal is not of a format this engine reads; nullopt when it is (no journal_format: format 1).
	std::optional<std::string> journal_format_error(const json::object& journal)
	{
		const json::value* format = journal.if_contains("journal_format");
		if (!format) return std::nullopt;
		const std::optional<std::uint64_t> number = whole_number(*format);
		if (!number || *number == 0) return std::string("its journal_format is not a format number");
		if (*number > static_cast<std::uint64_t>(k_journal_format)) {
			return std::format("it was written by a newer engine (journal_format {}; this engine reads {} and older)", *number, k_journal_format);
		}
		return std::nullopt;
	}

	void stop_at(const apply_context& context, apply_checkpoint where)
	{
		if (context.stop_requested && context.stop_requested(where)) {
			throw std::runtime_error("the migration was cancelled before it was committed");
		}
	}

	std::string text_of(const std::vector<std::byte>& bytes)
	{
		return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}

	std::optional<std::string> default_write(const fs::path& root, const fs::path& relative, std::string_view text)
	{
		return prj::write_project_file(root, relative, text);
	}

	std::string default_id()
	{
		const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
		return std::format("{:%Y%m%dT%H%M%SZ}-{}", now, prj::to_string(prj::current_engine_version()));
	}

	std::string utc_now()
	{
		const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
		return std::format("{:%Y-%m-%dT%H:%M:%SZ}", now);
	}

	// The project's text of `relative`, read without following a link; throws with the file's name.
	std::string read_or_throw(const fs::path& root, const std::string& relative)
	{
		prj::project_file_text read = prj::read_project_file(root, fs_paths::path_from_utf8(relative), k_max_file_bytes);
		if (!read.error.empty()) throw std::runtime_error(std::format("{}: {}", relative, read.error));
		if (!read.exists) throw std::runtime_error(std::format("{}: the file is gone", relative));
		return std::move(read.text);
	}

	json::value step_json(const step_use& step)
	{
		return json::object{ { "type", step.type }, { "from", step.from_version }, { "summary", step.summary }, { "objects", step.objects } };
	}

	json::object report_json(const migration_report& report)
	{
		json::array files;
		for (const applied_file& file : report.files) {
			json::array steps;
			for (const step_use& step : file.steps) steps.push_back(step_json(step));
			json::array warnings;
			for (const desc::migration_warning& warning : file.warnings) {
				warnings.push_back(json::object{ { "type", warning.type }, { "from", warning.from_version }, { "message", warning.message } });
			}
			json::array notes;
			for (const std::string& note : file.notes) notes.push_back(json::string(note));
			json::object entry{ { "path", file.path }, { "hash_before", file.hash_before }, { "hash_after", file.hash_after },
				{ "written_as", file.written_as } };
			entry["steps"] = std::move(steps);
			entry["warnings"] = std::move(warnings);
			entry["notes"] = std::move(notes);
			files.push_back(std::move(entry));
		}
		json::array skipped;
		for (const skipped_file& file : report.skipped) {
			json::array types;
			for (const std::string& type : file.unknown_types) types.push_back(json::string(type));
			json::object entry{ { "path", file.path }, { "class", std::string(to_string(file.kind)) }, { "reason", file.reason } };
			entry["unknown_types"] = std::move(types);
			skipped.push_back(std::move(entry));
		}
		ASSERT_MSG(report.created_checks.size() == report.created_files.size(), "created_checks is not parallel to created_files");
		json::array created;
		for (std::size_t i = 0; i < report.created_files.size(); ++i) {
			const created_check& check = report.created_checks[i];
			created.push_back(json::object{ { "path", report.created_files[i] }, { "hash_after", check.hash }, { "size_after", check.size } });
		}
		json::array project_steps;
		for (const std::string& id : report.project_steps) project_steps.push_back(json::string(id));
		json::array project_notes;
		for (const std::string& note : report.project_notes) project_notes.push_back(json::string(note));
		json::object out{ { "journal_format", k_journal_format }, { "id", report.id }, { "created", report.created },
			{ "engine_before", report.engine_before }, { "engine_after", report.engine_after }, { "status", std::string(to_string(report.status)) },
			{ "backup", report.backup } };
		out["files"] = std::move(files);
		out["skipped"] = std::move(skipped);
		out["created_files"] = std::move(created);
		out["project_steps"] = std::move(project_steps);
		out["project_notes"] = std::move(project_notes);
		if (!report.error.empty()) out["error"] = report.error;
		if (!report.rollback_warnings.empty()) {
			json::array warnings;
			for (const std::string& warning : report.rollback_warnings) warnings.push_back(json::string(warning));
			out["rollback_warnings"] = std::move(warnings);
		}
		if (report.backup_files > 0) out["backup_bytes"] = report.backup_bytes;
		return out;
	}

	std::string report_markdown(const migration_report& report)
	{
		const std::string size = report.backup_files > 0
			? std::format(" ({} in {} files)", size_text(report.backup_bytes), report.backup_files) : std::string{};
		std::string md = std::format("# Migration {}\n\nStatus: **{}**. Engine {} -> {}. Backup: `{}`{}.\n", report.id, to_string(report.status),
			report.engine_before, report.engine_after, report.backup, size);
		if (!report.error.empty()) {
		const std::string_view label = report.status == migration_status::rollback_failed ? "Rollback failed" : "Rolled back";
		md += std::format("\n{}: {}\n", label, report.error);
	}
		bool any_warning = false;
		for (const applied_file& file : report.files) any_warning = any_warning || !file.warnings.empty() || !file.notes.empty();
		if (any_warning) {
			md += "\n## Warnings\n\n";
			for (const applied_file& file : report.files) {
				for (const desc::migration_warning& warning : file.warnings) {
					md += std::format("- `{}`: {} {} -> {}: {}\n", file.path, warning.type, warning.from_version, warning.from_version + 1, warning.message);
				}
				for (const std::string& note : file.notes) md += std::format("- `{}`: {}\n", file.path, note);
			}
		}
		if (!report.rollback_warnings.empty()) {
			md += "\n## Kept by the rollback\n\n";
			for (const std::string& warning : report.rollback_warnings) md += std::format("- {}\n", warning);
		}
		if (!report.project_steps.empty() || !report.project_notes.empty()) {
			md += "\n## Project\n\n";
			for (const std::string& id : report.project_steps) md += std::format("- step `{}`\n", id);
			for (const std::string& note : report.project_notes) md += std::format("- {}\n", note);
		}
		md += "\n## Files\n\n";
		for (const applied_file& file : report.files) {
			md += std::format("- `{}`\n", file.path);
			for (const step_use& step : file.steps) {
				md += std::format("  - {} {} -> {}: {}\n", step.type, step.from_version, step.from_version + 1, step.summary);
			}
		}
		if (!report.skipped.empty()) {
			md += "\n## Not migrated\n\n";
			for (const skipped_file& file : report.skipped) md += std::format("- `{}`: {} {}\n", file.path, to_string(file.kind), file.reason);
		}
		return md;
	}

	// res:// of a file of the project: its path below the content root that holds it.
	std::optional<res::tag> tag_of(const std::string& path, const std::vector<fs::path>& content_roots)
	{
		for (const fs::path& root : content_roots) {
			std::string prefix = fs_paths::generic_utf8_of(root.lexically_normal());
			while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
			if (prefix == ".") return res::tag::make(path);
			if (path.size() > prefix.size() && path.starts_with(prefix) && path[prefix.size()] == '/') {
				return res::tag::make(std::string_view(path).substr(prefix.size() + 1));
			}
		}
		return std::nullopt;
	}

	// A journal is a file in the project anyone can edit: every path it names must stay a chain of plain names below the root.
	bool is_plain_relative(std::string_view path)
	{
		if (path.empty() || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
		const fs::path relative = fs_paths::path_from_utf8(path);
		if (relative.has_root_path()) return false;
		for (const fs::path& part : relative) {
			if (part.empty() || part == "." || part == "..") return false;
		}
		return true;
	}

	std::optional<std::string> created_file_error(const std::string& path, const std::vector<fs::path>& content_roots)
	{
		if (!is_plain_relative(path)) return std::format("'{}' is not a relative path inside the project", journal_path_text(path));
		if (!tag_of(path, content_roots)) return std::format("'{}' is not inside a content root", journal_path_text(path));
		return std::nullopt;
	}

	// A journal's path longer than this is refused. Escaped, a byte takes at most 8 bytes (\u{0001}; a byte that is no
	// UTF-8, \x{FF}, takes 6), so such a path always fits the cut below and every path a question lists is shown whole.
	constexpr std::size_t k_max_journal_path_bytes = 1024;
	constexpr std::size_t k_max_shown_path_bytes = 8 * k_max_journal_path_bytes;

	// The first component of a journal path, or the path itself.
	std::string_view first_component(std::string_view path)
	{
		return path.substr(0, path.find('/'));
	}

	std::string ascii_lowered(std::string_view text)
	{
		std::string out(text);
		for (char& c : out) {
			if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		}
		return out;
	}

	// The names of the top-level folders a migration never writes into, folded: the project's own folders
	// (prj::own_top_dir_names: code, .snk, .cache with the writable folders, build).
	std::vector<std::string> reserved_top_names()
	{
		std::vector<std::string> names;
		for (const std::string_view name : prj::own_top_dir_names()) names.push_back(ascii_lowered(name));
		return names;
	}

	bool is_reserved_top(std::string_view top, const std::vector<std::string>& reserved)
	{
		return prj::is_code_ignored_dir(top) || std::ranges::find(reserved, ascii_lowered(top)) != reserved.end();
	}

	// Why a rollback must not touch `path` of a journal; nullopt when it may. `manifest_allowed`: project.snkproj passes
	// (files[], never created_files).
	std::optional<std::string> journal_path_error(std::string_view path, bool manifest_allowed, const std::vector<fs::path>& content_roots,
		const std::vector<std::string>& reserved)
	{
		const std::string shown = journal_path_text(path);
		if (path.size() > k_max_journal_path_bytes) {
			return std::format("'{}' is longer than {} bytes, too long to show whole", shown, k_max_journal_path_bytes);
		}
		if (!is_plain_relative(path)) return std::format("'{}' is not a relative path inside the project", shown);
		if (manifest_allowed && path == k_manifest_path) return std::nullopt;
		const std::string_view top = first_component(path);
		if (is_reserved_top(top, reserved)) return std::format("'{}' is in '{}', where a migration never writes", shown, journal_path_text(top));
		if (!tag_of(std::string(path), content_roots)) return std::format("'{}' is not inside a content root of the project", shown);
		return std::nullopt;
	}

	// The checks of the project's mounts that need no healthy tree (a rollback is a recovery tool): each content root is a
	// relative folder inside the project, not the root itself, and passes the rule of an opened project's roots
	// (prj::content_root_error: no hidden part, not in or over one of the project's own or build folders, #911).
	std::optional<std::string> content_roots_error(const std::vector<fs::path>& content_roots)
	{
		for (const fs::path& content_root : content_roots) {
			std::string text = fs_paths::generic_utf8_of(content_root.lexically_normal());
			while (!text.empty() && text.back() == '/') text.pop_back();
			const std::string shown = journal_path_text(text);
			if (text.empty() || text == "." || !is_plain_relative(text)) return std::format("the content root '{}' is not a folder inside the project", shown);
			// prj::content_root_error quotes the root as written: escaped once here, as every piece of a pmg refusal.
			if (auto why = prj::content_root_error(text)) return journal_path_text(*why);
		}
		return std::nullopt;
	}

	// The manifest at `relative` below the root, read without following a link; nullopt when it does not read as one.
	std::optional<prj::manifest> manifest_at(const fs::path& root, const std::string& relative)
	{
		const prj::project_file_text text = prj::read_project_file(root, fs_paths::path_from_utf8(relative), k_max_file_bytes);
		if (!text.exists || !text.error.empty()) return std::nullopt;
		prj::manifest_result parsed = prj::parse_manifest(text.text);
		return std::move(parsed.data);
	}

	// Removes a file the migration created without following a link below the root (platform::beneath).
	std::optional<std::string> remove_created(const fs::path& root, const std::string& path)
	{
		std::error_code ec;
		const fs::path canonical_root = fs::canonical(root, ec);
		if (ec) return std::format("the project root cannot be opened: {}", ec.message());
		platform::beneath::pinned_root pinned{ canonical_root };
		const fs::path relative = fs_paths::path_from_utf8(path);
		if (std::string error = platform::beneath::remove_beneath(pinned, relative.parent_path(), relative.filename(), true); !error.empty()) {
			return std::format("{} not deleted: {}", path, error);
		}
		return std::nullopt;
	}

	enum class created_state { gone, ours, changed };

	// Whether a created file is still what the migration last wrote there: a size that differs is told without a read; a
	// file too big or unreadable to compare counts as changed.
	created_state created_state_of(const fs::path& root, const std::string& path, const created_check& check)
	{
		const fs::path relative = fs_paths::path_from_utf8(path);
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(root / relative, ec);
		if (status.type() == fs::file_type::not_found) return created_state::gone;
		if (ec || !fs::is_regular_file(status)) return created_state::changed;
		const std::uintmax_t size = fs::file_size(root / relative, ec);
		if (ec || size != check.size || size > k_max_file_bytes) return created_state::changed;
		const prj::project_file_text now = prj::read_project_file(root, relative, k_max_file_bytes);
		if (!now.exists && now.error.empty()) return created_state::gone;
		if (!now.exists || !now.error.empty()) return created_state::changed;
		return now.text.size() == check.size && hash_of(now.text) == check.hash ? created_state::ours : created_state::changed;
	}

	std::string kept_warning(const std::string& path)
	{
		return std::format("{} was changed after the migration and was kept: delete it yourself if it is not yours; a later migration may "
			"refuse a file at that name", journal_path_text(path));
	}

	// Deletes a created file only while it is what the migration wrote (#1346); a changed one stays, named in `warnings`.
	// An entry without a hash (a format 1 journal) is deleted unchecked.
	std::optional<std::string> remove_if_unchanged(const fs::path& root, const std::string& path, const created_check& check,
		std::vector<std::string>& warnings)
	{
		if (!check.hash.empty()) {
			switch (created_state_of(root, path, check)) {
			case created_state::gone:
				return std::nullopt;
			case created_state::changed:
				warnings.push_back(kept_warning(path));
				return std::nullopt;
			case created_state::ours:
				break;
			}
		}
		return remove_created(root, path);
	}

	enum class create_result { created, taken, failed };

	// Creates <root>/<relative> only if nothing is at its name, without following a link below the root.
	create_result create_new_file(const fs::path& root, const std::string& relative, std::string_view text, std::string& error)
	{
		std::error_code ec;
		const fs::path canonical_root = fs::canonical(root, ec);
		if (ec) {
			error = std::format("the project root cannot be opened: {}", ec.message());
			return create_result::failed;
		}
		const fs::path path = fs_paths::path_from_utf8(relative);
		std::random_device random;
		fs::path temp_leaf{ "." };
		temp_leaf += path.filename();
		temp_leaf += std::format(".{:08x}.tmp", random());
		platform::beneath::pinned_root pinned{ canonical_root };
		platform::beneath::write_request request;
		request.folder = path.parent_path();
		request.leaf = path.filename();
		request.tmp_leaf = temp_leaf;
		request.data = std::as_bytes(std::span<const char>(text.data(), text.size()));
		request.replace = false;
		request.tmp_path = canonical_root / request.folder / temp_leaf;
		error = platform::beneath::write_beneath(pinned, request);
		if (error.empty()) return create_result::created;
		return prj::read_project_file(root, path).exists ? create_result::taken : create_result::failed;
	}

	enum class file_state { original, migrated, changed };

	file_state state_of(const fs::path& root, const std::string& path, const std::string& hash_before, const std::string& hash_after)
	{
		const prj::project_file_text now = prj::read_project_file(root, fs_paths::path_from_utf8(path), k_max_file_bytes);
		if (!now.exists && now.error.empty() && hash_after == k_removed) return file_state::migrated;
		if (!now.exists || !now.error.empty()) return file_state::changed;
		const std::string hash = hash_of(now.text);
		if (hash == hash_before) return file_state::original;
		if (!hash_after.empty() && hash == hash_after) return file_state::migrated;
		return file_state::changed;
	}

	// Puts `original` back where the migration wrote `hash_after`, and checks that it is back. `ours`: the failed
	// migration itself puts back what it has just written, with the watcher paused, whatever is on the disk (a failed
	// check may be the reason); a later rollback refuses a file someone else changed.
	std::optional<std::string> restore_file(const fs::path& root, const project_writer& write, const std::string& path,
		const std::string& hash_before, const std::string& hash_after, const std::string& original, bool ours)
	{
		switch (state_of(root, path, hash_before, hash_after)) {
		case file_state::original:
			return std::nullopt;
		case file_state::changed:
			if (!ours) return std::format("{} was changed after the migration wrote it", path);
			break;
		case file_state::migrated:
			break;
		}
		if (hash_of(original) != hash_before) return std::format("{}: the backup is not the original", path);
		if (auto error = write(root, fs_paths::path_from_utf8(path), original)) return std::format("{} not restored: {}", path, *error);
		if (state_of(root, path, hash_before, hash_after) != file_state::original) {
			return std::format("{} not restored: the file on the disk is not the original", path);
		}
		return std::nullopt;
	}

	class watch_pause
	{
	public:
		watch_pause(const std::function<void()>& pause, const std::function<void()>& resume) : m_pause(pause), m_resume(resume) {}
		watch_pause(const watch_pause&) = delete;
		watch_pause& operator=(const watch_pause&) = delete;

		void pause()
		{
			if (m_pause) m_pause();
			m_paused = true;
		}

		~watch_pause()
		{
			if (!m_paused || !m_resume) return;
			try {
				m_resume();
			} catch (const std::exception& e) {
				egLOG_ERROR("project/migrate", "the file watcher cannot be resumed: {}", e.what());
			} catch (...) {
				egLOG_ERROR("project/migrate", "the file watcher cannot be resumed");
			}
		}

	private:
		const std::function<void()>& m_pause;
		const std::function<void()>& m_resume;
		bool m_paused = false;
	};

	json::parse_options parse_options()
	{
		json::parse_options options;
		options.max_depth = 128;
		return options;
	}

	bool is_engine_key(std::string_view key)
	{
		return key == "__type" || key == "__version" || key == "__guid" || key == "__id" || key == "__layer" || key == "__order";
	}

	// Why `written` loses what derives from a parent in `migrated`: an object with __parent whose saved form names
	// another parent (or none), or has a field its file does not have (the parent's, baked in). Empty when nothing is lost.
	std::string lost_parent(const json::value& migrated, const json::value* written, const std::string& at)
	{
		if (migrated.is_object()) {
			const json::object& object = migrated.as_object();
			const json::object* saved = written && written->is_object() ? &written->as_object() : nullptr;
			const std::string where = at.empty() ? std::string{ "/" } : at;
			if (const json::value* parent = object.if_contains("__parent")) {
				// prefab_desc saves a component that only names its parent as the parent's tag alone.
				const bool only_parent = std::ranges::all_of(object, [](const auto& member) { return member.key() == "__parent"; });
				if (only_parent && written && *written == *parent) return {};
				const json::value* kept = saved ? saved->if_contains("__parent") : nullptr;
				if (!kept || *kept != *parent) return std::format("{} does not keep its __parent", where);
				for (const auto& member : *saved) {
					if (!object.contains(member.key()) && !is_engine_key(member.key())) {
						return std::format("{} gets '{}' of its parent baked in", where, std::string_view(member.key()));
					}
				}
			}
			for (const auto& member : object) {
				const json::value* next = saved ? saved->if_contains(member.key()) : nullptr;
				std::string why = lost_parent(member.value(), next, std::format("{}/{}", at, std::string_view(member.key())));
				if (!why.empty()) return why;
			}
		} else if (migrated.is_array()) {
			const json::array& array = migrated.as_array();
			const json::array* saved = written && written->is_array() ? &written->as_array() : nullptr;
			for (std::size_t i = 0; i < array.size(); ++i) {
				const json::value* next = saved && i < saved->size() ? &(*saved)[i] : nullptr;
				std::string why = lost_parent(array[i], next, std::format("{}/{}", at, i));
				if (!why.empty()) return why;
			}
		}
		return {};
	}

	bool is_desc_path(std::string_view path)
	{
		constexpr std::string_view suffix = ".desc";
		if (path.size() <= suffix.size()) return false;
		for (std::size_t i = 0; i < suffix.size(); ++i) {
			const char c = path[path.size() - suffix.size() + i];
			if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != suffix[i]) return false;
		}
		return true;
	}

	// Writes the files a migration changes: the planned ones, project.snkproj and what the project steps touch through
	// project_step_files. report.files and `originals` stay parallel, project.snkproj last.
	class applier final : public project_step_files
	{
	public:
		applier(const apply_context& context, migration_report& report, const std::vector<fs::path>& content_roots, std::int64_t resource_meta_version,
			std::vector<std::string>& originals, const std::vector<fs::path>& read_only_layers)
			: m_context(context)
			, m_report(report)
			, m_content_roots(content_roots)
			, m_resource_meta_version(resource_meta_version)
			, m_originals(originals)
			, m_write(context.write ? context.write : project_writer{ default_write })
			, m_adapter(context.resources, context.descs)
			, m_assets(context.root, content_roots, read_only_layers)
		{
		}

		applier(const applier&) = delete;
		applier& operator=(const applier&) = delete;

		// The text a planned file is migrated from: a pre step's write, else the original. None when a step deleted it.
		std::optional<std::string> input_of(std::size_t index) const
		{
			const std::string key = key_of(m_report.files[index].path);
			if (m_removed.contains(key)) return std::nullopt;
			if (const auto written = m_current.find(key); written != m_current.end()) return written->second.text;
			return m_originals[index];
		}

		// After a type migration wrote a file, a post step reads that.
		void wrote(const std::string& path, std::string text) { m_current.insert_or_assign(key_of(path), written_file{ path, std::move(text) }); }

		std::string read(std::string_view path) override
		{
			const std::string relative = step_path(path);
			const std::string key = key_of(relative);
			if (m_removed.contains(key)) throw std::runtime_error(std::format("{}: {} was deleted by this migration", m_step, relative));
			if (const auto written = m_current.find(key); written != m_current.end()) return written->second.text;
			return read_or_throw(m_context.root, relative);
		}

		bool exists(std::string_view path) override
		{
			const std::string relative = step_path(path);
			const std::string key = key_of(relative);
			if (m_removed.contains(key)) return false;
			if (m_current.contains(key)) return true;
			const prj::project_file_text now = prj::read_project_file(m_context.root, fs_paths::path_from_utf8(relative), k_max_file_bytes);
			if (!now.error.empty()) throw std::runtime_error(std::format("{}: {}: {}", m_step, relative, now.error));
			return now.exists;
		}

		void write(std::string_view path, std::string_view text) override
		{
			const std::string relative = step_path(path);
			if (!exists(relative)) throw std::runtime_error(std::format("{}: {} is not there to be written (create makes a new file)", m_step, relative));
			overwrite(relative, text);
		}

		void create(std::string_view path, std::string_view text) override
		{
			const std::string relative = step_path(path);
			const std::string key = key_of(relative);
			if (exists(relative)) throw std::runtime_error(std::format("{}: {} cannot be created: something is at its name", m_step, relative));
			// A file this migration deleted: writing it again is a change of that file, which the rollback puts back from
			// the backup; listed as created, the rollback would delete what it has just restored.
			if (m_removed.contains(key)) {
				m_removed.erase(key);
				overwrite(relative, text);
				return;
			}
			// Journaled before the file is there, as every write: a run stopped between the two leaves an entry with no file,
			// which a rollback passes over. Its hash and size are in this first entry, so a file someone else puts at the
			// name later (or one that took the name first) does not match and is kept (#1346).
			m_report.created_files.push_back(relative);
			m_report.created_checks.push_back(check_of(text));
			try {
				journal();
			} catch (const std::exception&) {
				// The in-process rollback deletes what the list names: not a file someone else may create there.
				drop_last_created();
				throw;
			}
			std::string error;
			const create_result created = create_new_file(m_context.root, relative, text, error);
			// Our exact bytes at the name: the create reached the disk even though it reported the name taken (e.g. a
			// network file system answering a retried rename). The file is what the step asked for and the journal
			// already names it, so the create counts as done; a rollback deletes it as any created file.
			const bool ours = created == create_result::taken && holds_bytes(relative, text);
			if (created != create_result::created && !ours) {
				std::string why = created == create_result::taken
					? std::format("{}: {} cannot be created: something is at its name", m_step, relative)
					: std::format("{}: {} cannot be created: {}", m_step, relative, error);
				drop_last_created();
				try {
					journal();
				} catch (const std::exception& e) {
					// The journal on the disk names a file that is not ours: the run stops even if the step goes on.
					why += std::format("; {}", e.what());
					m_journal_error = why;
				}
				throw std::runtime_error(why);
			}
			note_written(relative);
			m_current.insert_or_assign(key, written_file{ relative, std::string(text) });
			m_step_touched.insert(key);
		}

		// The file at `relative` read back as the step would see it, compared with `text`.
		bool holds_bytes(const std::string& relative, std::string_view text) const
		{
			const prj::project_file_text now = prj::read_project_file(m_context.root, fs_paths::path_from_utf8(relative), k_max_file_bytes);
			return now.exists && now.error.empty() && now.text == text;
		}

		void remove(std::string_view path) override
		{
			const std::string relative = step_path(path);
			const std::string key = key_of(relative);
			if (!exists(relative)) throw std::runtime_error(std::format("{}: {} is not there to be deleted", m_step, relative));
			if (created_index(key)) throw std::runtime_error(std::format("{}: {} was created by this migration and is not deleted by it", m_step, relative));
			applied_file& file = m_report.files[entry_for(relative)];
			file.notes.push_back(std::format("deleted by the project step {}", m_step));
			file.hash_after = std::string(k_removed);
			journal();
			if (auto error = remove_created(m_context.root, file.path)) throw std::runtime_error(std::format("{}: {}", m_step, *error));
			note_written(file.path);
			m_current.erase(key);
			m_removed.insert(key);
			m_step_touched.erase(key);
		}

		const project_writer& writer() const { return m_write; }

		std::string journal_path() const
		{
			return std::format("{}/{}/report.json", k_migrations_dir, m_report.id);
		}

		std::string journal_text() const
		{
			return prj::to_indented_json(report_to_json(m_report));
		}

		void journal()
		{
			if (auto error = m_write(m_context.root, fs_paths::path_from_utf8(journal_path()), journal_text())) {
				throw std::runtime_error(std::format("the journal cannot be written: {}", *error));
			}
		}

		void write_report_md()
		{
			const std::string path = std::format("{}/{}/report.md", k_migrations_dir, m_report.id);
			if (auto error = m_write(m_context.root, fs_paths::path_from_utf8(path), report_markdown(m_report))) {
				egLOG_WARN("project/migrate", "report.md of {} cannot be written: {}", m_report.id, *error);
			}
		}

		void put(const std::string& relative, std::string_view text)
		{
			if (auto error = m_write(m_context.root, fs_paths::path_from_utf8(relative), text)) throw std::runtime_error(*error);
			note_written(relative);
		}

		// What desc_resave writes: the file loaded by the engine (migrated on load) and saved by its adapter. Loaded
		// from `original`, the text on the disk, not from the cache, which may hold an older or edited state. The
		// migrated JSON instead when the engine cannot load it or its saved form would lose a __parent.
		std::string form_of(applied_file& file, const std::string& original)
		{
			const bool sidecar = res::is_asset_meta_name(file.path);
			const std::string_view text = sidecar && original.starts_with("\xEF\xBB\xBF") ? std::string_view(original).substr(3) : std::string_view(original);
			json::value migrated = json::parse(text, {}, parse_options());
			// A sidecar is no desc the engine loads: its steps are all there is to it, on its root only (EPIC-58 3.4).
			if (sidecar) {
				migrate_sidecar(m_context.descs, migrated.as_object(), file.path);
				file.written_as = "json";
				return text_of(m_context.descs.serialize_to_bytes(migrated));
			}
			// A migration writes the root __guid exactly as the file had it, or none (#851): the ID of a file is its
			// .resource's (EPIC-57 4.2). The engine's save keeps the __guid it loaded and makes none up (#772);
			// desc::keep_root_guid puts the root __guid back where the file had it.
			const json::object file_root = migrated.is_object() ? migrated.as_object() : json::object{};
			m_context.descs.migrate_tree(migrated.as_object(), file.path);
			m_context.descs.stamp_tree(migrated);

			std::string why_json;
			if (const std::optional<res::tag> tag = tag_of(file.path, m_content_roots); !tag) {
				why_json = "not under a content root";
			} else {
				try {
					std::string saved;
					on_main(file.path, [&] { saved = text_of(m_adapter.serialize(*tag, load_from(*tag, original))); });
					json::value written = json::parse(saved, {}, parse_options());
					why_json = lost_parent(migrated, &written, {});
					if (why_json.empty()) {
						file.written_as = "engine";
						if (written.is_object() && desc::keep_root_guid(written.as_object(), file_root)) {
							return text_of(m_context.descs.serialize_to_bytes(written));
						}
						return saved;
					}
				} catch (const main_thread_refused&) {
					throw;
				} catch (const res::non_finite_number& e) {
					// Written as JSON it is refused below too: the migration rolls back naming the field (#1650).
					why_json = std::format("it cannot be written: {}", e.what());
				} catch (const std::exception& e) {
					why_json = std::format("the engine cannot load it: {}", e.what());
				}
			}

			file.written_as = "json";
			file.notes.push_back(std::format("written as migrated JSON: {}", why_json));
			egLOG_WARN("project/migrate", "{}: written as migrated JSON: {}", file.path, why_json);
			return text_of(m_context.descs.serialize_to_bytes(migrated));
		}

		// The file as it is on the disk now, not as any cache holds it. A file the engine wrote must load again, its
		// parent included; the migrated JSON of a file the engine could not load is only classified.
		void check(const applied_file& file, std::string_view written)
		{
			const std::string on_disk = read_or_throw(m_context.root, file.path);
			if (on_disk != written) throw std::runtime_error(std::format("{}: the file on the disk is not what was written", file.path));
			if (!res::is_asset_meta_name(file.path) && !is_desc_path(file.path)) return;
			// The class of a desc is its __type and __version: a __guid the header keeps or lost is never a difference.
			const scanned_file again = res::is_asset_meta_name(file.path)
				? classify_sidecar(file.path, on_disk, m_context.descs, m_resource_meta_version)
				: classify_desc(file.path, on_disk, m_context.descs);
			if (again.kind != file_class::current) {
				throw std::runtime_error(std::format("{}: still {} after the migration {}", file.path, to_string(again.kind), again.reason));
			}
			if (file.written_as != "engine") return;
			const std::optional<res::tag> tag = tag_of(file.path, m_content_roots);
			if (!tag) return;
			try {
				on_main(file.path, [&] { load_from(*tag, on_disk); });
			} catch (const main_thread_refused&) {
				throw;
			} catch (const std::exception& e) {
				throw std::runtime_error(std::format("{}: does not load after the migration: {}", file.path, e.what()));
			}
		}

		// project.snkproj after the project steps, stamped with the engine that migrated it and every project step that
		// ever ran on it (EPIC-58 2, 4.1). Only a complete migration (migration_plan::completes) writes this engine's
		// engine_version, which ends the version dialog.
		std::string manifest_form(applied_file& file, json::object& manifest, bool complete)
		{
			const std::string engine = prj::to_string(prj::current_engine_version());
			if (complete) manifest["engine_version"] = engine;
			manifest["migrated_with"] = engine;
			json::array applied;
			if (const json::value* before = manifest.if_contains("applied_steps"); before && before->is_array()) {
				for (const json::value& id : before->as_array()) {
					if (id.is_string()) {
						applied.push_back(id);
					} else {
						m_report.project_notes.push_back(std::format("project.snkproj: an entry of applied_steps that is not a string was dropped: {}",
							json::serialize(id)));
					}
				}
			} else if (before) {
				m_report.project_notes.push_back(std::format("project.snkproj: applied_steps was not a list and is replaced: {}", json::serialize(*before)));
			}
			for (const std::string& id : m_report.project_steps) {
				if (std::ranges::find(applied, json::value(id)) == applied.end()) applied.push_back(json::string(id));
			}
			manifest["applied_steps"] = std::move(applied);
			file.written_as = "manifest";
			return prj::to_indented_json(manifest);
		}

		void check_manifest(const applied_file& file, std::string_view written, bool complete) const
		{
			const std::string on_disk = read_or_throw(m_context.root, file.path);
			if (on_disk != written) throw std::runtime_error(std::format("{}: the file on the disk is not what was written", file.path));
			const prj::manifest_result parsed = prj::parse_manifest(on_disk);
			if (!parsed.data) {
				throw std::runtime_error(std::format("{}: does not read after the migration: {}", file.path,
					parsed.error ? prj::to_string(*parsed.error) : std::string{ "unknown error" }));
			}
			if (complete && prj::compare_engine_versions(parsed.data->engine, prj::current_engine_version()) != prj::version_match::exact) {
				throw std::runtime_error(std::format("{}: engine_version is {} after the migration", file.path, prj::to_string(parsed.data->engine)));
			}
		}

		// The steps of `phase` in the order of the plan, then a check of every file they left: a planned file a pre
		// step wrote is checked once it is migrated. The assets are read before the pre steps and again after them.
		void run_project_steps(const migration_plan& plan, project_phase phase, json::object& manifest, std::size_t planned_files)
		{
			if (phase == project_phase::pre) m_assets.rebuild();
			m_step_touched.clear();
			for (const planned_project_step& planned : plan.project_steps) {
				if (planned.phase != to_string(phase)) continue;
				const project_step* step = m_context.project_steps->find(planned.id);
				m_step = planned.id;
				project_step_context step_context{ m_context.root, plan.scan, manifest, m_report.project_notes, *this, m_assets, m_step, &m_context.descs };
				step->apply(step_context);
				if (!m_journal_error.empty()) throw std::runtime_error(m_journal_error);
				m_report.project_steps.push_back(planned.id);
			}
			m_step.clear();
			for (const std::string& key : m_step_touched) {
				const written_file& written = m_current.at(key);
				const std::string& path = written.path;
				const std::string& text = written.text;
				const auto found = std::ranges::find(m_report.files, key, [](const applied_file& file) { return key_of(file.path); });
				const bool planned = found != m_report.files.end() && static_cast<std::size_t>(found - m_report.files.begin()) < planned_files;
				if (phase == project_phase::pre && planned) continue;
				applied_file probe;
				probe.path = path;
				check(found != m_report.files.end() ? *found : probe, text);
			}
			if (phase == project_phase::pre) m_assets.rebuild();
		}

	private:
		struct written_file
		{
			// As the migration spells it (the report's spelling when the file is in the report).
			std::string path;
			std::string text;
		};

		// Two spellings of one file share the key: on Windows names differ only in letter case, as res:// merges them.
		static std::string key_of(std::string_view path) { return res::asset_name_key(path, res::asset_names_case_insensitive); }

		std::optional<std::size_t> created_index(const std::string& key) const
		{
			const auto found = std::ranges::find(m_report.created_files, key, [](const std::string& created) { return key_of(created); });
			if (found == m_report.created_files.end()) return std::nullopt;
			return static_cast<std::size_t>(found - m_report.created_files.begin());
		}

		void drop_last_created()
		{
			m_report.created_files.pop_back();
			m_report.created_checks.pop_back();
		}

		// A step writes like a change of the asset tree: the path is rebuilt from its parts ("res//a.png" is
		// "res/a.png"), lies below a content root, and has no name the asset walk skips (".snk/", ".git/", a temporary
		// file); project.snkproj is the context's manifest; below a content root "." neither code/ nor build/, which
		// the scan leaves out too. Names are compared by key, so another letter case passes none of these.
		std::string step_path(std::string_view path) const
		{
			const std::string given(path);
			if (!is_plain_relative(given)) throw std::runtime_error(std::format("{}: '{}' is not a relative path inside the project", m_step, given));
			std::string relative;
			std::vector<std::string> parts;
			for (const fs::path& part : fs_paths::path_from_utf8(given)) {
				const std::string name = fs_paths::utf8_of(part);
				if (name.empty()) continue;
				relative += (relative.empty() ? "" : "/") + name;
				parts.push_back(name);
			}
			if (parts.empty()) throw std::runtime_error(std::format("{}: '{}' names no file", m_step, given));
			for (std::size_t i = 0; i < parts.size(); ++i) {
				if (res::is_skipped_asset_name(parts[i], i + 1 < parts.size())) {
					throw std::runtime_error(std::format("{}: '{}' is no asset (the asset walk leaves '{}' out)", m_step, relative, parts[i]));
				}
			}
			const std::string key = key_of(relative);
			if (key == key_of(k_manifest_path)) throw std::runtime_error(std::format("{}: project.snkproj is the context's manifest, not a file", m_step));
			bool inside = false;
			for (const fs::path& root : m_content_roots) {
				std::string prefix = fs_paths::generic_utf8_of(root.lexically_normal());
				while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
				if (prefix == "." || prefix.empty()) {
					if (parts.size() > 1 && res::is_project_own_name(parts.front())) {
						throw std::runtime_error(std::format("{}: '{}' is the project's code or build output, not content", m_step, relative));
					}
					inside = true;
				} else if (key.starts_with(key_of(prefix) + "/")) {
					inside = true;
				}
			}
			if (!inside) throw std::runtime_error(std::format("{}: '{}' is not inside a content root", m_step, relative));
			return relative;
		}

		// A change of an existing file (or of one this migration deleted): its entry, backup and journal first.
		void overwrite(const std::string& relative, std::string_view text)
		{
			const std::string key = key_of(relative);
			if (const std::optional<std::size_t> created = created_index(key)) {
				// A rollback deletes a created file only while it holds what was last written there: journaled first, as every write.
				const created_check before = std::exchange(m_report.created_checks[*created], check_of(text));
				try {
					journal();
					put(relative, text);
				} catch (const std::exception&) {
					// The file still holds the earlier text, unless the write reached the disk anyway.
					if (!holds_bytes(relative, text)) m_report.created_checks[*created] = before;
					throw;
				}
				m_current.insert_or_assign(key, written_file{ relative, std::string(text) });
				m_step_touched.insert(key);
				return;
			}
			applied_file& file = m_report.files[entry_for(relative)];
			if (file.written_as.empty()) file.written_as = "step:" + m_step;
			const std::string note = std::format("written by the project step {}", m_step);
			if (std::ranges::find(file.notes, note) == file.notes.end()) file.notes.push_back(note);
			file.hash_after = hash_of(text);
			journal();
			put(file.path, text);
			m_current.insert_or_assign(key, written_file{ file.path, std::string(text) });
			m_step_touched.insert(key);
		}

		// The report's entry of `path`, made (and the original backed up) the first time a step changes a file that is
		// not planned; it goes before project.snkproj, which stays last.
		std::size_t entry_for(const std::string& path)
		{
			const std::string key = key_of(path);
			const auto found = std::ranges::find(m_report.files, key, [](const applied_file& file) { return key_of(file.path); });
			if (found != m_report.files.end()) {
				return static_cast<std::size_t>(found - m_report.files.begin());
			}
			std::string original = read_or_throw(m_context.root, path);
			applied_file file;
			file.path = path;
			file.hash_before = hash_of(original);
			put(m_report.backup + "/" + path, original);
			const std::size_t index = m_report.files.size() - 1;
			m_report.files.insert(m_report.files.begin() + static_cast<std::ptrdiff_t>(index), std::move(file));
			m_originals.insert(m_originals.begin() + static_cast<std::ptrdiff_t>(index), std::move(original));
			journal();
			return index;
		}

		// The engine's load and save wait on resource handles: on the main thread when the caller runs elsewhere.
		// A file of a content root changed on disk: its cache entry goes before the engine loads anything again.
		void note_written(const std::string& relative)
		{
			if (relative.starts_with(".snk/")) return;
			if (std::optional<res::tag> tag = tag_of(relative, m_content_roots)) m_stale.push_back(std::move(*tag));
		}

		// Out of the cache only (no watcher is told mid-run; the caller announces the files after the apply), so a parent this
		// migration wrote is read again from the disk by the next load, not taken from the cache as it was before.
		void evict_written()
		{
			for (const res::tag& tag : m_stale) m_context.resources.evict_cached(tag);
			m_stale.clear();
		}

		void on_main(const std::string& path, const std::function<void()>& work)
		{
			if (!m_context.on_main) {
				evict_written();
				work();
				return;
			}
			std::exception_ptr failed;
			const bool ran = m_context.on_main([&] {
				try {
					evict_written();
					work();
				} catch (...) {
					failed = std::current_exception();
				}
			});
			if (!ran) throw main_thread_refused(std::format("{}: the main thread did not load it (the editor is going away)", path));
			if (failed) std::rethrow_exception(failed);
		}

		std::shared_ptr<res::resource_entry> load_from(const res::tag& tag, std::string_view text) const
		{
			const auto* first = reinterpret_cast<const std::byte*>(text.data());
			const std::vector<std::byte> bytes(first, first + text.size());
			res::res_deps deps;
			for (res::res_dep& dep : m_adapter.collect_dependencies(tag, bytes)) {
				auto parent = m_context.resources.require_sync<desc::desc_base>(dep.target).get_sync();
				if (!parent) throw std::runtime_error(std::format("its parent '{}' does not load", dep.target.view()));
				deps.add(std::move(dep), parent);
			}
			auto loaded = m_adapter.deserialize(tag, bytes, deps);
			if (!loaded) throw std::runtime_error("the engine returned nothing");
			return loaded;
		}

		const apply_context& m_context;
		migration_report& m_report;
		const std::vector<fs::path>& m_content_roots;
		std::int64_t m_resource_meta_version;
		std::vector<std::string>& m_originals;
		project_writer m_write;
		core::desc::desc_adapter_t m_adapter;
		project_assets m_assets;
		// The step that runs, for the messages.
		std::string m_step;
		// By key_of: what this migration wrote so far; deleted files are only in m_removed.
		std::map<std::string, written_file> m_current;
		std::set<std::string> m_removed;
		// What the steps of the phase that runs wrote or created, for the check after it.
		std::set<std::string> m_step_touched;
		// Written since the engine last loaded: evicted from the cache before it loads again (evict_written).
		std::vector<res::tag> m_stale;
		// A create that was refused could not take its entry out of the journal on the disk; empty otherwise.
		std::string m_journal_error;
	};

	// project.snkproj changed after the migration (a later migration, an edit by hand): only what this migration
	// stamped goes back - engine_version, migrated_with, its own steps out of applied_steps, and format_version if
	// engine.manifest_format raised it. Every other key stays as it is now. Throws with the reason.
	std::string unstamped_manifest(std::string_view now_text, std::string_view backup_text, const std::vector<std::string>& steps)
	{
		boost::system::error_code error;
		json::value now = json::parse(now_text, error, {}, parse_options());
		if (error || !now.is_object()) throw std::runtime_error("project.snkproj is not a JSON object now");
		const json::value before = json::parse(backup_text, error, {}, parse_options());
		if (error || !before.is_object()) throw std::runtime_error("the backup of project.snkproj is not a JSON object");
		json::object& manifest = now.as_object();
		const json::object& original = before.as_object();
		const auto restore = [&](std::string_view key) {
			if (const json::value* was = original.if_contains(key)) {
				manifest[key] = *was;
			} else {
				manifest.erase(key);
			}
		};
		restore("engine_version");
		restore("migrated_with");
		if (std::ranges::find(steps, "engine.manifest_format") != steps.end()) restore("format_version");

		const json::value* had = original.if_contains("applied_steps");
		const auto had_step = [had](const json::value& id) {
			return had && had->is_array() && std::ranges::find(had->as_array(), id) != had->as_array().end();
		};
		if (json::value* applied = manifest.if_contains("applied_steps"); applied && applied->is_array()) {
			json::array kept;
			for (const json::value& id : applied->as_array()) {
				const bool ours = id.is_string() && std::ranges::find(steps, std::string_view(id.as_string())) != steps.end();
				if (!ours || had_step(id)) kept.push_back(id);
			}
			if (kept.empty() && !had) {
				manifest.erase("applied_steps");
			} else {
				*applied = std::move(kept);
			}
		}
		return prj::to_indented_json(now);
	}

	// Puts back every file the failed migration may have written and deletes what it created and is unchanged (a changed
	// one is kept, named in `warnings`); the errors, empty when the project is as it was.
	std::string roll_back(const fs::path& root, const project_writer& write, const migration_report& report,
		const std::vector<std::string>& originals, const std::vector<fs::path>& content_roots, std::vector<std::string>& warnings)
	{
		std::string errors;
		const auto add = [&errors](const std::string& error) { errors += (errors.empty() ? "" : "; ") + error; };
		for (std::size_t i = 0; i < report.files.size(); ++i) {
			const applied_file& file = report.files[i];
			if (file.hash_after.empty()) continue;
			if (auto error = restore_file(root, write, file.path, file.hash_before, file.hash_after, originals[i], true)) add(*error);
		}
		for (std::size_t i = 0; i < report.created_files.size(); ++i) {
			const std::string& created = report.created_files[i];
			if (auto error = created_file_error(created, content_roots)) {
				add(*error);
			} else if (auto removed = remove_if_unchanged(root, created, report.created_checks[i], warnings)) {
				add(*removed);
			}
		}
		return errors;
	}
}

std::string_view prj::migration::to_string(migration_status status)
{
	switch (status) {
	case migration_status::in_progress: return "in_progress";
	case migration_status::ok: return "ok";
	case migration_status::partial: return "partial";
	case migration_status::rolled_back: return "rolled_back";
	case migration_status::rollback_failed: return "rollback_failed";
	}
	return "in_progress";
}

std::string prj::migration::plan_refusal(const migration_plan& plan)
{
	const manifest_state& manifest = plan.scan.manifest;
	if (manifest.kind == file_class::newer || manifest.kind == file_class::invalid) {
		return std::format("project.snkproj: {} {}", to_string(manifest.kind), journal_path_text(manifest.reason));
	}
	if (!plan.force) {
		for (const scanned_file& file : plan.scan.files) {
			if (file.kind == file_class::invalid) {
				return std::format("{}: {} {} (--force leaves it as it is)", journal_path_text(file.path), to_string(file.kind), journal_path_text(file.reason));
			}
		}
	}
	return plan.refused;
}

std::optional<std::string> prj::migration::content_roots_refusal(const std::vector<fs::path>& content_roots)
{
	if (auto why = content_roots_error(content_roots)) {
		return std::format("project.snkproj: {}; a migration of it could not be rolled back", *why);
	}
	return std::nullopt;
}

std::vector<prj::migration::skipped_file> prj::migration::skipped_by(const migration_plan& plan)
{
	std::vector<skipped_file> skipped;
	for (const scanned_file& file : plan.scan.files) {
		const bool left = file.kind == file_class::unknown_type || file.kind == file_class::newer
			|| (file.kind == file_class::invalid && plan.force);
		if (left) {
			skipped.push_back(skipped_file{ file.path, file.kind, file.reason, file.unknown_types });
		} else if (!file.geometry_left.empty()) {
			skipped.push_back(skipped_file{ file.path, file.kind, "its geometry stays in JSON arrays: " + file.geometry_left, {} });
		} else if (!file.clips_left.empty()) {
			skipped.push_back(skipped_file{ file.path, file.kind, file.clips_left, {} });
		}
	}
	return skipped;
}

std::string prj::migration::report_text(const migration_report& report)
{
	return report_markdown(report);
}

json::object prj::migration::report_to_json(const migration_report& report)
{
	return report_json(report);
}

prj::migration::apply_outcome prj::migration::apply_migration(const migration_plan& plan, const apply_context& context)
{
	apply_outcome outcome;
	migration_report& report = outcome.report;

	const manifest_state& manifest = plan.scan.manifest;
	if (std::string why = plan_refusal(plan); !why.empty()) {
		outcome.refused = std::move(why);
		return outcome;
	}
	report.skipped = skipped_by(plan);
	if (const int steps_to = context.descs.current_version(res::asset_meta_type); steps_to != plan.resource_meta_version) {
		outcome.refused = std::format("the steps of {} lead to version {}, but the engine reads version {}", res::asset_meta_type, steps_to,
			plan.resource_meta_version);
		return outcome;
	}
	for (const planned_project_step& step : plan.project_steps) {
		if (!context.project_steps || !context.project_steps->find(step.id)) {
			outcome.refused = std::format("project step '{}' is not registered", step.id);
			return outcome;
		}
	}
	report.created = utc_now();
	report.engine_before = manifest.engine_version;
	report.engine_after = prj::to_string(prj::current_engine_version());
	if (plan.empty()) {
		// Nothing left for a later run is nothing to report as unfinished.
		report.status = plan.completes() ? migration_status::ok : migration_status::partial;
		return outcome;
	}

	const prj::manifest_result loaded_manifest = prj::load_manifest(context.root);
	if (!loaded_manifest.data) {
		outcome.refused = "project.snkproj cannot be read";
		return outcome;
	}
	const std::vector<fs::path>& content_roots = loaded_manifest.data->content_roots;
	// Again here: the manifest may have changed since the plan.
	if (auto why = content_roots_refusal(content_roots)) {
		outcome.refused = std::move(*why);
		return outcome;
	}

	std::vector<std::string> originals;
	try {
		for (const file_plan& planned : plan.files) {
			if (!is_plain_relative(planned.path)) throw std::runtime_error(std::format("'{}' is not a relative path inside the project", planned.path));
			applied_file file;
			file.path = planned.path;
			file.steps = planned.steps;
			file.warnings = planned.warnings;
			originals.push_back(read_or_throw(context.root, planned.path));
			file.hash_before = hash_of(originals.back());
			report.files.push_back(std::move(file));
		}
		// Last: it is written after the post steps, and is in the backup and the journal as any other file.
		applied_file manifest_file;
		manifest_file.path = std::string(k_manifest_path);
		originals.push_back(read_or_throw(context.root, manifest_file.path));
		manifest_file.hash_before = hash_of(originals.back());
		report.files.push_back(std::move(manifest_file));
	} catch (const std::exception& e) {
		outcome.refused = e.what();
		report.files.clear();
		return outcome;
	}

	applier apply(context, report, content_roots, plan.resource_meta_version, originals, plan.read_only_layers);
	report.status = migration_status::in_progress;
	const auto make_id = context.make_id ? context.make_id : std::function<std::string()>{ default_id };
	const std::string base_id = make_id();
	if (!is_plain_relative(base_id) || base_id.find('/') != std::string::npos) {
		outcome.refused = std::format("'{}' cannot name a migration", base_id);
		return outcome;
	}
	for (int suffix = 1;; ++suffix) {
		report.id = suffix == 1 ? base_id : std::format("{}-{}", base_id, suffix);
		report.backup = std::format("{}/{}/backup", k_migrations_dir, report.id);
		std::string error;
		const create_result created = create_new_file(context.root, apply.journal_path(), apply.journal_text(), error);
		if (created == create_result::created) break;
		if (created == create_result::failed || suffix == 1000) {
			outcome.refused = std::format("the journal cannot be written: {}", error);
			report.id.clear();
			report.backup.clear();
			return outcome;
		}
	}

	{
		watch_pause watch{ context.pause_watch, context.resume_watch };
		try {
			for (std::size_t i = 0; i < report.files.size(); ++i) {
				apply.put(report.backup + "/" + report.files[i].path, originals[i]);
			}
			watch.pause();
			json::value manifest_json = json::parse(originals.back(), {}, parse_options());
			if (!manifest_json.is_object()) throw std::runtime_error("project.snkproj: the root is not a JSON object");

			const std::size_t planned_files = plan.files.size();
			stop_at(context, apply_checkpoint::file);
			apply.run_project_steps(plan, project_phase::pre, manifest_json.as_object(), planned_files);
			for (std::size_t i = 0; i < planned_files; ++i) {
				stop_at(context, apply_checkpoint::file);
				const std::optional<std::string> input = apply.input_of(i);
				if (!input) continue;
				applied_file& file = report.files[i];
				std::string text = apply.form_of(file, *input);
				file.hash_after = hash_of(text);
				apply.journal();
				apply.put(file.path, text);
				apply.check(file, text);
				apply.wrote(file.path, std::move(text));
			}
			stop_at(context, apply_checkpoint::post_steps);
			apply.run_project_steps(plan, project_phase::post, manifest_json.as_object(), planned_files);
			// The point of no return: what follows is the write of project.snkproj and its check.
			stop_at(context, apply_checkpoint::commit);

			applied_file& manifest_file = report.files.back();
			const bool complete = plan.completes();
			const std::string text = apply.manifest_form(manifest_file, manifest_json.as_object(), complete);
			manifest_file.hash_after = hash_of(text);
			apply.journal();
			apply.put(manifest_file.path, text);
			apply.check_manifest(manifest_file, text, complete);
			report.status = report.skipped.empty() ? migration_status::ok : migration_status::partial;
		} catch (const std::exception& e) {
			report.error = e.what();
			egLOG_ERROR("project/migrate", "migration {} failed, rolling back: {}", report.id, report.error);
			std::vector<std::string> warnings;
			const std::string restore_errors = roll_back(context.root, apply.writer(), report, originals, content_roots, warnings);
			for (const std::string& warning : warnings) egLOG_WARN("project/migrate", "migration {}: {}", report.id, warning);
			report.rollback_warnings = std::move(warnings);
			if (restore_errors.empty()) {
				report.status = migration_status::rolled_back;
			} else {
				report.status = migration_status::rollback_failed;
				report.error += "; the rollback failed: " + restore_errors;
				egLOG_ERROR("project/migrate", "migration {}: the rollback failed: {}", report.id, restore_errors);
			}
		}
	}

	if (!report.backup.empty()) {
		const tree_size backup = size_of_tree(context.root / fs_paths::path_from_utf8(report.backup));
		report.backup_bytes = backup.bytes;
		report.backup_files = backup.files;
	}
	try {
		apply.journal();
	} catch (const std::exception& e) {
		egLOG_ERROR("project/migrate", "{}", e.what());
	}
	apply.write_report_md();
	return outcome;
}

prj::migration::tree_size prj::migration::size_of_tree(const fs::path& folder)
{
	tree_size size;
	std::error_code ec;
	if (!fs::is_directory(fs::symlink_status(folder, ec))) return size;
	for (fs::recursive_directory_iterator it(folder, fs::directory_options::none, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code entry_error;
		if (!fs::is_regular_file(it->symlink_status(entry_error))) continue;
		const std::uintmax_t bytes = it->file_size(entry_error);
		if (entry_error) continue;
		size.bytes += bytes;
		++size.files;
	}
	return size;
}

std::string prj::migration::size_text(std::uintmax_t bytes)
{
	if (bytes < 1024) return std::format("{} B", bytes);
	constexpr std::array<std::string_view, 3> units{ "KiB", "MiB", "GiB" };
	double value = static_cast<double>(bytes) / 1024.0;
	std::size_t unit = 0;
	// 1023.95 and up would print as "1024.0" of this unit.
	while (value >= 1023.95 && unit + 1 < units.size()) {
		value /= 1024.0;
		++unit;
	}
	return std::format("{:.1f} {}", value, units[unit]);
}

std::string prj::migration::journal_hash(std::string_view bytes)
{
	return hash_of(bytes);
}

std::vector<std::string> prj::migration::unfinished_migrations(const fs::path& root)
{
	std::vector<std::string> ids;
	std::error_code ec;
	const fs::path dir = root / fs_paths::path_from_utf8(k_migrations_dir);
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code status_error;
		if (!fs::is_directory(it->symlink_status(status_error))) continue;
		const std::string id = fs_paths::utf8_of(it->path().filename());
		const prj::project_file_text text = prj::read_project_file(root, fs_paths::path_from_utf8(std::format("{}/{}/report.json", k_migrations_dir, id)));
		if (!text.exists || !text.error.empty()) continue;
		boost::system::error_code error;
		const json::value journal = json::parse(text.text, error, {}, parse_options());
		if (error || !journal.is_object()) continue;
		const json::value* status = journal.as_object().if_contains("status");
		if (!status || !status->is_string()) continue;
		if (status->as_string() == to_string(migration_status::in_progress) || status->as_string() == to_string(migration_status::rollback_failed)) {
			ids.push_back(id);
		}
	}
	std::ranges::sort(ids);
	return ids;
}

std::vector<prj::migration::migration_folder> prj::migration::migration_folders(const fs::path& root)
{
	// A hand-edited 9999-99-99T99:99:99Z would sort as the newest and push a real migration out of --keep.
	const auto is_utc_stamp = [](std::string_view text) {
		constexpr std::string_view pattern = "dddd-dd-ddTdd:dd:ddZ";
		if (text.size() != pattern.size()) return false;
		for (std::size_t i = 0; i < pattern.size(); ++i) {
			if (pattern[i] == 'd' ? (text[i] < '0' || text[i] > '9') : text[i] != pattern[i]) return false;
		}
		const auto number = [text](std::size_t at, std::size_t digits) {
			unsigned value = 0;
			for (std::size_t i = at; i < at + digits; ++i) value = value * 10 + static_cast<unsigned>(text[i] - '0');
			return value;
		};
		const std::chrono::year_month_day date{ std::chrono::year{ static_cast<int>(number(0, 4)) }, std::chrono::month{ number(5, 2) },
			std::chrono::day{ number(8, 2) } };
		return date.ok() && number(11, 2) < 24 && number(14, 2) < 60 && number(17, 2) < 60;
	};
	std::vector<migration_folder> folders;
	std::error_code ec;
	const fs::path dir = root / fs_paths::path_from_utf8(k_migrations_dir);
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code status_error;
		if (!fs::is_directory(it->symlink_status(status_error))) continue;
		migration_folder& folder = folders.emplace_back();
		folder.id = fs_paths::utf8_of(it->path().filename());
		const prj::project_file_text text = prj::read_project_file(root, fs_paths::path_from_utf8(std::format("{}/{}/report.json", k_migrations_dir, folder.id)));
		if (!text.exists) {
			folder.problem = "it has no report.json";
			continue;
		}
		if (!text.error.empty()) {
			folder.problem = std::format("its report.json cannot be read: {}", text.error);
			continue;
		}
		boost::system::error_code error;
		const json::value journal = json::parse(text.text, error, {}, parse_options());
		if (error || !journal.is_object()) {
			folder.problem = "its report.json is not a JSON object";
			continue;
		}
		const json::value* status = journal.as_object().if_contains("status");
		if (status && status->is_string()) folder.status = std::string(status->as_string());
		const json::value* created = journal.as_object().if_contains("created");
		if (created && created->is_string()) folder.created = std::string(created->as_string());
		if (auto why = journal_format_error(journal.as_object())) {
			folder.problem = std::format("its report.json cannot be read: {}", *why);
		} else if (folder.status.empty()) {
			folder.problem = "its report.json has no status";
		} else if (!is_utc_stamp(folder.created)) {
			folder.problem = "its report.json has no created time of the form 2026-01-31T12:00:00Z";
		}
	}
	std::ranges::sort(folders, {}, &migration_folder::id);
	return folders;
}

std::string prj::migration::journal_path_text(std::string_view path)
{
	return text_escape::escaped_text(path, k_max_shown_path_bytes);
}

std::optional<std::string> prj::migration::parse_journal_paths(const json::object& journal, journal_paths& paths)
{
	paths = {};
	if (auto why = journal_format_error(journal)) return why;
	if (const json::value* backup = journal.if_contains("backup"); backup && backup->is_string()) paths.backup = std::string(backup->as_string());
	if (const json::value* list = journal.if_contains("files"); list && list->is_array()) {
		const json::array& files = list->as_array();
		for (std::size_t i = 0; i < files.size(); ++i) {
			const json::value& item = files[i];
			if (!item.is_object()) return std::format("files[{}] is not an object", i);
			const json::value* path = item.as_object().if_contains("path");
			paths.files.push_back(path && path->is_string() ? std::string(path->as_string()) : std::string{});
		}
	}
	const json::value* list = journal.if_contains("created_files");
	if (!list) return std::nullopt;
	if (!list->is_array()) return std::string("its created_files is not a list");
	// A path without its hash is only a format 1 entry: in a newer journal it would be deleted unchecked.
	const bool hashed_format = journal.if_contains("journal_format") != nullptr;
	// Skipped, an entry would be a file the rollback leaves without a word: every one reads or the journal is refused.
	std::map<std::string, std::size_t> seen;
	const json::array& entries = list->as_array();
	for (std::size_t i = 0; i < entries.size(); ++i) {
		const json::value& item = entries[i];
		std::string path;
		created_check check;
		if (item.is_string()) {
			if (hashed_format) return std::format("created_files[{}] is a path without its hash_after and size_after", i);
			path = std::string(item.as_string());
		} else if (item.is_object()) {
			const json::object& entry = item.as_object();
			const json::value* given = entry.if_contains("path");
			if (!given || !given->is_string()) return std::format("created_files[{}] has no string path", i);
			path = std::string(given->as_string());
			const json::value* hash = entry.if_contains("hash_after");
			if (!hash || !hash->is_string() || !is_hash_text(hash->as_string())) {
				return std::format("created file '{}' has no hash_after of 16 hex digits", journal_path_text(path));
			}
			check.hash = std::string(hash->as_string());
			const json::value* size = entry.if_contains("size_after");
			const std::optional<std::uint64_t> bytes = size ? whole_number(*size) : std::nullopt;
			if (!bytes) return std::format("created file '{}' has no size_after that is a whole number", journal_path_text(path));
			check.size = *bytes;
		} else {
			return std::format("created_files[{}] is neither a path nor an object {{path, hash_after, size_after}}", i);
		}
		const std::string key = res::asset_name_key(path, res::asset_names_case_insensitive);
		if (const auto found = seen.find(key); found != seen.end()) {
			const created_check& first = paths.created_checks[found->second];
			if (first.hash != check.hash || first.size != check.size) {
				return std::format("created file '{}' is listed twice with another hash or size", journal_path_text(path));
			}
			continue;
		}
		seen.emplace(key, paths.created.size());
		paths.created.push_back(std::move(path));
		paths.created_checks.push_back(std::move(check));
	}
	return std::nullopt;
}

std::optional<std::string> prj::migration::check_journal_paths(const fs::path& root, std::string_view id, const journal_paths& journal)
{
	if (!is_plain_relative(id) || id.find('/') != std::string_view::npos) {
		return std::format("'{}' does not name a migration", journal_path_text(id));
	}
	// Exactly what apply_migration writes: a journal may not point the backup at another folder of the project.
	const std::string backup = std::format("{}/{}/backup", k_migrations_dir, id);
	if (journal.backup != backup) return std::format("the backup '{}' is not {}", journal_path_text(journal.backup), journal_path_text(backup));
	std::error_code ec;
	if (!fs::is_directory(root, ec)) return std::string("the project root is not a folder");
	// Every folder down to the migration's own, looked at without following a link: a link there would lead the backup
	// reads (and the journal's writes) out of the project.
	fs::path folder = root;
	for (const fs::path& part : fs_paths::path_from_utf8(std::format("{}/{}", k_migrations_dir, id))) {
		folder /= part;
		const fs::file_status status = fs::symlink_status(folder, ec);
		if (ec || !fs::is_directory(status)) {
			return std::format("{}/{} is not a folder of the project (it is missing, a link or a file)", k_migrations_dir, journal_path_text(id));
		}
	}

	// The content roots come from the backup's manifest when the migration wrote project.snkproj (the current one may be
	// what broke), else from the current one.
	const bool restores_manifest = std::ranges::find(journal.files, k_manifest_path) != journal.files.end();
	const std::string saved_manifest = backup + "/" + std::string(k_manifest_path);
	std::string source = saved_manifest;
	std::optional<prj::manifest> manifest = restores_manifest ? manifest_at(root, saved_manifest) : std::nullopt;
	if (!manifest) {
		source = std::string(k_manifest_path);
		manifest = manifest_at(root, source);
	}
	if (!manifest) {
		return std::format("{} does not read as a manifest{}, so the content roots are unknown; restore the files by hand from {}",
			k_manifest_path, restores_manifest ? std::format(", nor does {}", journal_path_text(saved_manifest)) : std::string{}, journal_path_text(backup));
	}
	const std::vector<std::string> reserved = reserved_top_names();
	if (auto error = content_roots_error(manifest->content_roots)) return std::format("{} ({})", *error, journal_path_text(source));
	for (const std::string& path : journal.files) {
		if (auto error = journal_path_error(path, true, manifest->content_roots, reserved)) return error;
	}
	for (const std::string& path : journal.created) {
		if (auto error = journal_path_error(path, false, manifest->content_roots, reserved)) return std::format("created file {}", *error);
	}
	return std::nullopt;
}

std::optional<std::string> prj::migration::check_journal(const fs::path& root, std::string_view id)
{
	if (!is_plain_relative(id) || id.find('/') != std::string_view::npos) return std::format("'{}' does not name a migration", journal_path_text(id));
	const prj::project_file_text text = prj::read_project_file(root, fs_paths::path_from_utf8(std::format("{}/{}/report.json", k_migrations_dir, id)));
	if (!text.exists || !text.error.empty()) return std::format("migration {} has no journal{}", journal_path_text(id), text.error.empty() ? "" : ": " + journal_path_text(text.error));
	boost::system::error_code error;
	const json::value journal = json::parse(text.text, error, {}, parse_options());
	if (error || !journal.is_object()) return std::format("the journal of migration {} cannot be read", journal_path_text(id));
	journal_paths paths;
	if (auto why = parse_journal_paths(journal.as_object(), paths)) return std::format("the journal of migration {}: {}", journal_path_text(id), *why);
	return check_journal_paths(root, id, paths);
}

std::optional<std::string> prj::migration::rollback_migration(const fs::path& root, std::string_view id, const rollback_context& context)
{
	const std::string shown_id = journal_path_text(id);
	if (!is_plain_relative(id) || id.find('/') != std::string_view::npos) return std::format("'{}' does not name a migration", shown_id);
	const project_writer writer = context.write ? context.write : project_writer{ default_write };
	const std::string journal_path = std::format("{}/{}/report.json", k_migrations_dir, id);
	const prj::project_file_text text = prj::read_project_file(root, fs_paths::path_from_utf8(journal_path));
	if (!text.exists || !text.error.empty()) return std::format("migration {} has no journal{}", shown_id, text.error.empty() ? "" : ": " + journal_path_text(text.error));
	if (!context.journal_hash.empty() && hash_of(text.text) != context.journal_hash) {
		return std::format("the journal of migration {} changed since it was checked, nothing was written", shown_id);
	}
	boost::system::error_code error;
	json::value journal = json::parse(text.text, error, {}, parse_options());
	if (error || !journal.is_object()) return std::format("the journal of migration {} cannot be read", shown_id);
	json::object& object = journal.as_object();
	const auto string_of = [](const json::object& from, std::string_view key) {
		const json::value* value = from.if_contains(key);
		return value && value->is_string() ? std::string(value->as_string()) : std::string{};
	};
	journal_paths named;
	if (auto why = parse_journal_paths(object, named)) {
		return std::format("migration {} cannot be rolled back, nothing was written: its journal: {}", shown_id, *why);
	}
	if (auto why = check_journal_paths(root, id, named)) {
		return std::format("migration {} cannot be rolled back, nothing was written: {}", shown_id, *why);
	}
	const std::string& backup = named.backup;

	std::vector<std::string> project_steps;
	if (const json::value* list = object.if_contains("project_steps"); list && list->is_array()) {
		for (const json::value& item : list->as_array()) {
			if (item.is_string()) project_steps.emplace_back(item.as_string());
		}
	}

	// unstamp: project.snkproj changed after the migration; only its stamp goes back (unstamped_manifest).
	struct entry { std::string path; std::string hash_before; std::string hash_after; file_state state; bool unstamp = false; };
	std::vector<entry> files;
	std::vector<std::string> refused;
	if (const json::value* list = object.if_contains("files"); list && list->is_array()) {
		for (const json::value& item : list->as_array()) {
			if (!item.is_object()) continue;
			const json::object& file = item.as_object();
			entry next{ string_of(file, "path"), string_of(file, "hash_before"), string_of(file, "hash_after"), file_state::changed, false };
			if (next.hash_before.empty()) {
				refused.push_back(std::format("'{}' (no hash)", journal_path_text(next.path)));
				continue;
			}
			next.state = state_of(root, next.path, next.hash_before, next.hash_after);
			if (next.state == file_state::changed) {
				if (next.path == k_manifest_path && !next.hash_after.empty()) {
					next.unstamp = true;
				} else {
					refused.push_back(journal_path_text(next.path));
				}
			}
			files.push_back(std::move(next));
		}
	}
	// The new project.snkproj is worked out before anything is written, so a manifest that cannot be read refuses the
	// whole rollback.
	std::optional<std::string> unstamped;
	if (const auto manifest = std::ranges::find_if(files, &entry::unstamp); manifest != files.end()) {
		const prj::project_file_text now = prj::read_project_file(root, fs_paths::path_from_utf8(manifest->path), k_max_file_bytes);
		const prj::project_file_text saved = prj::read_project_file(root, fs_paths::path_from_utf8(backup + "/" + manifest->path), k_max_file_bytes);
		try {
			if (!now.error.empty()) throw std::runtime_error("project.snkproj cannot be read");
			if (!saved.exists || !saved.error.empty()) throw std::runtime_error("the backup of project.snkproj cannot be read");
			if (hash_of(saved.text) != manifest->hash_before) throw std::runtime_error("the backup of project.snkproj is not the original");
			// A missing or broken project.snkproj holds no edit worth keeping: the original goes back whole.
			if (!now.exists || !prj::parse_manifest(now.text).data) unstamped = saved.text;
			else unstamped = unstamped_manifest(now.text, saved.text, project_steps);
		} catch (const std::exception& e) {
			refused.push_back(std::format("{} ({})", manifest->path, e.what()));
		}
	}

	if (!refused.empty()) {
		std::string list;
		for (const std::string& path : refused) list += (list.empty() ? "" : ", ") + path;
		return std::format("migration {} cannot be rolled back, nothing was written: {}", shown_id, list);
	}

	// in_progress before the first write: a rollback that stops half way leaves the project for unfinished_migrations.
	const auto journal_as = [&](migration_status status) {
		object["status"] = std::string(to_string(status));
		return writer(root, fs_paths::path_from_utf8(journal_path), prj::to_indented_json(journal));
	};
	if (auto failed = journal_as(migration_status::in_progress)) return std::format("the journal cannot be written: {}", *failed);
	if (context.wrote) *context.wrote = true;

	std::vector<std::string> warnings;
	const auto roll_back_files = [&]() -> std::optional<std::string> {
		for (const entry& file : files) {
			if (file.unstamp) {
				if (auto failed = writer(root, fs_paths::path_from_utf8(file.path), *unstamped)) return std::format("{} not restored: {}", file.path, *failed);
				continue;
			}
			if (file.state != file_state::migrated) continue;
			const prj::project_file_text saved = prj::read_project_file(root, fs_paths::path_from_utf8(backup + "/" + file.path), k_max_file_bytes);
			if (!saved.exists || !saved.error.empty()) {
				return std::format("{}: the backup cannot be read{}", file.path, saved.error.empty() ? "" : ": " + saved.error);
			}
			if (auto failed = restore_file(root, writer, file.path, file.hash_before, file.hash_after, saved.text, false)) return failed;
		}
		for (std::size_t i = 0; i < named.created.size(); ++i) {
			if (auto failed = remove_if_unchanged(root, named.created[i], named.created_checks[i], warnings)) return failed;
		}
		return std::nullopt;
	};

	std::optional<std::string> failed;
	{
		watch_pause watch{ context.pause_watch, context.resume_watch };
		watch.pause();
		failed = roll_back_files();
	}
	// What this rollback kept replaces what an earlier run of it kept.
	if (warnings.empty()) {
		object.erase("rollback_warnings");
	} else {
		json::array kept;
		for (const std::string& warning : warnings) kept.push_back(json::string(warning));
		object["rollback_warnings"] = std::move(kept);
	}
	if (context.warnings) *context.warnings = warnings;
	if (failed) {
		object["error"] = *failed;
		if (auto journal_failed = journal_as(migration_status::rollback_failed)) {
			egLOG_ERROR("project/migrate", "the journal of {} cannot be written: {}", shown_id, *journal_failed);
		}
		return failed;
	}
	if (auto journal_failed = journal_as(migration_status::rolled_back)) return std::format("the journal cannot be written: {}", *journal_failed);
	return std::nullopt;
}
