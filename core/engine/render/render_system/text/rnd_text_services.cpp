#include <snk/render/text/rnd_text_services.h>
#include <snk/render/rnd_material_desc.h>

#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/resource/res_system.h>

#include <algorithm>
#include <optional>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <thread>
#include <utility>

struct rnd::text_services::held_font
{
	res::res_handle<font_resource> handle;
};

namespace
{
	rnd::font_state state_of(const res::res_handle<rnd::font_resource>& handle)
	{
		if (handle.is_ready()) {
			return { handle.get(), false };
		}
		return { nullptr, !handle.has_error() };
	}

	void mix(std::size_t& seed, std::size_t value)
	{
		seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
	}

	std::size_t bits_of(float value)
	{
		return std::bit_cast<std::uint32_t>(value);
	}

	// The layout reads a size or a box side that is not finite or not > 0 as "none": they are all one value.
	float positive_or_zero(float value)
	{
		return std::isfinite(value) && value > 0.0f ? value : 0.0f;
	}

	// -0 is +0 to the layout; a sum with +0 would do it too, but not under fast-math.
	float finite_or(float value, float fallback)
	{
		if (!std::isfinite(value)) {
			return fallback;
		}
		return value == 0.0f ? 0.0f : value;
	}

	const std::shared_ptr<const rnd::text_layout>& not_ready_layout()
	{
		static const std::shared_ptr<const rnd::text_layout> layout = [] {
			auto made = std::make_shared<rnd::text_layout>();
			made->run.status = rnd::layout_status::not_ready;
			return made;
		}();
		return layout;
	}

	std::shared_ptr<const rnd::font_resource> font_in(
		std::span<const std::shared_ptr<const rnd::font_resource>> fonts, const res::tag& tag)
	{
		const auto it = std::ranges::find_if(fonts, [&](const auto& font) { return font->get_tag() == tag; });
		return it != fonts.end() ? *it : nullptr;
	}
}

bool rnd::text_services::layout_style::operator==(const layout_style& other) const
{
	return bits_of(size) == bits_of(other.size) && bits_of(box.x) == bits_of(other.box.x)
		&& bits_of(box.y) == bits_of(other.box.y) && wrap == other.wrap && overflow == other.overflow
		&& max_lines == other.max_lines && bits_of(line_spacing) == bits_of(other.line_spacing)
		&& align_h == other.align_h && align_v == other.align_v;
}

rnd::text_services::key_view rnd::text_services::view_of(const cache_key& key)
{
	return key_view{ key.text, key.fonts, key.style };
}

std::size_t rnd::text_services::key_hash::operator()(const key_view& key) const
{
	std::size_t seed = std::hash<std::string_view>{}(key.text);
	for (const auto& font : key.fonts) {
		mix(seed, std::hash<res::tag>{}(font->get_tag()));
		mix(seed, std::hash<std::uint64_t>{}(font->generation()));
	}
	const layout_style& style = key.style;
	mix(seed, bits_of(style.size));
	mix(seed, bits_of(style.box.x));
	mix(seed, bits_of(style.box.y));
	mix(seed, static_cast<std::size_t>(style.wrap));
	mix(seed, static_cast<std::size_t>(style.overflow));
	mix(seed, style.max_lines);
	mix(seed, bits_of(style.line_spacing));
	mix(seed, static_cast<std::size_t>(style.align_h));
	mix(seed, static_cast<std::size_t>(style.align_v));
	return seed;
}

std::size_t rnd::text_services::key_hash::operator()(const cache_key& key) const
{
	return (*this)(view_of(key));
}

std::size_t rnd::text_services::deferred_hash::operator()(const deferred_key& key) const
{
	std::size_t seed = std::hash<std::string_view>{}(key.text);
	mix(seed, std::hash<res::tag>{}(key.head));
	mix(seed, bits_of(key.style.size));
	mix(seed, bits_of(key.style.box.x));
	mix(seed, bits_of(key.style.box.y));
	mix(seed, static_cast<std::size_t>(key.style.wrap));
	mix(seed, static_cast<std::size_t>(key.style.overflow));
	mix(seed, key.style.max_lines);
	mix(seed, bits_of(key.style.line_spacing));
	mix(seed, static_cast<std::size_t>(key.style.align_h));
	mix(seed, static_cast<std::size_t>(key.style.align_v));
	return seed;
}

