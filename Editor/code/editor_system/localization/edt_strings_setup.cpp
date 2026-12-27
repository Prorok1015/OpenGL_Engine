#include "edt_strings_setup.h"
#include "../controller/edt_desc_file_commands.h"
#include "../controller/edt_document_creator.h"

#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/platform/plt_beneath.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_pretty_json.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization.h>

#include <boost/json.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	constexpr std::string_view k_folder = "locale";

	bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
	char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
	char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

	bool same_code(std::string_view a, std::string_view b)
	{
		return std::ranges::equal(a, b, {}, lower, lower);
	}

	std::string_view string_of(const json::object& object, std::string_view key)
	{
		const json::value* found = object.if_contains(key);
		if (!found || !found->is_string()) return {};
		return std::string_view(found->as_string().data(), found->as_string().size());
	}

	std::optional<json::object> object_of(const std::vector<std::byte>& bytes)
	{
		boost::system::error_code ec;
		const json::value root = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec);
		if (ec || !root.is_object()) return std::nullopt;
		return root.as_object();
	}

	std::string check_name(const std::string& name)
	{
		return name.empty() ? std::string{ "give the language a name, as its menu shows it" } : std::string{};
	}

	// The table this action made, taken back only while it still is what was made.
	class made_table
	{
	public:
		made_table(const edt::strings_setup_ports& ports, res::tag tag) : m_ports(ports), m_tag(std::move(tag))
		{
			m_bytes = edt::read_desc_file(m_ports.resources, m_ports.descs, m_ports.layout(), m_tag).bytes;
		}

		void keep() { m_kept = true; }

		~made_table()
		{
			if (m_kept || m_bytes.empty()) return;
			try {
				remove();
			} catch (const std::exception& error) {
				egLOG_WARN("editor", "{} was made and could not be removed: {}", m_tag.string(), error.what());
			}
		}

	private:
		void remove()
		{
			const edt::desc_file_layout layout = m_ports.layout();
			if (edt::read_desc_file(m_ports.resources, m_ports.descs, layout, m_tag).bytes != m_bytes) return;
			platform::beneath::pinned_root root{ layout.top_layer() };
			const fs::path relative = fs_paths::path_from_utf8(m_tag.relative());
			// The label of the file, when the asset database made one meanwhile: there was none before, or the name was refused.
			const fs::path meta = fs_paths::path_from_utf8(fs_paths::utf8_of(relative.filename()) + std::string(res::asset_meta_suffix));
			std::error_code ec;
			if (fs::exists(fs::symlink_status(root.path() / relative.parent_path() / meta, ec))) {
				static_cast<void>(platform::beneath::remove_beneath(root, relative.parent_path(), meta, true));
			}
			if (const std::string error = platform::beneath::remove_beneath(root, relative.parent_path(), relative.filename(), true);
				!error.empty()) {
				egLOG_WARN("editor", "{} was made and could not be removed: {}", m_tag.string(), error);
			}
			m_ports.resources.signal_changed(m_tag);
		}

		const edt::strings_setup_ports& m_ports;
		res::tag m_tag;
		std::vector<std::byte> m_bytes;
		bool m_kept = false;
	};

	// The folder of the tables when this action made it, removed again if it is left empty.
	class made_folder
	{
	public:
		explicit made_folder(const fs::path& top_layer) : m_path(top_layer / k_folder) {}

		std::string make(const fs::path& top_layer)
		{
			std::error_code ec;
			const bool there = fs::exists(fs::symlink_status(m_path, ec));
			platform::beneath::pinned_root root{ top_layer };
			if (std::string error = platform::beneath::make_folders_beneath(root, fs::path(k_folder)); !error.empty()) return error;
			m_made = !there;
			return {};
		}

		void keep() { m_made = false; }

		~made_folder()
		{
			std::error_code ec;
			// Takes an empty folder only.
			if (m_made) fs::remove(m_path, ec);
		}

	private:
		fs::path m_path;
		bool m_made = false;
	};

	struct table_step
	{
		edt::strings_setup_result result;
		// Set when the table was made by this step.
		bool made = false;
	};

	table_step make_table(const edt::strings_setup_ports& ports, const std::string& code, bool connect_existing)
	{
		const res::tag tag = edt::strings_table_tag(code);
		if (ports.resources.exists(tag)) {
			const edt::desc_file_read read = edt::read_desc_file(ports.resources, ports.descs, ports.layout(), tag);
			if (!read.error.empty()) return { { read.error } };
			const std::optional<json::object> table = object_of(read.bytes);
			if (!table || string_of(*table, "__type") != "string_table_desc" || !same_code(string_of(*table, "language"), code)) {
				return { { std::format("{} is there already and is no table of '{}'", tag.string(), code) } };
			}
			if (!connect_existing) return { { {}, tag } };
			return {};
		}
		const edt::document_creator* creator = ports.creator ? ports.creator() : nullptr;
		if (!creator) return { { "the editor has no project open" } };
		const edt::document_creation made = creator->create(k_folder, "string_table_desc", std::format("ui.{}.strings", code),
			json::object{ { "language", code }, { "strings", json::object{} } });
		if (!made.ok()) return { { made.error } };
		return { {}, true };
	}

	// How the manifest names a table: {guid, path}, as a save writes a reference, else the next migration finds the
	// project outdated. The table gets its .resource here when the asset database has not made one yet.
	json::value table_reference(const edt::strings_setup_ports& ports, const res::tag& table)
	{
		const fs::path top_layer = ports.layout().top_layer();
		const fs::path relative = fs_paths::path_from_utf8(table.relative());
		fs::path meta = relative;
		meta += res::asset_meta_suffix;
		const auto reference = [&](const res::asset_id& id) -> json::value {
			return json::object{ { "guid", res::to_text(id) }, { "path", table.string() } };
		};
		if (const res::asset_meta_file there = res::read_asset_meta_file(top_layer, meta); there.meta) return reference(there.meta->guid);
		std::error_code ec;
		// A table of a lower layer is not the project's to label.
		if (!fs::is_regular_file(top_layer / relative, ec)) return json::value(table.string());

		res::asset_meta made;
		made.guid = res::generate_asset_id();
		const std::string text = res::write_asset_meta(made);
		platform::beneath::pinned_root root{ top_layer };
		platform::beneath::write_request request;
		request.folder = meta.parent_path();
		request.leaf = meta.filename();
		request.tmp_leaf = request.leaf;
		request.tmp_leaf += ".tmp";
		request.data = std::as_bytes(std::span<const char>(text.data(), text.size()));
		request.replace = false;
		request.tmp_path = top_layer / request.folder / request.tmp_leaf;
		if (const std::string error = platform::beneath::write_beneath(root, request); !error.empty()) {
			// The database may have written one meanwhile: that is the file's ID.
			if (const res::asset_meta_file there = res::read_asset_meta_file(top_layer, meta); there.meta) return reference(there.meta->guid);
			egLOG_WARN("editor", "the .resource of {} was not written: {}", table.string(), error);
			return json::value(table.string());
		}
		return reference(made.guid);
	}

	std::string write_blocker(const edt::strings_setup_ports& ports)
	{
		const edt::desc_file_layout layout = ports.layout();
		if (layout.write_blocker) {
			if (const std::optional<std::string> why = layout.write_blocker()) return *why;
		}
		return {};
	}
}

