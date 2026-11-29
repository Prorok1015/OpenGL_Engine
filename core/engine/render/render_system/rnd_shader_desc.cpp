#include <snk/render/rnd_shader_desc.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/resource/res_diagnostics.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <system_error>
#include <format>
#include <optional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	// The macro an entry defines: its first word ("NAME" or "NAME VALUE").
	std::string_view define_name(std::string_view entry)
	{
		const auto begin = entry.find_first_not_of(" \t");
		if (begin == std::string_view::npos) {
			return {};
		}
		entry.remove_prefix(begin);
		return entry.substr(0, entry.find_first_of(" \t"));
	}

	bool equal_ignoring_case(std::string_view a, std::string_view b)
	{
		return std::ranges::equal(a, b, [](char x, char y) {
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
	}

	std::string unknown_backend_reason(std::string_view name)
	{
		const auto similar = std::ranges::find_if(rnd::k_shader_backends, [&](std::string_view known) { return equal_ignoring_case(known, name); });
		if (similar != std::end(rnd::k_shader_backends)) {
			return std::format("unknown backend '{}': did you mean '{}'?", name, *similar);
		}
		return std::format("unknown backend '{}'", name);
	}

	// The schema read drops a key the structure does not have with a debug line only, and a save then loses it: an override
	// with a misspelt stage would otherwise vanish without a word.
	void check_override_keys(const json::object& data)
	{
		const json::value* backends = data.if_contains("backends");
		if (!backends || !backends->is_object()) {
			return;
		}
		static const std::vector<std::string> known = desc::known_keys(
			*desc::bind_described<rnd::shader_stage_sources>("shader_stage_sources", 1, desc::schema_kind::structure));
		for (const auto& entry : backends->as_object()) {
			if (!entry.value().is_object()) {
				continue;
			}
			const std::string_view backend(entry.key().data(), entry.key().size());
			for (const std::string& key : desc::unknown_keys(known, entry.value().as_object())) {
				res::report_load_warning(res::diagnostic_kind::schema,
					"/backends/" + res::json_pointer_token(backend) + "/" + res::json_pointer_token(key),
					std::format("unknown stage '{}' in the override of '{}'", key, backend));
			}
		}
	}

	struct parameter_type_name
	{
		std::string_view word;
		rnd::param_type type;
		bool color;
	};

	constexpr std::array<parameter_type_name, 5> parameter_types{ {
		{ "float", rnd::param_type::f32, false },
		{ "vec2", rnd::param_type::vec2, false },
		{ "vec3", rnd::param_type::vec3, false },
		{ "vec4", rnd::param_type::vec4, false },
		{ "color", rnd::param_type::vec4, true },
	} };

	std::size_t component_count(rnd::param_type type)
	{
		return rnd::param_size(type) / sizeof(float);
	}

	std::string_view type_word(const rnd::shader_parameter& parameter)
	{
		if (parameter.color) {
			return "color";
		}
		return rnd::param_type_name(parameter.type);
	}

	// GLSL's rules for a name of our own: letters, digits and '_', not a digit first, no "gl_" prefix and no "__".
	bool is_glsl_identifier(std::string_view name)
	{
		if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front()))) {
			return false;
		}
		const bool plain = std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
		return plain && !name.starts_with("gl_") && name.find("__") == std::string_view::npos;
	}

	// The value of a float as the file shows it: the double of its shortest text, so 0.01f is written 0.01.
	json::value float_value(float value)
	{
		if (!std::isfinite(value)) {
			return json::value(static_cast<double>(value));
		}
		char text[64];
		const auto written = std::to_chars(text, text + sizeof(text) - 1, value);
		if (written.ec != std::errc{}) {
			return json::value(static_cast<double>(value));
		}
		*written.ptr = '\0';
		return json::value(std::strtod(text, nullptr));
	}

	std::optional<float> number_of(const json::value& value)
	{
		if (value.is_number()) {
			return static_cast<float>(value.to_number<double>());
		}
		return std::nullopt;
	}

	// A number for one component, an array of numbers for more.
	std::optional<std::vector<float>> floats_of(const json::value& value)
	{
		if (const auto one = number_of(value)) {
			return std::vector<float>{ *one };
		}
		if (!value.is_array()) {
			return std::nullopt;
		}
		std::vector<float> out;
		for (const json::value& item : value.as_array()) {
			const auto number = number_of(item);
			if (!number) {
				return std::nullopt;
			}
			out.push_back(*number);
		}
		return out;
	}

	json::value floats_value(const std::vector<float>& values, bool as_array)
	{
		if (!as_array && values.size() == 1) {
			return float_value(values.front());
		}
		json::array array;
		array.reserve(values.size());
		for (const float value : values) {
			array.push_back(float_value(value));
		}
		return json::value(std::move(array));
	}

	constexpr std::string_view parameter_keys[] = { "name", "type", "default", "range", "label" };

	std::string_view text_of(const json::string& text)
	{
		return std::string_view(text.data(), text.size());
	}

	// One entry, or nullopt with the reason reported; `taken` holds the names of the entries before it.
	std::optional<rnd::shader_parameter> read_parameter(const json::value& in, const std::string& pointer, const std::vector<std::string>& taken)
	{
		const auto warn = [&](std::string_view where, std::string message) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer + std::string{ where }, std::move(message));
		};
		if (!in.is_object()) {
			warn("", "a parameter is an object: {\"name\", \"type\", \"default\"}");
			return std::nullopt;
		}
		const json::object& object = in.as_object();
		for (const auto& entry : object) {
			const std::string_view key(entry.key().data(), entry.key().size());
			if (std::ranges::find(parameter_keys, key) == std::end(parameter_keys)) {
				warn("/" + res::json_pointer_token(key), std::format("unknown key '{}' of a parameter", key));
			}
		}
		rnd::shader_parameter out;
		const json::value* name = object.if_contains("name");
		if (!name || !name->is_string() || !is_glsl_identifier(text_of(name->as_string()))) {
			warn("/name", "the name of a parameter is a GLSL identifier: letters, digits and _, no gl_ prefix, no __");
			return std::nullopt;
		}
		out.name = std::string(text_of(name->as_string()));
		if (std::ranges::find(taken, out.name) != taken.end()) {
			warn("/name", std::format("the parameter '{}' is declared twice", out.name));
			return std::nullopt;
		}
		const json::value* type = object.if_contains("type");
		const auto known = type && type->is_string()
			? std::ranges::find(parameter_types, text_of(type->as_string()), &parameter_type_name::word)
			: parameter_types.end();
		if (known == parameter_types.end()) {
			warn("/type", std::format("the type of '{}' is float, vec2, vec3, vec4 or color", out.name));
			return std::nullopt;
		}
		out.type = known->type;
		out.color = known->color;
		const std::size_t components = component_count(out.type);
		if (const json::value* value = object.if_contains("default")) {
			const auto floats = floats_of(*value);
			if (!floats || floats->size() != components) {
				warn("/default", std::format("the default of '{}' is {} number{}", out.name, components, components == 1 ? "" : "s"));
				return std::nullopt;
			}
			out.default_value = *floats;
		} else {
			out.default_value.assign(components, 0.0f);
		}
		if (const json::value* range = object.if_contains("range")) {
			const auto floats = floats_of(*range);
			const bool shape = floats && range->is_array() && (floats->size() == 2 || floats->size() == 3);
			if (!shape || (*floats)[0] > (*floats)[1] || (floats->size() == 3 && (*floats)[2] <= 0.0f)) {
				warn("/range", std::format("the range of '{}' is [min, max] or [min, max, step], min not above max, step above 0", out.name));
			} else {
				out.range = *floats;
				const auto outside = std::ranges::any_of(out.default_value, [&](float v) { return v < out.range[0] || v > out.range[1]; });
				if (outside) {
					warn("/default", std::format("the default of '{}' is outside its range", out.name));
				}
			}
		}
		if (const json::value* label = object.if_contains("label")) {
			if (label->is_string()) {
				out.label = std::string(text_of(label->as_string()));
			} else {
				warn("/label", "a label is a string");
			}
		}
		return out;
	}

	void check_stage(const res::tag& stage, const std::string& pointer, std::string_view key, std::string_view extension, bool required)
	{
		if (!stage.is_valid()) {
			if (required) {
				res::report_load_warning(res::diagnostic_kind::schema, pointer, std::format("the {} stage is missing", key));
			}
			return;
		}
		if (stage.extension() != extension) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer,
				std::format("'{}' is not a .{} file, which the {} stage needs", stage.view(), extension, key));
		}
	}
}

