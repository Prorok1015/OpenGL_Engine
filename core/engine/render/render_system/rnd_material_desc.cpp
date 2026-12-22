#include <snk/render/rnd_material_desc.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_diagnostics.h>

#include <algorithm>
#include <cmath>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <vector>
#include <string_view>

void rnd::material_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	// The schema reads everything the hand-written reader read but one form, settled here on a copy of the object: a queue
	// that is neither a word nor null was no queue (the generic reader would take a number that names an enumerator).
	json::object rest = data;
	const auto* queue_value = rest.if_contains("queue");
	if (queue_value && !queue_value->is_string() && !queue_value->is_null()) {
		rest["queue"] = json::value();
	}

	// A program is shared by the materials that draw with it, so only a reference to a .shader.desc is taken. The load is
	// refused rather than the field emptied: a saved material without its shader would lose it for good.
	if (const auto* shader = rest.if_contains("shader"); shader && shader->is_object()) {
		const auto* type = shader->as_object().if_contains("__type");
		if (type && type->is_string()) {
			throw res::load_error(res::diagnostic_kind::reference, "/shader",
				"an inline shader_desc is not allowed in a material: refer to a .shader.desc file");
		}
	}

	// The topologies RHI R4 removed from the driver: files written before it may still name them.
	constexpr std::array<std::string_view, 6> removed_render_modes{ "TRIANGLE_FAN", "TRIANGLE_ADJ", "TRIANGLE_STRIP_ADJ", "LINE_LOOP", "LINE_ADJ", "LINE_STRIP_ADJ" };
	if (const auto* mode = rest.if_contains("render_mode"); mode && mode->is_string()) {
		const std::string_view word{ mode->as_string() };
		if (std::ranges::find(removed_render_modes, word) != removed_render_modes.end()) {
			egLOG_WARN("render/material", "render_mode \"{}\" does not exist any more, the material is drawn as TRIANGLE", word);
		}
	}

	// What the desc holds before the read is its parent's (copy_to), also when the file has no "uniforms" for the codec
	// to read: a value is the material's own only when its file sets it.
	for (material_uniform& uniform : uniforms) {
		uniform.own = false;
	}
	desc::schema_desc<material_desc, desc::schema_kind::desc>::deserialize(desc_system, rest);

	// Refused, not cut: a rect past the samplers is of a slot the file lost, and a save would lose it for good.
	const bool own_rects = rest.contains("sampler_uv_rects");
	std::string problem = material_uv_rects_problem(sampler_uv_rects.size(), samplers_textures.size(),
		own_rects ? std::string_view{} : get_parent().view());
	if (!problem.empty()) {
		throw res::load_error(res::diagnostic_kind::schema, "/sampler_uv_rects", std::move(problem));
	}

	// A cutoff over 1 read from a file would discard every fragment (#1439).
	if (const json::value* cutoff = uniform("alpha_cutoff"); cutoff && cutoff->is_number()) {
		const double read = cutoff->to_number<double>();
		if (!(read >= 0.0 && read <= 1.0)) {
			const double used = std::clamp(read, 0.0, 1.0);
			set_uniform("alpha_cutoff", json::value(used));
			egLOG_WARN("render/material", "alpha_cutoff {} is outside [0, 1]: {} is used", read, used);
		}
	}
}

const json::value* rnd::material_desc::uniform(std::string_view name) const
{
	// A null is a parent's value taken away: no value.
	const auto found = std::ranges::find(uniforms, name, &material_uniform::name);
	return found == uniforms.end() || found->value.is_null() ? nullptr : &found->value;
}

std::optional<std::vector<float>> rnd::material_desc::uniform_floats(std::string_view name) const
{
	const json::value* value = uniform(name);
	if (!value) {
		return std::nullopt;
	}
	return uniform_numbers(*value);
}

void rnd::material_desc::set_uniform(std::string_view name, json::value value)
{
	const auto found = std::ranges::find(uniforms, name, &material_uniform::name);
	if (value.is_null()) {
		if (found != uniforms.end()) {
			uniforms.erase(found);
		}
		return;
	}
	if (found != uniforms.end()) {
		found->value = std::move(value);
		found->own = true;
	} else {
		uniforms.push_back({ std::string{ name }, std::move(value), true });
	}
}

std::optional<std::vector<float>> rnd::uniform_numbers(const json::value& value)
{
	if (value.is_number()) {
		return std::vector<float>{ static_cast<float>(value.to_number<double>()) };
	}
	if (!value.is_array() || value.as_array().empty() || value.as_array().size() > 4) {
		return std::nullopt;
	}
	std::vector<float> out;
	out.reserve(value.as_array().size());
	for (const json::value& item : value.as_array()) {
		if (!item.is_number()) {
			return std::nullopt;
		}
		out.push_back(static_cast<float>(item.to_number<double>()));
	}
	return out;
}

