#include <snk/game/gs_user_settings_file.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/game/gs_settings.h>
#include <snk/project/prj_json_text.h>
#include <boost/json.hpp>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>

namespace json = boost::json;

namespace {
	constexpr std::string_view k_type = "user_settings";
	constexpr std::int64_t k_version = 1;
	constexpr std::uint64_t k_max_file_bytes = 256u * 1024u;
	constexpr std::size_t k_max_values = 1024;
	constexpr std::size_t k_max_text_bytes = 1024;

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

	// Why `name` may not be set by the player's file; empty when it may.
	std::string refusal(std::string_view name)
	{
		if (name.starts_with("game/")) {
			return gs::game_settings::name_problem(name.substr(5));
		}
		if (cfg::user_setting_kind_of(name)) return {};
		return "not a setting of the game and not an engine variable open to the player";
	}

	// The text the configuration reads for `value`, as the kind of the variable takes it; nullopt (with `why`) when it does not fit.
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
			if (value.as_string().size() > k_max_text_bytes) {
				why = std::format("a text over {} bytes", k_max_text_bytes);
				return std::nullopt;
			}
			text = std::string{ value.as_string() };
			break;
		default:
			why = "not a boolean, a number or a string";
			return std::nullopt;
		}
		if (const auto kind = cfg::user_setting_kind_of(name)) {
			const bool number = value.is_number();
			const bool fits = (*kind == cfg::user_setting_kind::boolean && value.is_bool())
				|| (*kind == cfg::user_setting_kind::integer && (value.is_int64() || value.is_uint64()))
				|| (*kind == cfg::user_setting_kind::real && number)
				|| (*kind == cfg::user_setting_kind::text && value.is_string());
			if (!fits) {
				why = "not the kind of value the variable takes";
				return std::nullopt;
			}
		}
		return text;
	}

	// A text written as the JSON value it round-trips as: a boolean, a whole number, a real, else a string.
	json::value json_of(const std::string& text)
	{
		if (text == "true") return true;
		if (text == "false") return false;
		std::int64_t whole = 0;
		const auto whole_result = std::from_chars(text.data(), text.data() + text.size(), whole);
		if (whole_result.ec == std::errc{} && whole_result.ptr == text.data() + text.size() && std::to_string(whole) == text) {
			return whole;
		}
		double real = 0.0;
		const auto real_result = std::from_chars(text.data(), text.data() + text.size(), real);
		if (real_result.ec == std::errc{} && real_result.ptr == text.data() + text.size() && std::isfinite(real) && shortest(real) == text) {
			return real;
		}
		return json::string(text);
	}
}

