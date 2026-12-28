#include "edt_model_import_settings.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <format>

namespace json = boost::json;

namespace {

constexpr std::array<std::string_view, 2> k_normals_names = { "smooth", "flat" };
constexpr std::array<std::string_view, 2> k_materials_names = { "phong", "metal_rough" };

// A key or value from outside, cut and without control characters, for an error text.
std::string shown(std::string_view text)
{
	std::string out;
	for (const char c : text.substr(0, 64)) {
		out.push_back(static_cast<unsigned char>(c) < 0x20 || c == 0x7F ? '?' : c);
	}
	if (text.size() > 64) out += "...";
	return out;
}

bool is_lower_hex(std::string_view text)
{
	return std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// Why `version` is not one this editor writes; empty when it is 1.
std::string version_problem(const json::value& version)
{
	const bool one = (version.is_int64() && version.as_int64() == edt::k_model_settings_version)
		|| (version.is_uint64() && version.as_uint64() == static_cast<std::uint64_t>(edt::k_model_settings_version));
	if (one) return {};
	const bool newer = (version.is_int64() && version.as_int64() > edt::k_model_settings_version)
		|| version.is_uint64();
	if (newer) {
		return std::format("settings.version is newer than this editor reads ({}): written by a newer editor",
			edt::k_model_settings_version);
	}
	return std::format("settings.version must be {}", edt::k_model_settings_version);
}

std::string source_problem(const json::value& value, edt::model_source_record& out)
{
	if (!value.is_object()) return "settings.source must be an object {name, sha256}";
	bool named = false;
	bool hashed = false;
	for (const json::key_value_pair& entry : value.as_object()) {
		const std::string_view key = entry.key();
		if (key == "name") {
			if (!entry.value().is_string()) return "settings.source.name must be a file name";
			const std::string_view name = entry.value().as_string();
			const bool plain = !name.empty() && name.size() <= edt::k_max_model_source_name_bytes
				&& name.find_first_of("/\\:") == std::string_view::npos && name != "." && name != ".."
				&& std::ranges::none_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
			if (!plain) return "settings.source.name must be a file name, not a path";
			out.name = std::string(name);
			named = true;
		} else if (key == "sha256") {
			const json::value& hash = entry.value();
			if (!hash.is_string() || hash.as_string().size() != 64 || !is_lower_hex(hash.as_string())) {
				return "settings.source.sha256 must be 64 lowercase hex digits";
			}
			out.sha256 = std::string(hash.as_string());
			hashed = true;
		} else {
			return std::format("settings.source.{} is not a key of the source (name, sha256)", shown(key));
		}
	}
	if (!named || !hashed) return "settings.source needs both name and sha256";
	return {};
}

// The rules check_agent_folder (controller/edt_file_menu.cpp) holds a path inside the project to, which this library
// cannot link: no ':', '\\', leading '/', control or <>"|?* character, no empty, '.' or '..' segment, no name ending in
// '.' or ' ', no name Windows reserves for a device.
bool reserved_device_name(std::string_view segment)
{
	std::string upper;
	for (const char c : segment.substr(0, segment.find('.'))) {
		upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
	}
	while (!upper.empty() && upper.back() == ' ') upper.pop_back();
	if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") return true;
	if (upper == "CONIN$" || upper == "CONOUT$") return true;
	return upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) && upper[3] >= '0'
		&& upper[3] <= '9';
}

bool made_path_is_plain(std::string_view path)
{
	if (path.empty() || path.front() == '/' || path.find_first_of(":\\<>\"|?*") != std::string_view::npos) return false;
	const auto control = [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; };
	if (std::ranges::any_of(path, control)) return false;
	for (std::size_t start = 0;;) {
		const std::size_t end = path.find('/', start);
		const std::string_view segment =
			path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
		if (segment.empty() || segment == "." || segment == "..") return false;
		if (segment.back() == '.' || segment.back() == ' ' || reserved_device_name(segment)) return false;
		if (end == std::string_view::npos) return true;
		start = end + 1;
	}
}

}

std::string_view edt::model_normals_name(model_normals normals)
{
	return k_normals_names[static_cast<std::size_t>(normals)];
}