std::string rnd::material_uv_rects_problem(std::size_t rects, std::size_t samplers, std::string_view parent)
{
	if (rects <= samplers) {
		return {};
	}
	if (parent.empty()) {
		return std::format("{} uv rects for {} samplers: \"sampler_uv_rects\" may not be longer than \"samplers\"",
			rects, samplers);
	}
	return std::format("the parent '{}' gives {} uv rects, the material has {} samplers: give the material its own "
		"\"sampler_uv_rects\", no longer than its \"samplers\", or null for none", parent, rects, samplers);
}

json::value rnd::material_uv_rects_to_json(const material_uv_rect_list& rects)
{
	std::size_t count = rects.size();
	while (count > 0 && rects[count - 1] == whole_uv_rect) {
		--count;
	}
	if (count == 0) {
		return json::value();
	}
	json::array array;
	array.reserve(count);
	for (std::size_t i = 0; i < count; ++i) {
		array.push_back(desc::value_to_json(rects[i]));
	}
	return json::value(std::move(array));
}

bool rnd::material_uv_rects_from_json(material_uv_rect_list& rects, const json::value& in, std::string_view pointer)
{
	if (in.is_null()) {
		rects.clear();
		return true;
	}
	if (!in.is_array()) {
		return false;
	}
	material_uv_rect_list read;
	read.reserve(in.as_array().size());
	for (const json::value& item : in.as_array()) {
		const auto numbers = item.is_array() ? uniform_numbers(item) : std::nullopt;
		const auto finite = [](float number) { return std::isfinite(number); };
		if (numbers && numbers->size() == 4 && std::ranges::all_of(*numbers, finite)) {
			read.push_back({ (*numbers)[0], (*numbers)[1], (*numbers)[2], (*numbers)[3] });
			continue;
		}
		// The list stays positional.
		res::report_load_warning(res::diagnostic_kind::schema, std::format("{}/{}", pointer, read.size()),
			"a uv rect is an array of 4 numbers, [offset x, offset y, scale x, scale y]: the whole texture is used");
		read.push_back(whole_uv_rect);
	}
	rects = std::move(read);
	return true;
}

json::value rnd::material_uniforms_to_json(const std::vector<material_uniform>& uniforms)
{
	// Null, not {}: the field is written only when the material has values.
	if (uniforms.empty()) {
		return json::value();
	}
	json::object object;
	object.reserve(uniforms.size());
	for (const material_uniform& uniform : uniforms) {
		object[uniform.name] = uniform.value;
	}
	return json::value(std::move(object));
}

namespace
{
	bool same_uniform_value(const boost::json::value& a, const boost::json::value& b)
	{
		const auto numbers_a = rnd::uniform_numbers(a);
		const auto numbers_b = rnd::uniform_numbers(b);
		return numbers_a && numbers_b ? *numbers_a == *numbers_b : a == b;
	}
}

bool rnd::material_uniforms_from_json(std::vector<material_uniform>& uniforms, const json::value& in, std::string_view pointer)
{
	if (in.is_null()) {
		uniforms.clear();
		return true;
	}
	if (!in.is_object()) {
		return false;
	}
	// What the desc has before the read is its parent's. The values the file does not name come first, then the file's own
	// in its order, so a save over the parent writes them as the file has them; a null that takes a parent's value away stays
	// at its place as a null value (no value to read, written back as it was).
	const json::object& file = in.as_object();
	std::vector<material_uniform> read;
	read.reserve(uniforms.size() + file.size());
	for (const material_uniform& uniform : uniforms) {
		if (!file.contains(uniform.name)) {
			read.push_back({ uniform.name, uniform.value, false });
		}
	}
	for (const auto& member : file) {
		const std::string_view name(member.key().data(), member.key().size());
		if (name.empty()) {
			return false;
		}
		const auto parent = std::ranges::find(uniforms, name, &material_uniform::name);
		const bool inherited = parent != uniforms.end();
		if (member.value().is_null()) {
			if (inherited) {
				read.push_back({ std::string{ name }, json::value(), true });
			}
			continue;
		}
		if (!uniform_numbers(member.value())) {
			const bool parent_holds = inherited && uniform_numbers(parent->value);
			res::report_load_warning(res::diagnostic_kind::schema, std::string{ pointer } + "/" + res::json_pointer_token(name),
				parent_holds ? std::format("the value of '{}' is no number or array of 1 to 4 numbers: the parent's is kept", name)
					: std::format("the value of '{}' is no number or array of 1 to 4 numbers: the shader's default is used", name));
			if (parent_holds) {
				read.push_back({ parent->name, parent->value, false });
				continue;
			}
		}
		// The parent's value given again stays the parent's: an instance is read from serialize(parent) with its records
		// merged in (ecs_assembler), so only the names its records change are its own.
		read.push_back({ std::string{ name }, member.value(), !(inherited && same_uniform_value(parent->value, member.value())) });
	}
	uniforms = std::move(read);
	return true;
}