std::string edt::normalized_language_code(std::string_view code)
{
	if (code.empty() || code.size() > loc::k_max_language_code) return {};
	std::string out;
	out.reserve(code.size());
	std::size_t start = 0;
	for (std::size_t part = 0; start <= code.size(); ++part) {
		const std::size_t end = (std::min)(code.find('-', start), code.size());
		const std::string_view text = code.substr(start, end - start);
		const bool fits = part == 0 ? (text.size() == 2 || text.size() == 3) && std::ranges::all_of(text, is_letter)
			: !text.empty() && text.size() <= 8 && std::ranges::all_of(text, [](char c) { return is_letter(c) || (c >= '0' && c <= '9'); });
		if (!fits) return {};
		if (part > 0) out.push_back('-');
		for (std::size_t i = 0; i < text.size(); ++i) {
			const bool region = part > 0 && text.size() == 2;
			const bool script_head = part > 0 && text.size() == 4 && i == 0;
			out.push_back(region || script_head ? upper(text[i]) : lower(text[i]));
		}
		start = end + 1;
	}
	return out == loc::k_pseudo_language ? std::string{} : out;
}

res::tag edt::strings_table_tag(std::string_view code)
{
	return res::tag::make(std::format("{}/ui.{}.strings.desc", k_folder, code));
}