bool edt::has_metal_rough(std::string_view file_name)
{
	std::string folded(file_name);
	std::ranges::transform(folded, folded.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return folded.ends_with(".glb") || folded.ends_with(".gltf");
}

edt::model_import_settings edt::settings_of_model(std::string_view file_name, model_import_settings asked)
{
	if (!has_metal_rough(file_name)) asked.materials = model_materials::phong;
	return asked;
}

std::string_view edt::model_materials_name(model_materials materials)
{
	return k_materials_names[static_cast<std::size_t>(materials)];
}

edt::model_settings_parse edt::parse_model_settings(const json::value& value, unknown_settings_keys unknown,
	const model_import_settings& missing)
{
	model_settings_parse out;
	out.settings = missing;
	if (value.is_null()) return out;
	if (!value.is_object()) {
		out.error = "settings must be an object";
		return out;
	}
	for (const json::key_value_pair& entry : value.as_object()) {
		const std::string_view key = entry.key();
		const json::value& item = entry.value();
		if (key == "version") {
			out.error = version_problem(item);
		} else if (key == "source") {
			model_source_record source;
			out.error = source_problem(item, source);
			if (out.error.empty()) out.source = std::move(source);
		} else if (key == "normals") {
			const auto found = item.is_string() ? std::ranges::find(k_normals_names, std::string_view(item.as_string()))
				: k_normals_names.end();
			if (found == k_normals_names.end()) {
				out.error = "settings.normals must be one of smooth, flat";
			} else {
				out.settings.normals = static_cast<model_normals>(found - k_normals_names.begin());
			}
		} else if (key == "materials") {
			const auto found = item.is_string() ? std::ranges::find(k_materials_names, std::string_view(item.as_string()))
				: k_materials_names.end();
			if (found == k_materials_names.end()) {
				out.error = "settings.materials must be one of phong, metal_rough";
			} else {
				out.settings.materials = static_cast<model_materials>(found - k_materials_names.begin());
			}
		} else if (key == "tangents") {
			if (item.is_bool()) {
				out.settings.tangents = item.as_bool();
			} else {
				out.error = "settings.tangents must be true or false";
			}
		} else if (key == "made") {
			if (unknown == unknown_settings_keys::refuse) {
				out.error = "settings.made is recorded by the editor, not given";
			} else {
				out.error = made_problem(item);
				if (out.error.empty()) {
					made_files made;
					for (const json::key_value_pair& file : item.as_object()) {
						made.emplace(std::string(file.key()), std::string(file.value().as_string()));
					}
					out.made = std::move(made);
				}
			}
		} else if (unknown == unknown_settings_keys::refuse) {
			out.error = std::format("settings.{} is not a setting of a model (version, source, normals, tangents, materials)",
				shown(key));
		}
		if (!out.error.empty()) return out;
	}
	return out;
}

json::object edt::model_settings_json(const model_import_settings& settings,
	const std::optional<model_source_record>& source)
{
	json::object out{ { "version", k_model_settings_version } };
	if (source) out["source"] = json::object{ { "name", source->name }, { "sha256", source->sha256 } };
	out["normals"] = model_normals_name(settings.normals);
	out["tangents"] = settings.tangents;
	out["materials"] = model_materials_name(settings.materials);
	return out;
}

std::string edt::rewrite_model_settings(const json::value& existing, const model_import_settings& settings,
	const model_source_record& source, json::object& out)
{
	if (existing.is_null()) {
		out = model_settings_json(settings, source);
		return {};
	}
	if (!existing.is_object()) return "its settings are no object";
	json::object kept = existing.as_object();
	if (const json::value* version = kept.if_contains("version")) {
		if (std::string why = version_problem(*version); !why.empty()) return why;
	}
	const json::object written = model_settings_json(settings, source);
	for (const json::key_value_pair& entry : written) kept[entry.key()] = entry.value();
	// What an earlier export made says nothing of this one.
	kept.erase("made");
	out = std::move(kept);
	return {};
}

std::string edt::made_problem(const json::value& made)
{
	if (!made.is_object()) return "settings.made must be an object {path: sha256}";
	if (made.as_object().size() > k_max_made_entries) {
		return std::format("settings.made holds more than {} files", k_max_made_entries);
	}
	for (const json::key_value_pair& entry : made.as_object()) {
		const std::string_view path = entry.key();
		const bool plain = path.size() <= k_max_made_path_bytes && made_path_is_plain(path);
		if (!plain) return std::format("settings.made: '{}' is not a path below the prefab's folder", shown(path));
		const json::value& hash = entry.value();
		if (!hash.is_string() || hash.as_string().size() != 64 || !is_lower_hex(hash.as_string())) {
			return std::format("settings.made.{} must be 64 lowercase hex digits", shown(path));
		}
	}
	return {};
}

json::object edt::made_json(const made_files& made)
{
	json::object out;
	for (const auto& [path, sha256] : made) out[path] = sha256;
	return out;
}

edt::model_source_record edt::model_source_of(std::string_view file_name, std::string sha256)
{
	std::string name;
	name.reserve(file_name.size());
	for (const char c : file_name) {
		const bool refused = c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 || c == 0x7F;
		name.push_back(refused ? '_' : c);
	}
	if (name.size() > k_max_model_source_name_bytes) {
		std::size_t cut = k_max_model_source_name_bytes;
		while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0u) == 0x80u) --cut;
		name.resize(cut);
	}
	if (name.empty() || name == "." || name == "..") name = "model";
	return { std::move(name), std::move(sha256) };
}

std::string edt::model_settings_text(const model_import_settings& settings)
{
	return std::format("normals {}, tangents {}, materials {}", model_normals_name(settings.normals),
		settings.tangents ? "on" : "off", model_materials_name(settings.materials));
}
