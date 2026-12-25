#include <snk/game/gs_user_settings_file.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/game/gs_settings.h>
#include <snk/project/prj_json_text.h>
#include <boost/json.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>
#include <utility>

namespace json = boost::json;

namespace {
	constexpr std::string_view k_type = "user_settings";
	constexpr std::int64_t k_version = 1;
	constexpr std::size_t k_max_values = 1024;
	constexpr std::string_view k_category = "config";

	std::string_view display(std::string_view source)
	{
		return source.empty() ? std::string_view{ "user settings" } : source;
	}

	std::string shortest(double number)
	{
		char buffer[64];
		const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
		return std::string(buffer, result.ptr);
	}

	bool valid_utf8(std::string_view text)
	{
		std::size_t i = 0;
		while (i < text.size()) {
			const unsigned char lead = static_cast<unsigned char>(text[i]);
			std::size_t length = 0;
			std::uint32_t code = 0;
			if (lead < 0x80) { length = 1; code = lead; }
			else if (lead >= 0xC2 && lead <= 0xDF) { length = 2; code = lead & 0x1F; }
			else if (lead >= 0xE0 && lead <= 0xEF) { length = 3; code = lead & 0x0F; }
			else if (lead >= 0xF0 && lead <= 0xF4) { length = 4; code = lead & 0x07; }
			else return false;
			if (i + length > text.size()) return false;
			for (std::size_t k = 1; k < length; ++k) {
				const unsigned char next = static_cast<unsigned char>(text[i + k]);
				if ((next & 0xC0) != 0x80) return false;
				code = (code << 6) | (next & 0x3F);
			}
			if ((length == 3 && (code < 0x800 || (code >= 0xD800 && code <= 0xDFFF))) || (length == 4 && (code < 0x10000 || code > 0x10FFFF))) return false;
			i += length;
		}
		return true;
	}

	std::optional<cfg::user_setting_kind> kind_of_json(const json::value& value)
	{
		switch (value.kind()) {
		case json::kind::bool_: return cfg::user_setting_kind::boolean;
		case json::kind::int64:
		case json::kind::uint64: return cfg::user_setting_kind::integer;
		case json::kind::double_: return cfg::user_setting_kind::real;
		case json::kind::string: return cfg::user_setting_kind::text;
		default: return std::nullopt;
		}
	}

	// Why `name` may not be set by the player's file; empty when it may.
	std::string refusal(std::string_view name)
	{
		if (name.starts_with("game/")) {
			return gs::game_settings::name_problem(name.substr(5));
		}
		if (cfg::user_setting_kind_of(name)) return {};
		return "not a setting of the game and not an engine variable open to the player";
	}

	// The text the configuration reads for `value`; nullopt (with `why`) when it does not fit.
	std::optional<std::string> text_of(std::string_view name, const json::value& value, std::string& why)
	{
		std::optional<std::string> text;
		switch (value.kind()) {
		case json::kind::bool_: text = value.as_bool() ? "true" : "false"; break;
		case json::kind::int64: text = std::to_string(value.as_int64()); break;
		case json::kind::uint64: text = std::to_string(value.as_uint64()); break;
		case json::kind::double_:
			if (!std::isfinite(value.as_double())) {
				why = "not a finite number";
				return std::nullopt;
			}
			text = shortest(value.as_double());
			break;
		case json::kind::string:
			text = std::string{ value.as_string() };
			if (const std::string problem = gs::user_setting_text_problem(*text); !problem.empty()) {
				why = problem;
				return std::nullopt;
			}
			break;
		default:
			why = "not a boolean, a number or a string";
			return std::nullopt;
		}
		if (const auto kind = cfg::user_setting_kind_of(name)) {
			const auto given = kind_of_json(value);
			const bool fits = given && (*given == *kind || (*kind == cfg::user_setting_kind::real && *given == cfg::user_setting_kind::integer));
			if (!fits) {
				why = "not the kind of value the variable takes";
				return std::nullopt;
			}
		}
		return text;
	}

	// A value written as the JSON type of its kind; with no kind, as what its text round-trips as.
	json::value json_of(const gs::user_setting_value& entry)
	{
		const std::string& text = entry.text;
		const auto as_whole = [&]() -> std::optional<json::value> {
			std::int64_t whole = 0;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), whole);
			if (result.ec == std::errc{} && result.ptr == text.data() + text.size() && std::to_string(whole) == text) return json::value(whole);
			return std::nullopt;
		};
		const auto as_real = [&]() -> std::optional<json::value> {
			double real = 0.0;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), real);
			if (result.ec == std::errc{} && result.ptr == text.data() + text.size() && std::isfinite(real)) return json::value(real);
			return std::nullopt;
		};
		using kind = cfg::user_setting_kind;
		if (entry.kind) {
			switch (*entry.kind) {
			case kind::boolean: if (text == "true" || text == "false") return text == "true"; break;
			case kind::integer: if (const auto whole = as_whole()) return *whole; break;
			case kind::real: if (const auto real = as_real()) return *real; break;
			case kind::text: return json::string(text);
			}
			return json::string(text);
		}
		if (text == "true" || text == "false") return text == "true";
		if (const auto whole = as_whole()) return *whole;
		if (const auto real = as_real(); real && shortest(real->as_double()) == text) return *real;
		return json::string(text);
	}
}