bool edt::has_localization(const res::resource_system& resources)
{
	return resources.exists(res::tag{ std::string(loc::k_manifest) });
}

edt::strings_setup_result edt::create_localization(const strings_setup_ports& ports, std::string_view code, const std::string& name,
	bool connect_existing)
{
	const std::string language = normalized_language_code(code);
	if (language.empty()) return { "a language code is like en, ru or pt-BR" };
	if (std::string why = check_name(name); !why.empty()) return { std::move(why) };
	if (std::string why = write_blocker(ports); !why.empty()) return { std::move(why) };
	const document_creator* creator = ports.creator ? ports.creator() : nullptr;
	if (!creator) return { "the editor has no project open" };
	// A manifest that is there and does not load is the person's to repair, never written over.
	if (has_localization(ports.resources)) return { "the project has res://locale/localization.desc already" };
	if (std::string why = creator->check(k_folder, "localization_desc", "localization"); !why.empty()) return { std::move(why) };

	const fs::path top_layer = ports.layout().top_layer();
	made_folder folder(top_layer);
	if (std::string why = folder.make(top_layer); !why.empty()) return { std::move(why) };
	table_step table = make_table(ports, language, connect_existing);
	if (!table.result.ok()) return table.result;
	const res::tag tag = strings_table_tag(language);
	std::optional<made_table> guard;
	if (table.made) guard.emplace(ports, tag);

	const json::object entry{ { "code", language }, { "name", name }, { "tables", json::array{ table_reference(ports, tag) } } };
	const document_creation manifest = creator->create(k_folder, "localization_desc", "localization",
		json::object{ { "base", language }, { "languages", json::array{ entry } } });
	if (!manifest.ok()) return { manifest.error };
	if (guard) guard->keep();
	folder.keep();
	return {};
}

edt::strings_setup_result edt::add_language(const strings_setup_ports& ports, std::string_view code, const std::string& name,
	bool connect_existing)
{
	const std::string language = normalized_language_code(code);
	if (language.empty()) return { "a language code is like en, ru or pt-BR" };
	if (std::string why = check_name(name); !why.empty()) return { std::move(why) };
	if (std::string why = write_blocker(ports); !why.empty()) return { std::move(why) };

	const res::tag manifest_tag{ std::string(loc::k_manifest) };
	if (ports.edited_elsewhere && ports.edited_elsewhere(manifest_tag)) {
		return { std::format("{} is open with unsaved changes: save or discard them first", loc::k_manifest) };
	}
	const desc_file_read before = read_desc_file(ports.resources, ports.descs, ports.layout(), manifest_tag);
	if (!before.error.empty()) return { before.error };
	if (!before.top_layer) return { std::format("{} is not a file of the project to write", loc::k_manifest) };
	std::optional<json::object> root = object_of(before.bytes);
	json::value* languages = root ? root->if_contains("languages") : nullptr;
	if (!root || (languages && !languages->is_array())) return { std::format("{} cannot be read", loc::k_manifest) };
	if (!languages) {
		if (root->if_contains("__parent")) {
			return { std::format("{} takes its languages from __parent: a list here would hide them, add the language there", loc::k_manifest) };
		}
		(*root)["languages"] = json::array{};
		languages = root->if_contains("languages");
	}
	for (const json::value& each : languages->as_array()) {
		if (each.is_object() && same_code(string_of(each.as_object(), "code"), language)) {
			return { std::format("the project has the language '{}' already", string_of(each.as_object(), "code")) };
		}
	}

	table_step table = make_table(ports, language, connect_existing);
	if (!table.result.ok()) return table.result;
	const res::tag tag = strings_table_tag(language);
	std::optional<made_table> guard;
	if (table.made) guard.emplace(ports, tag);

	languages->as_array().push_back(json::object{ { "code", language }, { "name", name }, { "tables", json::array{ table_reference(ports, tag) } } });
	if (read_desc_file(ports.resources, ports.descs, ports.layout(), manifest_tag).bytes != before.bytes) {
		return { std::format("{} changed on disk meanwhile: try again", loc::k_manifest) };
	}
	if (!ports.resources.store_sync(manifest_tag, res::pretty_json_bytes(json::value(std::move(*root))))) {
		return { std::format("{} could not be written", loc::k_manifest) };
	}
	ports.resources.signal_changed(manifest_tag);
	if (guard) guard->keep();
	return {};
}