bool rnd::text_services::key_equal::operator()(const key_view& a, const key_view& b) const
{
	const auto same_font = [](const auto& left, const auto& right) {
		return left->get_tag() == right->get_tag() && left->generation() == right->generation();
	};
	return a.text == b.text && a.style == b.style && std::ranges::equal(a.fonts, b.fonts, same_font);
}

bool rnd::text_services::key_equal::operator()(const cache_key& a, const cache_key& b) const
{
	return (*this)(view_of(a), view_of(b));
}

bool rnd::text_services::key_equal::operator()(const key_view& a, const cache_key& b) const
{
	return (*this)(a, view_of(b));
}

bool rnd::text_services::key_equal::operator()(const cache_key& a, const key_view& b) const
{
	return (*this)(view_of(a), b);
}

// A handle does not follow its file: a change asks again, and the last one that loaded draws until the new one has.
struct rnd::text_services::text_materials
{
	struct engine_material
	{
		res::tag file;
		res::res_handle<material_desc> current;
		res::res_handle<material_desc> next;
		bool wanted = true;
	};

	std::array<engine_material, 2> by_mode;
};

rnd::text_services::text_services(res::resource_system& resources, std::size_t cache_entries)
	: text_services(resources, cache_entries, glyph_atlas_options{})
{
}

rnd::text_services::text_services(res::resource_system& resources, std::size_t cache_entries,
	const glyph_atlas_options& atlas_options)
	: text_services(resources, cache_entries, atlas_options, glyph_atlas_ports{})
{
}

rnd::text_services::text_services(res::resource_system& resources, std::size_t cache_entries,
	const glyph_atlas_options& atlas_options, glyph_atlas_ports atlas_ports)
	: m_resources(resources)
	, m_cache_entries(cache_entries)
	, m_materials(std::make_unique<text_materials>())
	, m_page_texture(atlas_ports.page_texture)
	, m_atlas(std::make_unique<glyph_atlas>(atlas_options, std::move(atlas_ports)))
	, m_tasks_lifetime(std::make_unique<ds::lifetime>(ds::lifetime_option::cancel_on_destroy))
	, m_owner_thread(std::this_thread::get_id())
{
}

rnd::text_services::~text_services()
{
	for (const text_materials::engine_material& material : m_materials->by_mode) {
		if (material.file.is_valid()) {
			m_resources.unwatch(material.file, this);
		}
	}
	for (const res::tag& tag : m_watched) {
		m_resources.unwatch(tag, this);
	}
	m_feeder.reset();
	m_tasks_lifetime.reset();
	m_atlas.reset();
}

rnd::font_state rnd::text_services::require_font(const res::tag& tag)
{
	{
		std::lock_guard lock(m_fonts_mutex);
		if (const auto it = m_fonts.find(tag); it != m_fonts.end()) {
			return state_of(it->second->handle);
		}
	}
	auto held = std::make_shared<held_font>(held_font{ m_resources.require<font_resource>(tag) });
	bool first_watch = false;
	{
		std::lock_guard lock(m_fonts_mutex);
		held = m_fonts.try_emplace(tag, std::move(held)).first->second;
		first_watch = m_watched.insert(tag).second;
	}
	// The handle keeps the font it got: a changed file is only seen by asking again.
	if (first_watch) {
		m_resources.watch(tag, this, [this, tag](const res::tag&) { forget_font(tag); });
	}
	return state_of(held->handle);
}

void rnd::text_services::forget_font(const res::tag& tag)
{
	{
		std::lock_guard lock(m_fonts_mutex);
		m_fonts.erase(tag);
	}
	// The atlas keeps the cells of the old load, which the deferred layouts draw with, until the new load is noted
	// (note_glyph_font) or fails (forget_failed_font).
	std::lock_guard lock(m_cache_mutex);
	// Oldest first, so that the deferred layouts keep the order the cache had them in.
	std::vector<const cache_key*> using_font;
	for (auto age = m_ages.rbegin(); age != m_ages.rend(); ++age) {
		if (std::ranges::any_of((*age)->fonts, [&tag](const auto& font) { return font->get_tag() == tag; })) {
			using_font.push_back(*age);
		}
	}
	for (const cache_key* used : using_font) {
		const auto it = m_cache.find(*used);
		ASSERT_MSG(it != m_cache.end(), "text_services: a layout of the age list is not in the cache");
		if (it == m_cache.end()) {
			continue;
		}
		auto stale = std::make_shared<text_layout>(*it->second.layout);
		stale->stale = true;
		deferred_key key{ it->second.head, it->first.text, it->first.style };
		if (const auto known = m_deferred.find(key); known != m_deferred.end()) {
			known->second.layout = std::move(stale);
		} else {
			const auto added = m_deferred.emplace(std::move(key), deferred_entry{ std::move(stale), {} }).first;
			m_deferred_ages.push_front(&added->first);
			added->second.age = m_deferred_ages.begin();
		}
		m_ages.erase(it->second.age);
		m_cache.erase(it);
	}
}

