#include <snk/render/text/rnd_text_services.h>

#include <snk/common/logger/engine_log.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/resource/res_system.h>

#include <bit>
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

	std::shared_ptr<const rnd::glyph_run> not_ready_run()
	{
		auto run = std::make_shared<rnd::glyph_run>();
		run->status = rnd::layout_status::not_ready;
		return run;
	}
}

std::size_t rnd::text_services::cache_key_hash::operator()(const cache_key& key) const
{
	std::size_t seed = std::hash<std::string>{}(key.text);
	for (const auto& [tag, generation] : key.fonts) {
		mix(seed, std::hash<res::tag>{}(tag));
		mix(seed, std::hash<std::uint64_t>{}(generation));
	}
	mix(seed, std::bit_cast<std::uint32_t>(key.size));
	mix(seed, std::bit_cast<std::uint32_t>(key.box.x));
	mix(seed, std::bit_cast<std::uint32_t>(key.box.y));
	mix(seed, static_cast<std::size_t>(key.wrap));
	mix(seed, static_cast<std::size_t>(key.overflow));
	mix(seed, key.max_lines);
	mix(seed, std::bit_cast<std::uint32_t>(key.line_spacing));
	mix(seed, static_cast<std::size_t>(key.align_h));
	mix(seed, static_cast<std::size_t>(key.align_v));
	return seed;
}

rnd::text_services::text_services(res::resource_system& resources, std::size_t cache_entries)
	: m_resources(resources)
	, m_shaper([this](const res::tag& tag) { return loaded_font(tag); })
	, m_cache_entries(cache_entries)
{
}

rnd::text_services::~text_services()
{
	for (const res::tag& tag : m_watched) {
		m_resources.unwatch(tag, this);
	}
}

const rnd::text_shaper_interface& rnd::text_services::shaper() const
{
	return m_shaper;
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

rnd::font_state rnd::text_services::loaded_font(const res::tag& tag) const
{
	std::lock_guard lock(m_fonts_mutex);
	const auto it = m_fonts.find(tag);
	// Forgotten since layout() asked for it: its file changed, the run is laid out again with the new font.
	return it != m_fonts.end() ? state_of(it->second->handle) : font_state{ nullptr, true };
}

void rnd::text_services::forget_font(const res::tag& tag)
{
	std::lock_guard lock(m_fonts_mutex);
	m_fonts.erase(tag);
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

std::shared_ptr<const rnd::glyph_run> rnd::text_services::find_cached(const cache_key& key)
{
	std::lock_guard lock(m_cache_mutex);
	const auto it = m_cache.find(key);
	if (it == m_cache.end()) {
		return nullptr;
	}
	m_ages.splice(m_ages.begin(), m_ages, it->second.age);
	return it->second.run;
}

void rnd::text_services::put_cached(cache_key key, std::shared_ptr<const glyph_run> run)
{
	if (m_cache_entries == 0) {
		return;
	}
	std::lock_guard lock(m_cache_mutex);
	const auto [it, inserted] = m_cache.try_emplace(std::move(key), cache_entry{ std::move(run), {} });
	if (!inserted) {
		return;
	}
	m_ages.push_front(&it->first);
	it->second.age = m_ages.begin();
	while (m_cache.size() > m_cache_entries) {
		const auto oldest = m_cache.find(*m_ages.back());
		m_ages.pop_back();
		m_cache.erase(oldest);
	}
}

std::size_t rnd::text_services::cached_layouts() const
{
	std::lock_guard lock(m_cache_mutex);
	return m_cache.size();
}

std::shared_ptr<const rnd::glyph_run> rnd::text_services::layout(const res::tag& font, const text_request& request,
	std::pmr::memory_resource* scratch)
{
	bool loading = false;
	const font_chain chain = walk_font_chain(font, [&](const res::tag& tag) {
		font_state state = require_font(tag);
		loading = loading || state.loading;
		return state.font;
	});
	if (loading) {
		return not_ready_run();
	}
	if (!chain.problems.empty()) {
		report_chain_problems(font, chain.fonts.empty() ? 0 : chain.fonts.front()->generation(), chain.problems);
	}

	cache_key key;
	key.text = std::string(request.text);
	key.fonts.reserve(chain.fonts.size());
	for (const auto& loaded : chain.fonts) {
		key.fonts.emplace_back(loaded->get_tag(), loaded->generation());
	}
	key.size = request.size;
	key.box = request.box;
	key.wrap = request.wrap;
	key.overflow = request.overflow;
	key.max_lines = request.max_lines;
	key.line_spacing = request.line_spacing;
	key.align_h = request.align_h;
	key.align_v = request.align_v;
	if (auto cached = find_cached(key)) {
		return cached;
	}

	std::vector<res::tag> tags;
	tags.reserve(key.fonts.size());
	for (const auto& entry : key.fonts) {
		tags.push_back(entry.first);
	}
	text_layout_params params;
	params.text = request.text;
	params.font_chain = tags;
	params.size = request.size;
	params.box = request.box;
	params.wrap = request.wrap;
	params.overflow = request.overflow;
	params.max_lines = request.max_lines;
	params.line_spacing = request.line_spacing;
	params.align_h = request.align_h;
	params.align_v = request.align_v;
	glyph_run run = layout_text(params, m_shaper, scratch);
	if (run.status != layout_status::ok) {
		return std::make_shared<const glyph_run>(std::move(run));
	}
	auto shared = std::make_shared<const glyph_run>(std::move(run));
	put_cached(std::move(key), shared);
	return shared;
}

rnd::text_measure rnd::measure_text(text_services& services, const res::tag& font, const text_request& request,
	std::pmr::memory_resource* scratch)
{
	const std::shared_ptr<const glyph_run> run = services.layout(font, request, scratch);
	if (run->status != layout_status::ok) {
		return {};
	}
	text_measure result;
	result.size = run->bounds;
	result.lines = run->lines;
	result.truncated = run->truncated;
	result.ready = true;
	return result;
}
