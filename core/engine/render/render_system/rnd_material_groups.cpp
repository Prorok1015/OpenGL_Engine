#include <snk/render/rnd_material_groups.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/driver/rnd_texture_interface.h>
#include <snk/common/eng_memory_report.h>
#include <snk/common/logger/engine_log.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace {
	rnd::driver::texture_owner make_placeholder(rnd::driver::driver_interface& drv, const char* name, std::array<unsigned char, 4> texel)
	{
		rnd::driver::texture_header header;
		header.name = name;
		header.data.extent.width = 1;
		header.data.extent.height = 1;
		header.data.format = rnd::driver::texture_header::TYPE::RGBA8;
		header.data.initial_data = texel.data();
		header.min = rnd::driver::texture_header::FILTERING::NEAREST;
		header.mag = rnd::driver::texture_header::FILTERING::NEAREST;
		return rnd::driver::make_texture(drv, header);
	}
}

rnd::material_groups::material_groups(driver::driver_interface& drv, const texture_resolver& textures)
	: m_drv(drv)
	, m_textures(textures)
	, m_layout(drv.create_bind_group_layout(material_layout_desc()))
{
	// What a map the material lacks reads as: white colour, no specular, a normal straight out of the surface; white for the
	// maps that multiply a number of the material.
	m_placeholders[bindings::diffuse_slot] = make_placeholder(drv, "material diffuse placeholder", { 255, 255, 255, 255 });
	m_placeholders[bindings::specular_slot] = make_placeholder(drv, "material specular placeholder", { 0, 0, 0, 255 });
	m_placeholders[bindings::normal_slot] = make_placeholder(drv, "material normal placeholder", { 128, 128, 255, 255 });
	m_placeholders[bindings::metallic_roughness_slot] = make_placeholder(drv, "material metal/rough placeholder", { 255, 255, 255, 255 });
	m_placeholders[bindings::emissive_slot] = make_placeholder(drv, "material emissive placeholder", { 255, 255, 255, 255 });
	m_placeholders[bindings::occlusion_slot] = make_placeholder(drv, "material occlusion placeholder", { 255, 255, 255, 255 });
	m_whole_uv = make_uv_buffer(material_uv{});
}

rnd::material_groups::~material_groups()
{
	for (auto& [serial, e] : m_entries) {
		destroy(e);
	}
	m_drv.destroy_buffer(m_whole_uv);
}

rnd::driver::buffer_handle rnd::material_groups::make_uv_buffer(const material_uv& uv)
{
	driver::buffer_desc desc;
	desc.size = sizeof(material_uv);
	desc.usage = driver::buffer_usage::uniform;
	desc.update = driver::buffer_update::static_data;
	desc.debug_name = "MaterialUv";
	const driver::buffer_handle buffer = m_drv.create_buffer(desc);
	m_drv.update_buffer(buffer, 0, std::as_bytes(std::span{ &uv, 1 }));
	return buffer;
}

void rnd::material_groups::destroy(entry& e)
{
	m_drv.destroy_bind_group(e.group);
	m_drv.destroy_buffer(e.params);
	if (e.uv) {
		m_drv.destroy_buffer(e.uv);
	}
}

void rnd::material_groups::report_memory(ds::memory_rows& rows) const
{
	std::uint64_t bytes = 0;
	for (const auto& [key, e] : m_entries) {
		bytes += key.block.size() + (e.uv ? sizeof(material_uv) : 0);
	}
	rows.video("material parameters", bytes, m_entries.size());
}

void rnd::material_groups::begin_frame()
{
	++m_frame;
	for (auto it = m_entries.begin(); it != m_entries.end();) {
		if (it->second.last_used + grace_frames < m_frame) {
			destroy(it->second);
			it = m_entries.erase(it);
		} else {
			++it;
		}
	}
}

namespace
{
	// compiled_material::source is the description the instance was made of.
	std::string name_of(const rnd::compiled_material& material)
	{
		const auto* desc = static_cast<const rnd::material_desc*>(material.source.get());
		return desc ? std::string{ desc->get_tag().view() } : std::string{};
	}
}

std::size_t rnd::material_groups::content_hash::operator()(const content_key& key) const noexcept
{
	std::uint64_t h = 14695981039346656037ull;
	const auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
	for (const std::byte b : key.block) {
		mix(static_cast<std::uint64_t>(b));
	}
	for (const std::uint64_t texture : key.textures) {
		mix(texture);
	}
	for (const glm::vec4& rect : key.uv_rects) {
		for (glm::length_t i = 0; i < 4; ++i) {
			mix(std::bit_cast<std::uint32_t>(rect[i]));
		}
	}
	mix(key.decoded_slots);
	return static_cast<std::size_t>(h);
}

const std::vector<std::byte>& rnd::material_groups::linear_params_of(const compiled_material& material)
{
	const auto& bytes = material.runtime.material_params;
	if (!material.knows_colors) {
		if (!std::exchange(m_told_unknown_colors, true)) {
			egLOG_WARN("render/material", "a module's compiler makes materials whose shader declares no \"parameters\": a linear pipeline "
				"does not know which of them are colours and reads them all as they are");
		}
		return bytes;
	}
	if (material.linear_params.empty() && !bytes.empty()) {
		material.linear_params = bytes;
		decode_block_colors(*material.params_block, material.linear_params);
	}
	return material.linear_params;
}