gs::user_setting_values gs::parse_user_settings(std::string_view text, std::string_view source, const desc::desc_system* descs,
	user_file_state& state)
{
	user_setting_values result;
	state = user_file_state::usable;
	const std::string_view file = display(source);
	boost::system::error_code error;
	json::value root = json::parse(text, error);
	json::object* document = error ? nullptr : root.if_object();
	const json::value* type = document ? document->if_contains("__type") : nullptr;
	if (!document || !type || !type->is_string() || type->as_string() != k_type) {
		egLOG_WARN("config", "{}: not a {} document, the settings of the project stay", file, k_type);
		state = user_file_state::unreadable;
		return result;
	}
	const std::int64_t supported = descs ? descs->current_version(k_type) : k_version;
	if (const json::value* version = document->if_contains("__version"); version && version->is_int64() && version->as_int64() > supported) {
		egLOG_WARN("config", "{}: '{}' is version {}, newer than the version {} this engine reads; the file is not written over",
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
		egLOG_WARN("config", "{}", problem);
		state = user_file_state::unreadable;
		return result;
	}
	const json::value* values = document->if_contains("values");
	const json::object* object = values ? values->if_object() : nullptr;
	if (!object) return result;
	if (object->size() > k_max_values) {
		egLOG_WARN("config", "{}: /values: {} values, only the first {} are read", file, object->size(), k_max_values);
	}
	std::size_t read = 0;
	for (const auto& [key, value] : *object) {
		if (read++ >= k_max_values) break;
		const std::string name{ key };
		if (const std::string why = refusal(name); !why.empty()) {
			egLOG_WARN("config", "{}: /values/{}: {}, ignored", file, name, why);
			continue;
		}
		std::string why;
		if (auto text_value = text_of(name, value, why)) {
			result.emplace_back(name, std::move(*text_value));
		} else {
			egLOG_WARN("config", "{}: /values/{}: {}, ignored", file, name, why);
		}
	}
	return result;
}

std::string gs::write_user_settings(const user_setting_values& values)
{
	json::object entries;
	for (const auto& [name, text] : values) {
		entries[name] = json_of(text);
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

gs::user_setting_values gs::load_user_settings(const std::filesystem::path& file, const desc::desc_system* descs, bool& keep_file)
{
	keep_file = false;
	const std::string name = fs_paths::utf8_of(file);
	const prj::project_file_location where = prj::project_file_location_of(file);
	const prj::project_file_text found = prj::read_project_file(where.root, where.relative, k_max_file_bytes);
	if (!found.error.empty()) {
		std::error_code ec;
		const bool regular = std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec));
		if (regular && !ec && std::filesystem::file_size(file, ec) > k_max_file_bytes && !ec) {
			egLOG_WARN("config", "{} is over {} bytes, no settings document", name, k_max_file_bytes);
			keep_file = !move_user_file_aside(file);
			return {};
		}
		egLOG_WARN("config", "cannot read {}: {}; it is not written over", name, found.error);
		keep_file = true;
		return {};
	}
	if (!found.exists) return {};
	user_file_state state = user_file_state::usable;
	user_setting_values values = parse_user_settings(found.text, name, descs, state);
	if (state == user_file_state::newer) {
		keep_file = true;
	} else if (state == user_file_state::unreadable) {
		keep_file = !move_user_file_aside(file);
	}
	return values;
}

bool gs::save_user_settings(const std::filesystem::path& file, const user_setting_values& values)
{
	std::error_code ec;
	if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
	const prj::project_file_location where = prj::project_file_location_of(file);
	if (const auto error = prj::write_project_file(where.root, where.relative, write_user_settings(values))) {
		egLOG_WARN("config", "cannot write {}: {}", fs_paths::utf8_of(file), *error);
		return false;
	}
	return true;
}

struct gs::user_settings::impl {
	const desc::desc_system* descs = nullptr;
	std::filesystem::path file;
	bool kept = false;
	std::uint64_t saved_revision = 0;
};

gs::user_settings::user_settings(const desc::desc_system* descs) : m_impl(std::make_unique<impl>())
{
	m_impl->descs = descs;
}

gs::user_settings::~user_settings()
{
	save_if_changed();
}

void gs::user_settings::set_file(std::filesystem::path file)
{
	m_impl->file = std::move(file);
	m_impl->kept = false;
	if (m_impl->file.empty()) return;
	const user_setting_values values = load_user_settings(m_impl->file, m_impl->descs, m_impl->kept);
	for (const auto& [name, text] : values) {
		cfg::set_layer_value(cfg::value_layer::user, name, text);
	}
	m_impl->saved_revision = cfg::user_layer_revision();
}

bool gs::user_settings::save_if_changed()
{
	if (m_impl->file.empty() || cfg::user_layer_revision() == m_impl->saved_revision) return true;
	if (m_impl->kept) {
		egLOG_WARN("config", "{} is not written over: it is newer, or could not be read or moved aside", fs_paths::utf8_of(m_impl->file));
		return false;
	}
	user_setting_values values;
	for (auto& entry : cfg::user_layer_values()) values.push_back(std::move(entry));
	if (!save_user_settings(m_impl->file, values)) return false;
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