std::string gs::user_setting_text_problem(std::string_view text)
{
	if (text.size() > k_max_user_setting_text_bytes) return std::format("a text over {} bytes", k_max_user_setting_text_bytes);
	if (!valid_utf8(text)) return "a text that is not valid UTF-8";
	return {};
}

gs::user_settings_document gs::parse_user_settings(std::string_view text, std::string_view source, const desc::desc_system* descs,
	user_file_state& state)
{
	user_settings_document result;
	state = user_file_state::usable;
	const std::string_view file = display(source);
	if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
	boost::system::error_code error;
	json::value root = json::parse(text, error);
	json::object* document = error ? nullptr : root.if_object();
	const json::value* type = document ? document->if_contains("__type") : nullptr;
	if (!document || !type || !type->is_string() || type->as_string() != k_type) {
		egLOG_WARN(k_category, "{}: not a {} document, the settings of the project stay", file, k_type);
		state = user_file_state::unreadable;
		return result;
	}
	const std::int64_t supported = descs ? descs->current_version(k_type) : k_version;
	if (const json::value* version = document->if_contains("__version"); version && version->is_int64() && version->as_int64() > supported) {
		egLOG_WARN(k_category, "{}: '{}' is version {}, newer than the version {} this engine reads; the file is not written over",
			file, k_type, version->as_int64(), supported);
		state = user_file_state::newer;
		return result;
	}
	std::string problem;
	if (descs) {
		problem = descs->upgrade_in_memory(*document, file);
	} else if (const json::value* version = document->if_contains("__version"); version && !(version->is_int64() && version->as_int64() == k_version)) {
		problem = std::format("{}: '{}' is version {}, not the version {} this engine reads", file, k_type, json::serialize(*version), k_version);
	}
	if (!problem.empty()) {
		egLOG_WARN(k_category, "{}", problem);
		state = user_file_state::unreadable;
		return result;
	}
	const json::value* values = document->if_contains("values");
	const json::object* object = values ? values->if_object() : nullptr;
	if (!object) return result;
	if (object->size() > k_max_values) {
		egLOG_WARN(k_category, "{}: /values: {} values, only the first {} are read", file, object->size(), k_max_values);
	}
	std::size_t read = 0;
	for (const auto& entry : *object) {
		const std::string name{ entry.key() };
		const json::value& value = entry.value();
		if (read++ >= k_max_values) {
			result.kept.push_back({ name, json::serialize(value) });
			continue;
		}
		if (const std::string why = refusal(name); !why.empty()) {
			egLOG_WARN(k_category, "{}: /values/{}: {}, ignored", file, name, why);
			result.kept.push_back({ name, json::serialize(value) });
			continue;
		}
		std::string why;
		if (auto text_value = text_of(name, value, why)) {
			result.values.push_back({ name, std::move(*text_value), kind_of_json(value) });
		} else {
			egLOG_WARN(k_category, "{}: /values/{}: {}, ignored", file, name, why);
			result.kept.push_back({ name, json::serialize(value) });
		}
	}
	return result;
}

std::string gs::write_user_settings(const user_settings_document& document)
{
	// The values first: a reader takes the first 1024 entries, and what this build uses must not be pushed out by what it keeps.
	json::object entries;
	for (const user_setting_value& value : document.values) {
		if (const std::string problem = user_setting_text_problem(value.text); !problem.empty()) {
			egLOG_WARN(k_category, "{}: {}, not written", value.name, problem);
			continue;
		}
		entries[value.name] = json_of(value);
	}
	for (const user_setting_extra& extra : document.kept) {
		if (entries.contains(extra.name)) continue;
		boost::system::error_code error;
		json::value value = json::parse(extra.json, error);
		if (!error) entries[extra.name] = std::move(value);
	}
	json::object root;
	root["__type"] = json::string(k_type);
	root["__version"] = k_version;
	root["values"] = std::move(entries);
	return json::serialize(root);
}

std::string gs::user_settings_version_problem(const desc::desc_system& descs)
{
	const int steps = descs.current_version(k_type);
	if (steps == k_version) return {};
	return std::format("'{}' is written at version {}, but its migration steps lead to version {}: raise the version with its step",
		k_type, k_version, steps);
}

