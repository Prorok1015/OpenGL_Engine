#include "edt_texture_slot_model.h"
#include "edt_data_document.h"
#include "edt_material_window_model.h"
#include "edt_reference.h"
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/desc/desc_describe.h>
#include <boost/json/object.hpp>
#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace json = boost::json;

namespace
{
	const std::array<edt::texture_slot, 3> k_material_slots{ {
		{ .index = 0, .name = "Diffuse" },
		{ .index = 1, .name = "Specular" },
		{ .index = 2, .name = "Normal" },
	} };

	// By slot; empty: none that a filled slot turns on.
	std::string_view define_of(const edt::texture_slot& slot)
	{
		if (slot.type != rnd::sampler_type::texture_2d) return {};
		switch (slot.index) {
		case 0: return "USE_TXM_AS_DIFFUSE";
		case 1: return "USE_SPECULAR_MAP";
		default: return {};
		}
	}

	const json::value* samplers_of(const json::value& shown)
	{
		const json::object* root = shown.if_object();
		return root ? root->if_contains("samplers") : nullptr;
	}
}

std::span<const edt::texture_slot> edt::material_texture_slots()
{
	return k_material_slots;
}

std::vector<edt::texture_slot> edt::material_texture_slots(const rnd::shader_desc* shader, const json::value& samplers)
{
	const bool declares = shader && std::ranges::any_of(shader->samplers, &rnd::shader_sampler::usable);
	if (!declares) {
		return { k_material_slots.begin(), k_material_slots.end() };
	}
	std::vector<texture_slot> out;
	const json::array* filled = samplers.if_array();
	for (std::uint32_t slot = 0; slot < rnd::bindings::material_texture_count; ++slot) {
		if (const rnd::shader_sampler* sampler = shader->sampler(slot)) {
			out.push_back({ .index = slot, .name = sampler->label.empty() ? sampler->name : sampler->label, .declared = true, .type = sampler->type });
		} else if (filled && slot < filled->size() && !(*filled)[slot].is_null()) {
			out.push_back({ .index = slot, .name = std::format("Slot {}", slot), .declared = false });
		}
	}
	// A list longer than the material's slots (the compiler reads only the first ones) still shows what it holds.
	for (std::size_t slot = rnd::bindings::material_texture_count; filled && slot < filled->size(); ++slot) {
		if (!(*filled)[slot].is_null()) {
			out.push_back({ .index = slot, .name = std::format("Slot {}", slot), .declared = false });
		}
	}
	return out;
}

json::array edt::with_slot(const json::value& samplers, std::size_t index, json::value value)
{
	json::array out = samplers.is_array() ? samplers.as_array() : json::array{};
	if (out.size() <= index) {
		out.resize(index + 1);
	}
	out[index] = std::move(value);
	while (!out.empty() && out.back().is_null()) {
		out.pop_back();
	}
	return out;
}

json::array edt::uv_rects_after_clear(const json::value& rects, std::size_t index, std::size_t slots)
{
	const json::value whole = desc::value_to_json(rnd::whole_uv_rect);
	json::array out = rects.is_array() ? rects.as_array() : json::array{};
	if (index < out.size()) {
		out[index] = whole;
	}
	if (out.size() > slots) {
		out.resize(slots);
	}
	while (!out.empty() && desc::json_equal(out.back(), whole)) {
		out.pop_back();
	}
	return out;
}

bool edt::thumbnail_attempts::may_try(std::size_t slot, std::string_view tag, std::uint64_t revision) const
{
	const auto found = m_failed.find(slot);
	return found == m_failed.end() || found->second.tag != tag || found->second.revision != revision;
}

void edt::thumbnail_attempts::fail(std::size_t slot, std::string_view tag, std::uint64_t revision)
{
	m_failed.insert_or_assign(slot, failure{ .tag = std::string(tag), .revision = revision });
}

std::vector<edt::texture_slot> edt::texture_slot_model::slots(const rnd::shader_desc* shader) const
{
	const json::value shown = m_document.shown();
	const json::value* samplers = samplers_of(shown);
	return material_texture_slots(shader, samplers ? *samplers : json::value{});
}

edt::texture_slot_state edt::texture_slot_model::state(const texture_slot& slot) const
{
	texture_slot_state out;
	const json::value shown = m_document.shown();
	const json::value* samplers = samplers_of(shown);
	if (samplers && samplers->is_array() && slot.index < samplers->as_array().size()) {
		out.value = samplers->as_array()[slot.index];
	}
	if (out.value.is_string()) {
		out.text = std::string(out.value.as_string());
	} else if (const json::object* reference = out.value.if_object()) {
		out.text = reference_path_text(*reference);
	}
	out.inherited = !out.value.is_null() && !m_document.own().contains("samplers");
	return out;
}

bool edt::texture_slot_model::set(const texture_slot& slot, json::value value)
{
	if (value.is_null()) {
		return clear(slot);
	}
	return write(slot, std::move(value), std::format("Set {} texture", slot.name));
}

bool edt::texture_slot_model::clear(const texture_slot& slot)
{
	return write(slot, json::value{}, std::format("Clear {} texture", slot.name));
}

bool edt::texture_slot_model::write(const texture_slot& slot, json::value value, std::string label)
{
	// A click, not a drag: a record of its own, apart from an edit of a field still pending.
	m_document.commit_pending();
	std::string_view define = define_of(slot);
	if (!define.empty() && !(m_shader_tests && m_shader_tests(define))) define = {};
	const bool changed = m_document.edit([&](json::value& shown) {
		if (!shown.is_object()) return false;
		json::object& root = shown.as_object();
		const bool clears = value.is_null();
		const json::value* current = root.if_contains("samplers");
		const bool was_filled = current && current->is_array() && slot.index < current->as_array().size()
			&& !current->as_array()[slot.index].is_null();
		json::array next = with_slot(current ? *current : json::value{}, slot.index, std::move(value));
		bool changes = false;
		// Before the list itself: an empty slot can hold a rect written by hand, which the next texture there would take.
		if (const json::value* rects = root.if_contains("sampler_uv_rects"); clears && rects && !rects->is_null()) {
			json::array left = uv_rects_after_clear(*rects, slot.index, next.size());
			if (!desc::json_equal(json::value(left), *rects)) {
				changes = true;
				// A null, not a missing key, which the edit takes for no change: over a parent's rects it is recorded and
				// reads as none, elsewhere it takes the material's own list away.
				root["sampler_uv_rects"] = left.empty() ? json::value() : json::value(std::move(left));
				current = root.if_contains("samplers");
			}
		}
		const bool same = current && current->is_array() ? current->as_array() == next
			: (!current || current->is_null()) && next.empty();
		if (!same) {
			root["samplers"] = std::move(next);
			changes = true;
		}
		if (!define.empty() && (!clears || was_filled)) {
			changes = switch_define(m_document, shown, define, !clears) || changes;
		}
		return changes;
	});
	m_document.commit_pending(std::move(label));
	return changed;
}