void rnd::text_services::report_chain_problems(const res::tag& head, std::uint64_t generation,
	const std::vector<std::string>& problems)
{
	{
		std::lock_guard lock(m_fonts_mutex);
		if (!m_reported_chains.emplace(std::string(head.view()), generation).second) {
			return;
		}
	}
	for (const std::string& problem : problems) {
		egLOG_WARN("fonts", "font chain of {}: {}", head.view(), problem);
	}
}

std::shared_ptr<const rnd::text_layout> rnd::text_services::find_cached(const res::tag& head, const key_view& key)
{
	std::lock_guard lock(m_cache_mutex);
	drop_deferred_locked(head, key.text, key.style);
	const auto it = m_cache.find(key);
	if (it == m_cache.end()) {
		return nullptr;
	}
	m_ages.splice(m_ages.begin(), m_ages, it->second.age);
	return it->second.layout;
}

void rnd::text_services::put_cached(const res::tag& head, const key_view& key,
	std::shared_ptr<const text_layout> layout)
{
	ASSERT_MSG(layout && layout->run.status == layout_status::ok, "text_services: only a ready layout is cached");
	if (m_cache_entries == 0) {
		return;
	}
	std::lock_guard lock(m_cache_mutex);
	if (m_cache.find(key) != m_cache.end()) {
		return;
	}
	cache_key owned{ std::string(key.text), font_list(key.fonts.begin(), key.fonts.end()), key.style };
	const auto it = m_cache.emplace(std::move(owned), cache_entry{ std::move(layout), {}, head }).first;
	m_ages.push_front(&it->first);
	it->second.age = m_ages.begin();
	trim_cache();
}

void rnd::text_services::trim_cache()
{
	while (!m_deferred.empty() && m_cache.size() + m_deferred.size() > m_cache_entries) {
		const auto oldest = m_deferred.find(*m_deferred_ages.back());
		ASSERT_MSG(oldest != m_deferred.end(), "text_services: the oldest deferred layout is not kept");
		m_deferred_ages.pop_back();
		if (oldest != m_deferred.end()) {
			m_deferred.erase(oldest);
		}
	}
	while (m_cache.size() > m_cache_entries) {
		// A rehash invalidates the map's iterators, not its keys: the age list holds keys, and a key equals itself
		// because its floats are compared by bits.
		const auto oldest = m_cache.find(*m_ages.back());
		ASSERT_MSG(oldest != m_cache.end(), "text_services: the oldest layout is not in the cache");
		m_ages.pop_back();
		if (oldest != m_cache.end()) {
			m_cache.erase(oldest);
		}
	}
}

res::tag rnd::default_font(const res::resource_system& resources)
{
	return resources.engine_file(k_default_font_file);
}

res::tag rnd::text_services::default_font() const
{
	return rnd::default_font(m_resources);
}

std::size_t rnd::text_services::cached_layouts() const
{
	std::lock_guard lock(m_cache_mutex);
	return m_cache.size();
}

std::size_t rnd::text_services::deferred_layouts() const
{
	std::lock_guard lock(m_cache_mutex);
	return m_deferred.size();
}

std::shared_ptr<const rnd::text_layout> rnd::text_services::find_deferred(const res::tag& head, std::string_view text,
	const layout_style& style)
{
	std::lock_guard lock(m_cache_mutex);
	if (m_deferred.empty()) {
		return nullptr;
	}
	const auto it = m_deferred.find(deferred_key{ head, std::string(text), style });
	if (it == m_deferred.end()) {
		return nullptr;
	}
	m_deferred_ages.splice(m_deferred_ages.begin(), m_deferred_ages, it->second.age);
	return it->second.layout;
}