gs::user_settings_document gs::load_user_settings(const std::filesystem::path& file, const desc::desc_system* descs, bool& keep_file)
{
	keep_file = false;
	const std::string name = fs_paths::utf8_of(file);
	const prj::project_file_location where = prj::project_file_location_of(file);
	const prj::project_file_text found = prj::read_project_file(where.root, where.relative, k_max_user_settings_file_bytes);
	if (!found.error.empty()) {
		std::error_code ec;
		const bool regular = std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec));
		if (regular && !ec && std::filesystem::file_size(file, ec) > k_max_user_settings_file_bytes && !ec) {
			egLOG_WARN(k_category, "{} is over {} bytes, no settings document", name, k_max_user_settings_file_bytes);
			keep_file = !move_user_file_aside(file, k_category);
			return {};
		}
		egLOG_WARN(k_category, "cannot read {}: {}; it is not written over", name, found.error);
		keep_file = true;
		return {};
	}
	if (!found.exists) return {};
	user_file_state state = user_file_state::usable;
	user_settings_document document = parse_user_settings(found.text, name, descs, state);
	if (state == user_file_state::newer) {
		keep_file = true;
	} else if (state == user_file_state::unreadable) {
		keep_file = !move_user_file_aside(file, k_category);
	}
	return document;
}

bool gs::save_user_settings(const std::filesystem::path& file, const user_settings_document& document)
{
	const std::string text = write_user_settings(document);
	if (text.size() > k_max_user_settings_file_bytes) {
		egLOG_WARN(k_category, "the settings of {} are {} bytes, over the {} the file may have: not written", fs_paths::utf8_of(file),
			text.size(), k_max_user_settings_file_bytes);
		return false;
	}
	std::error_code ec;
	if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
	const prj::project_file_location where = prj::project_file_location_of(file);
	if (const auto error = prj::write_project_file(where.root, where.relative, text)) {
		egLOG_WARN(k_category, "cannot write {}: {}", fs_paths::utf8_of(file), *error);
		return false;
	}
	return true;
}

struct gs::user_settings::impl {
	const desc::desc_system* descs = nullptr;
	std::filesystem::path file;
	bool kept = false;
	bool warned_kept = false;
	bool warned_no_file = false;
	std::uint64_t saved_revision = 0;
};

gs::user_settings::user_settings(const desc::desc_system* descs) : m_impl(std::make_unique<impl>())
{
	m_impl->descs = descs;
}

gs::user_settings::~user_settings()
{
	if (!m_impl->file.empty()) save_if_changed();
}

void gs::user_settings::set_file(std::filesystem::path file)
{
	m_impl->file = std::move(file);
	m_impl->kept = false;
	if (m_impl->file.empty()) return;
	const user_settings_document document = load_user_settings(m_impl->file, m_impl->descs, m_impl->kept);
	for (const user_setting_value& value : document.values) {
		if (value.kind && !cfg::user_setting_kind_of(value.name)) cfg::note_value_kind(value.name, *value.kind);
		cfg::set_layer_value(cfg::value_layer::user, value.name, value.text);
	}
	cfg::clear_user_layer_changes();
	m_impl->saved_revision = cfg::user_layer_revision();
}

bool gs::user_settings::save_if_changed()
{
	if (m_impl->file.empty()) {
		if (cfg::user_layer_changes().empty()) return true;
		if (!std::exchange(m_impl->warned_no_file, true)) {
			egLOG_WARN(k_category, "the player's settings are not saved: this host names no file for them");
		}
		return false;
	}
	if (cfg::user_layer_revision() == m_impl->saved_revision) return true;
	bool keep = false;
	user_settings_document document = load_user_settings(m_impl->file, m_impl->descs, keep);
	if (keep || m_impl->kept) {
		m_impl->kept = true;
		if (!std::exchange(m_impl->warned_kept, true)) {
			egLOG_WARN(k_category, "{} is not written over: it is newer, or could not be read or moved aside", fs_paths::utf8_of(m_impl->file));
		}
		return false;
	}
	std::error_code ec;
	const bool there = std::filesystem::exists(std::filesystem::symlink_status(m_impl->file, ec));
	const auto kind_of = [](const std::string& name) { return cfg::value_kind_of(name); };
	if (!there) {
		// Nothing to put the changes over: what this session holds is all there is.
		document.values.clear();
		for (const auto& [name, text] : cfg::user_layer_values()) document.values.push_back({ name, text, kind_of(name) });
	} else {
		for (const auto& [name, change] : cfg::user_layer_changes()) {
			std::erase_if(document.values, [&](const user_setting_value& value) { return value.name == name; });
			std::erase_if(document.kept, [&](const user_setting_extra& extra) { return extra.name == name; });
			if (change) document.values.push_back({ name, *change, kind_of(name) });
		}
	}
	if (!save_user_settings(m_impl->file, document)) return false;
	cfg::clear_user_layer_changes();
	m_impl->saved_revision = cfg::user_layer_revision();
	return true;
}

bool gs::user_settings::kept() const
{
	return m_impl->kept;
}

const std::filesystem::path& gs::user_settings::file() const
{
	return m_impl->file;
}