json::value rnd::shader_parameters_to_json(const std::vector<shader_parameter>& parameters)
{
	json::array array;
	array.reserve(parameters.size());
	for (const shader_parameter& parameter : parameters) {
		json::object object;
		object["name"] = parameter.name;
		object["type"] = type_word(parameter);
		object["default"] = floats_value(parameter.default_value, component_count(parameter.type) > 1);
		if (!parameter.range.empty()) {
			object["range"] = floats_value(parameter.range, true);
		}
		if (!parameter.label.empty()) {
			object["label"] = parameter.label;
		}
		array.push_back(json::value(std::move(object)));
	}
	return json::value(std::move(array));
}

bool rnd::shader_parameters_from_json(std::vector<shader_parameter>& parameters, const json::value& in, std::string_view pointer)
{
	if (!in.is_array()) {
		return false;
	}
	std::vector<shader_parameter> read;
	std::vector<std::string> taken;
	read.reserve(in.as_array().size());
	for (std::size_t index = 0; index < in.as_array().size(); ++index) {
		auto parameter = read_parameter(in.as_array()[index], std::format("{}/{}", pointer, index), taken);
		if (parameter) {
			taken.push_back(parameter->name);
			read.push_back(std::move(*parameter));
		}
	}
	parameters = std::move(read);
	return true;
}