void rnd::material_groups::make_key(const compiled_material& material, const draw_texture* sampler0, texture_set& textures)
{
	// The block is the size the shader declares; a compiler that gives no bytes gets the phong defaults. A block is never
	// empty and its size a multiple of 16, as std140 and the driver ask.
	content_key& key = m_key;
	const auto& bytes = m_linear ? linear_params_of(material) : material.runtime.material_params;
	key.decoded_slots = m_linear ? material.color_slots : 0u;
	if (bytes.empty()) {
		const material_params defaults;
		const auto default_bytes = std::as_bytes(std::span{ &defaults, 1 });
		key.block.assign(default_bytes.begin(), default_bytes.end());
	} else {
		key.block.assign(bytes.begin(), bytes.end());
		key.block.resize((key.block.size() + 15) / 16 * 16, std::byte{ 0 });
	}
	for (std::uint32_t slot = 0; slot < bindings::material_texture_count; ++slot) {
		const texture_id own = slot < material.runtime.samplers.size() ? material.runtime.samplers[slot] : texture_id{};
		const bool of_the_draw = slot == 0 && sampler0;
		const texture_id id = of_the_draw ? sampler0->id : own;
		const texture_binding bound = of_the_draw ? sampler0->bound : m_textures.binding(id);
		if (bound.handle) {
			textures[slot] = bound.handle;
			key.textures[slot] = (std::uint64_t{ id.index } << 32) | bound.generation;
		} else {
			textures[slot] = m_placeholders[slot].handle();
			key.textures[slot] = 0;
		}
		const auto& rects = material.runtime.sampler_uv_rects;
		// Slot 0 is read at the object's rect: here it would only make groups that differ in nothing a shader reads.
		// + 0.0f: a -0 equals 0 and must hash as it.
		key.uv_rects[slot] = slot != 0 && slot < rects.size() ? rects[slot] + 0.0f : whole_uv_rect;
	}
}

rnd::material_groups::entry& rnd::material_groups::acquire(const compiled_material& material, const draw_texture* sampler0)
{
	texture_set textures{};
	make_key(material, sampler0, textures);
	const content_key& key = m_key;
	if (const auto found = m_entries.find(key); found != m_entries.end()) {
		return found->second;
	}

	if (material.runtime.samplers.size() > bindings::material_texture_count) {
		egLOG_WARN("render/material", "a material has {} samplers, set 2 has {} texture slots: the extra ones are not bound",
			material.runtime.samplers.size(), bindings::material_texture_count);
	}
	for (std::uint32_t slot = 0; m_linear && slot < bindings::material_texture_count; ++slot) {
		if ((material.declared_color_slots & (1u << slot)) != 0 && key.textures[slot] != 0 && !(slot == 0 && sampler0)
			&& !driver::can_decode_srgb(m_drv.info(textures[slot]).data.format)
			&& m_told_undecodable.insert({ name_of(material), slot }).second) {
			egLOG_WARN("render/material", "'{}': the shader's sampler {} is \"color\": true, but its texture is neither RGB8 nor RGBA8: a linear "
				"pipeline reads it as it is", name_of(material), slot);
		}
	}
	driver::buffer_desc params_desc;
	params_desc.size = key.block.size();
	params_desc.usage = driver::buffer_usage::uniform;
	params_desc.update = driver::buffer_update::static_data;
	params_desc.debug_name = "MaterialParams";
	entry made;
	made.params = m_drv.create_buffer(params_desc);
	m_drv.update_buffer(made.params, 0, std::span<const std::byte>{ key.block });
	material_uv uv;
	std::ranges::copy(key.uv_rects, uv.rects);
	if (std::ranges::any_of(key.uv_rects, [](const glm::vec4& rect) { return rect != whole_uv_rect; })) {
		made.uv = make_uv_buffer(uv);
	}

	driver::bind_group_desc desc;
	desc.layout = m_layout;
	desc.entries.push_back({ driver::binding_type::ubo, bindings::material_params_slot, made.params, 0, key.block.size(), driver::texture_handle{} });
	for (std::uint32_t slot = 0; slot < bindings::material_texture_count; ++slot) {
		desc.entries.push_back({ driver::binding_type::texture, slot, {}, 0, 0, textures[slot], (key.decoded_slots & (1u << slot)) != 0 });
	}
	desc.entries.push_back({ driver::binding_type::ubo, bindings::material_uv_slot, made.uv ? made.uv : m_whole_uv, 0, sizeof(material_uv),
		driver::texture_handle{} });
	made.group = m_drv.create_bind_group(desc, driver::lifetime::persistent);
	++m_groups_created;
	return m_entries.emplace(key, made).first->second;
}

void rnd::material_groups::bind(const compiled_material& material)
{
	bind(material, nullptr);
}

void rnd::material_groups::bind(const compiled_material& material, texture_id sampler0, const texture_binding& bound)
{
	const draw_texture own{ sampler0, bound };
	bind(material, sampler0.is_valid() ? &own : nullptr);
}

void rnd::material_groups::bind(const compiled_material& material, const draw_texture* sampler0)
{
	entry& e = acquire(material, sampler0);
	e.last_used = m_frame;
	m_drv.set_bind_group(driver::material_set, e.group);
}