void rnd::text_services::drop_deferred_locked(const res::tag& head, std::string_view text, const layout_style& style)
{
	if (m_deferred.empty()) {
		return;
	}
	const auto it = m_deferred.find(deferred_key{ head, std::string(text), style });
	if (it != m_deferred.end()) {
		m_deferred_ages.erase(it->second.age);
		m_deferred.erase(it);
	}
}

void rnd::text_services::drop_deferred_using(const res::tag& tag, std::uint64_t generation)
{
	std::lock_guard lock(m_cache_mutex);
	for (auto it = m_deferred.begin(); it != m_deferred.end();) {
		const bool uses = std::ranges::any_of(it->second.layout->fonts,
			[&](const auto& font) { return font->get_tag() == tag && font->generation() < generation; });
		if (uses) {
			m_deferred_ages.erase(it->second.age);
			it = m_deferred.erase(it);
		} else {
			++it;
		}
	}
}

void rnd::text_services::forget_failed_font(const res::tag& tag)
{
	const std::uint64_t id = known_glyph_font_id(tag);
	if (id == 0 || !m_glyph_fonts.contains(id)) {
		return;
	}
	forget_glyph_font(tag);
	drop_deferred_using(tag, UINT64_MAX);
}

std::shared_ptr<const rnd::text_layout> rnd::text_services::layout(const res::tag& font, const text_request& request,
	std::pmr::memory_resource* scratch)
{
	ASSERT_MSG(on_owner_thread(), "text_services::layout: the owner thread only");
	layout_style style;
	style.size = positive_or_zero(request.size);
	style.box = { positive_or_zero(request.box.x), positive_or_zero(request.box.y) };
	style.wrap = request.wrap;
	style.overflow = request.overflow;
	style.max_lines = request.max_lines;
	style.line_spacing = finite_or(request.line_spacing, 1.0f);
	style.align_h = request.align_h;
	style.align_v = request.align_v;

	bool loading = false;
	font_chain chain = walk_font_chain(font, [&](const res::tag& tag) {
		font_state state = require_font(tag);
		loading = loading || state.loading;
		if (!state.font && !state.loading) {
			forget_failed_font(tag);
		}
		return state.font;
	});
	if (loading) {
		auto deferred = find_deferred(font, request.text, style);
		return deferred ? deferred : not_ready_layout();
	}
	for (const auto& resolved : chain.fonts) {
		note_glyph_font(resolved);
	}
	if (!chain.problems.empty()) {
		report_chain_problems(font, chain.fonts.empty() ? 0 : chain.fonts.front()->generation(), chain.problems);
	}
	// The request is laid out again from here on: a layout kept for it goes (find_cached).
	const key_view key{ request.text, chain.fonts, style };
	if (auto cached = find_cached(font, key)) {
		return cached;
	}

	// Shaped from the fonts the chain resolved to, not looked up again: a font forgotten or loaded anew meanwhile
	// does not change this run.
	const std::span<const std::shared_ptr<const font_resource>> fonts = chain.fonts;
	const basic_shaper shaper([fonts](const res::tag& tag) { return font_state{ font_in(fonts, tag), false }; });
	std::vector<res::tag> tags;
	tags.reserve(fonts.size());
	for (const auto& loaded : fonts) {
		tags.push_back(loaded->get_tag());
	}
	text_layout_params params;
	params.text = request.text;
	params.font_chain = tags;
	params.size = style.size;
	params.box = style.box;
	params.wrap = style.wrap;
	params.overflow = style.overflow;
	params.max_lines = style.max_lines;
	params.line_spacing = style.line_spacing;
	params.align_h = style.align_h;
	params.align_v = style.align_v;

	auto made = std::make_shared<text_layout>();
	made->run = layout_text(params, shaper, scratch);
	made->fonts = std::move(chain.fonts);
	std::shared_ptr<const text_layout> result = std::move(made);
	put_cached(font, key_view{ request.text, result->fonts, style }, result);
	return result;
}

std::uint64_t rnd::text_services::glyph_font_id(const res::tag& tag)
{
	const auto [it, added] = m_glyph_font_ids.try_emplace(tag, m_next_glyph_font_id);
	if (added) {
		++m_next_glyph_font_id;
	}
	return it->second;
}