rnd::material_block rnd::shader_desc::material() const
{
	std::vector<material_block_member> members;
	members.reserve(parameters.size());
	for (const shader_parameter& parameter : parameters) {
		members.push_back({ parameter.name, parameter.type, 0 });
	}
	return layout_material_block(std::move(members));
}

rnd::shader_config rnd::shader_desc::config(const std::vector<std::string>& extra_defines) const
{
	shader_config out;
	out.cdata.material = material();
	out.cdata.program = shader_config::shader_program_data::build();
	out.cdata.program.set_vertex_shader(vertex);
	out.cdata.program.set_fragment_shader(fragment);
	out.cdata.program.set_geometry_shader(geometry);

	std::vector<std::string> merged;
	merged.reserve(defines.size() + extra_defines.size());
	for (const std::string& own : defines) {
		const std::string_view name = define_name(own);
		const auto conflict = std::ranges::find_if(extra_defines, [&](const std::string& extra) {
			return extra != own && define_name(extra) == name;
		});
		if (conflict != extra_defines.end()) {
			egLOG_WARN("render/shader", "'{}': the define '{}' of the shader and '{}' of the material name the same macro, the material's is used",
				get_tag().view(), own, *conflict);
			continue;
		}
		merged.push_back(own);
	}
	merged.insert(merged.end(), extra_defines.begin(), extra_defines.end());
	std::ranges::sort(merged);
	const auto [first, last] = std::ranges::unique(merged);
	merged.erase(first, last);
	out.cdata.defines = std::move(merged);
	return out;
}

void rnd::shader_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	desc::schema_desc<shader_desc, desc::schema_kind::desc>::deserialize(desc_system, data);
	check_stage(vertex, "/vertex", "vertex", "vert", true);
	check_stage(fragment, "/fragment", "fragment", "frag", true);
	check_stage(geometry, "/geometry", "geometry", "geom", false);
	check_override_keys(data);
	for (const auto& [name, stages] : backends) {
		const std::string pointer = "/backends/" + res::json_pointer_token(name);
		if (std::ranges::find(k_shader_backends, std::string_view{ name }) == std::end(k_shader_backends)) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer, unknown_backend_reason(name));
		}
		if (!stages.vertex.is_valid() && !stages.fragment.is_valid() && !stages.geometry.is_valid()) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer, "the override names no stage");
			continue;
		}
		check_stage(stages.vertex, pointer + "/vertex", "vertex", "vert", false);
		check_stage(stages.fragment, pointer + "/fragment", "fragment", "frag", false);
		check_stage(stages.geometry, pointer + "/geometry", "geometry", "geom", false);
	}
}

rnd::shader_stage_sources rnd::shader_desc::stages_for(std::string_view backend) const
{
	shader_stage_sources out{ .vertex = vertex, .fragment = fragment, .geometry = geometry };
	const auto found = backends.find(backend);
	if (found == backends.end()) {
		return out;
	}
	const shader_stage_sources& over = found->second;
	if (over.vertex.is_valid()) {
		out.vertex = over.vertex;
	}
	if (over.fragment.is_valid()) {
		out.fragment = over.fragment;
	}
	if (over.geometry.is_valid()) {
		out.geometry = over.geometry;
	}
	return out;
}
