#include <snk/render/text/rnd_text_services.h>

#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/resource/res_system.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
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

rnd::text_services::text_services(res::resource_system& resources, std::size_t cache_entries)
	: m_resources(resources)
	, m_cache_entries(cache_entries)
{
}

rnd::text_services::~text_services()
{
	for (const res::tag& tag : m_watched) {
		m_resources.unwatch(tag, this);
	}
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
	// Layouts with the old font would keep its bytes loaded until the LRU drops them.
	std::lock_guard lock(m_cache_mutex);
	for (auto it = m_cache.begin(); it != m_cache.end();) {
		const bool uses = std::ranges::any_of(it->first.fonts,
			[&tag](const auto& font) { return font->get_tag() == tag; });
		if (uses) {
			m_ages.erase(it->second.age);
			it = m_cache.erase(it);
		} else {
			++it;
		}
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

std::shared_ptr<const rnd::text_layout> rnd::text_services::find_cached(const key_view& key)
{
	std::lock_guard lock(m_cache_mutex);
	const auto it = m_cache.find(key);
	if (it == m_cache.end()) {
		return nullptr;
	}
	m_ages.splice(m_ages.begin(), m_ages, it->second.age);
	return it->second.layout;
}

void rnd::text_services::put_cached(const key_view& key, std::shared_ptr<const text_layout> layout)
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
	const auto it = m_cache.emplace(std::move(owned), cache_entry{ std::move(layout), {} }).first;
	m_ages.push_front(&it->first);
	it->second.age = m_ages.begin();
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

bool rnd::text_services::on_owner_thread() const
{
	return std::this_thread::get_id() == m_owner;
}

std::size_t rnd::text_services::cached_layouts() const
{
	std::lock_guard lock(m_cache_mutex);
	return m_cache.size();
}

std::shared_ptr<const rnd::text_layout> rnd::text_services::layout(const res::tag& font, const text_request& request,
	std::pmr::memory_resource* scratch)
{
	ASSERT_MSG(on_owner_thread(), "text_services::layout: the main thread only, it asks the resource system for fonts");
	bool loading = false;
	font_chain chain = walk_font_chain(font, [&](const res::tag& tag) {
		font_state state = require_font(tag);
		loading = loading || state.loading;
		return state.font;
	});
	if (loading) {
		return not_ready_layout();
	}
	if (!chain.problems.empty()) {
		report_chain_problems(font, chain.fonts.empty() ? 0 : chain.fonts.front()->generation(), chain.problems);
	}

	layout_style style;
	style.size = positive_or_zero(request.size);
	style.box = { positive_or_zero(request.box.x), positive_or_zero(request.box.y) };
	style.wrap = request.wrap;
	style.overflow = request.overflow;
	style.max_lines = request.max_lines;
	style.line_spacing = finite_or(request.line_spacing, 1.0f);
	style.align_h = request.align_h;
	style.align_v = request.align_v;
	const key_view key{ request.text, chain.fonts, style };
	if (auto cached = find_cached(key)) {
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
	put_cached(key_view{ request.text, result->fonts, style }, result);
	return result;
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