std::uint64_t rnd::text_services::known_glyph_font_id(const res::tag& tag) const
{
	const auto it = m_glyph_font_ids.find(tag);
	return it != m_glyph_font_ids.end() ? it->second : 0;
}

std::uint64_t rnd::text_services::current_glyph_font_id(const font_resource& font) const
{
	const std::uint64_t id = known_glyph_font_id(font.get_tag());
	const auto it = m_glyph_fonts.find(id);
	return it != m_glyph_fonts.end() && it->second->generation() == font.generation() ? id : 0;
}

void rnd::text_services::note_glyph_font(const std::shared_ptr<const font_resource>& font)
{
	const std::uint64_t id = glyph_font_id(font->get_tag());
	const std::uint64_t generation = font->generation();
	// An older load (a layout made before the reload) would clear the atlas of the newer one.
	const auto known = m_glyph_fonts.find(id);
	if (known != m_glyph_fonts.end() && known->second->generation() >= generation) {
		return;
	}
	// A reloaded font: its cells go with the clear below, and the layouts kept for the old load with them.
	if (known != m_glyph_fonts.end()) {
		drop_deferred_using(font->get_tag(), generation);
	}
	// In this order: the atlas clears and drops the old requests, the feeder stops the old batches and drops what
	// waits, and only then does the lookup give the new load, so no old request is rasterized from new bytes.
	m_atlas->note_font(id, generation);
	if (m_feeder) {
		m_feeder->cancel_font(id, generation);
	}
	m_glyph_fonts.insert_or_assign(id, font);
}

void rnd::text_services::forget_glyph_font(const res::tag& tag)
{
	const std::uint64_t id = known_glyph_font_id(tag);
	if (id == 0) {
		return;
	}
	m_atlas->forget_font(id);
	if (m_feeder) {
		m_feeder->cancel_font(id, UINT64_MAX);
	}
	m_glyph_fonts.erase(id);
}

rnd::glyph_font_source rnd::text_services::glyph_font_of(std::uint64_t id) const
{
	const auto it = m_glyph_fonts.find(id);
	if (it == m_glyph_fonts.end()) {
		return {};
	}
	return glyph_font_source{ .font = it->second, .face_index = it->second->face_index() };
}

void rnd::text_services::set_glyph_rasterizer(std::shared_ptr<const glyph_rasterizer_interface> rasterizer,
	glyph_atlas_feeder::task_port tasks, glyph_feeder_limits limits)
{
	ASSERT_MSG(on_owner_thread(), "text_services::set_glyph_rasterizer: the owner thread only");
	m_feeder.reset();
	if (!rasterizer || !tasks) {
		return;
	}
	m_feeder = std::make_unique<glyph_atlas_feeder>(*m_atlas, std::move(rasterizer),
		[this](std::uint64_t id) { return glyph_font_of(id); }, std::move(tasks), limits);
}

rnd::glyph_atlas_feeder::task_port rnd::text_services::worker_port(ds::task_system& tasks)
{
	using batch_result = glyph_atlas_feeder::batch_result;
	const ds::lifetime* owner = m_tasks_lifetime.get();
	return [&tasks, owner](glyph_atlas_feeder::batch_work work, glyph_atlas_feeder::batch_done done) {
		const auto handle = tasks.run(ds::lane::compute,
			ds::task_desc{ .name = "glyph batch", .category = "fonts", .visible = false }, *owner,
			[work = std::move(work)](ds::task_context& context) { return work(context.stop); });
		// A task that did not finish (cancelled before it ran, or it threw) still ends its batch: the feeder releases
		// the requests a result leaves out.
		handle.then_main(*owner, [done = std::move(done)](ds::task_result<batch_result>& result) {
			if (result.ok() && result.value != nullptr) {
				done(std::move(*result.value));
			} else {
				done(batch_result{});
			}
		});
	};
}

void rnd::text_services::request_glyphs(const text_layout& layout)
{
	ASSERT_MSG(on_owner_thread(), "text_services::request_glyphs: the owner thread only");
	std::vector<std::uint64_t>& ids = m_glyph_ids_scratch;
	ids.clear();
	for (const auto& font : layout.fonts) {
		ids.push_back(current_glyph_font_id(*font));
	}
	for (const glyph_quad& quad : layout.run.quads) {
		if (quad.font_index < ids.size() && ids[quad.font_index] != 0) {
			m_atlas->request(glyph_key{ .font = ids[quad.font_index], .glyph = quad.glyph_index });
		}
	}
}

const rnd::glyph_cell* rnd::text_services::glyph(const text_layout& layout, const glyph_quad& quad) const
{
	ASSERT_MSG(on_owner_thread(), "text_services::glyph: the owner thread only");
	if (quad.font_index >= layout.fonts.size()) {
		return nullptr;
	}
	const std::uint64_t id = current_glyph_font_id(*layout.fonts[quad.font_index]);
	return id != 0 ? m_atlas->find(glyph_key{ .font = id, .glyph = quad.glyph_index }) : nullptr;
}

void rnd::text_services::tick()
{
	ASSERT_MSG(on_owner_thread(), "text_services::tick: the owner thread only");
	if (m_feeder) {
		m_feeder->tick();
	}
	// The atlas reports a problem once per clear: after one, those still true come again.
	if (m_problems_atlas_generation != m_atlas->generation()) {
		m_problems_atlas_generation = m_atlas->generation();
		if (!m_problems.empty()) {
			m_problems.clear();
			++m_problems_generation;
		}
	}
	std::vector<atlas_problem> fresh = m_atlas->take_problems();
	if (!fresh.empty()) {
		m_problems.insert(m_problems.end(), std::make_move_iterator(fresh.begin()),
			std::make_move_iterator(fresh.end()));
		++m_problems_generation;
	}
}

std::size_t rnd::text_services::flush_glyph_uploads()
{
	ASSERT_MSG(on_owner_thread(), "text_services::flush_glyph_uploads: the owner thread only");
	return m_atlas->flush_uploads();
}

std::shared_ptr<rnd::material_desc> rnd::text_services::text_material(text_render_mode mode)
{
	ASSERT_MSG(on_owner_thread(), "text_services::text_material: the owner thread only");
	text_materials::engine_material& material = m_materials->by_mode[static_cast<std::size_t>(mode)];
	if (!material.file.is_valid()) {
		material.file = m_resources.engine_file(mode == text_render_mode::cutout ? "materials/text_sdf_cutout.material.desc"
			: "materials/text_sdf.material.desc");
		m_resources.watch(material.file, this, [&material](const res::tag&) { material.wanted = true; });
	}
	if (material.wanted) {
		material.wanted = false;
		material.next = m_resources.require<material_desc>(material.file);
	}
	if (material.next.is_valid() && (material.next.is_ready() || material.next.has_error())) {
		if (material.next.is_ready()) {
			material.current = material.next;
		}
		material.next = {};
	}
	return material.current.get();
}

rnd::texture_id rnd::text_services::page_texture(std::uint32_t page) const
{
	return m_page_texture ? m_page_texture(page) : texture_id{};
}

const rnd::glyph_atlas& rnd::text_services::atlas() const noexcept
{
	return *m_atlas;
}

const std::vector<rnd::atlas_problem>& rnd::text_services::problems() const noexcept
{
	return m_problems;
}

std::uint64_t rnd::text_services::problems_generation() const noexcept
{
	return m_problems_generation;
}

res::tag rnd::text_services::glyph_font_tag(std::uint64_t id) const
{
	ASSERT_MSG(on_owner_thread(), "text_services::glyph_font_tag: main thread only");
	for (const auto& [tag, known] : m_glyph_font_ids) {
		if (known == id) return tag;
	}
	return {};
}

bool rnd::text_services::on_owner_thread() const noexcept
{
	return std::this_thread::get_id() == m_owner_thread;
}

rnd::text_measure rnd::measure_text(text_services& services, const res::tag& font, const text_request& request,
	std::pmr::memory_resource* scratch)
{
	const std::shared_ptr<const text_layout> laid_out = services.layout(font, request, scratch);
	if (laid_out->run.status != layout_status::ok) {
		return {};
	}
	text_measure result;
	result.size = laid_out->run.bounds;
	result.lines = laid_out->run.lines;
	result.truncated = laid_out->run.truncated;
	result.ready = true;
	result.font_missing = laid_out->fonts.empty();
	return result;
}
