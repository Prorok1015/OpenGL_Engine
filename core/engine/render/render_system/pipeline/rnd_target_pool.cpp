#include "rnd_target_pool.h"
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>

#include <algorithm>
#include <format>

namespace
{
	bool same_sampling(const rnd::render_targets::sampling& a, const rnd::render_targets::sampling& b)
	{
		return a.min == b.min && a.mag == b.mag && a.wrap == b.wrap && a.compare == b.compare
			&& a.fixed_extent == b.fixed_extent;
	}
}

rnd::target_pool::target_pool(texture_manager& textures)
	: m_textures(textures)
{
}

void rnd::target_pool::begin_frame()
{
	++m_frame;
	m_kept.clear();
	for (entry& e : m_entries) {
		if (e.alive && !e.taken && e.last_taken + grace_frames < m_frame) {
			free(e);
		}
	}
}

void rnd::target_pool::keep_depth_of(const res::tag& output, const glm::ivec4& rect)
{
	m_kept.push_back({ &output, rect });
}

bool rnd::target_pool::written_now_for(const entry& e, const res::tag& output, const glm::ivec4& rect) const
{
	return e.last_written == m_frame && e.output == output && e.rect == rect;
}

bool rnd::target_pool::is_kept(const entry& e) const
{
	return e.last_written == m_frame && driver::has_usage(e.usage, driver::texture_usage::depth_target)
		&& std::ranges::any_of(m_kept, [&](const kept_picture& kept) { return written_now_for(e, *kept.output, kept.rect); });
}

std::vector<rnd::target_pool::entry>::iterator rnd::target_pool::find_free(const request& wanted)
{
	auto best = m_entries.end();
	for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
		const bool fits = it->alive && !it->taken && it->format == wanted.format && it->usage == wanted.usage && it->size == wanted.size
			&& same_sampling(it->sampling, wanted.sampling);
		if (!fits) {
			continue;
		}
		if (written_now_for(*it, *wanted.output, wanted.rect)) {
			return it;
		}
		if (is_kept(*it)) {
			continue;
		}
		if (best == m_entries.end() || (best->last_written == m_frame && it->last_written != m_frame)) {
			best = it;
		}
	}
	return best;
}

void rnd::target_pool::report_failure(const request& wanted)
{
	// Bounded: a window being resized asks for another size every frame.
	constexpr std::size_t k_reported_cap = 64;
	const auto same = [&](const failed_target& known) { return known.name == wanted.name && known.size == wanted.size; };
	if (m_failures.size() >= k_reported_cap || std::ranges::any_of(m_failures, same)) {
		return;
	}
	m_failures.push_back({ std::string{ wanted.name }, wanted.size });
	egLOG_ERROR("render", "the pipeline target '{}' of {}x{} cannot be made: the passes that write it are left out", wanted.name,
		wanted.size.x, wanted.size.y);
}

std::uint32_t rnd::target_pool::take(const request& wanted)
{
	auto found = find_free(wanted);
	if (found == m_entries.end()) {
		for (entry& e : m_entries) {
			if (e.alive && !e.taken && e.format == wanted.format && e.usage == wanted.usage && e.last_taken + 1 < m_frame) {
				free(e);
			}
		}
		found = std::ranges::find(m_entries, false, &entry::alive);
		if (found == m_entries.end()) {
			m_entries.emplace_back();
			found = m_entries.end() - 1;
		}
		found->tag = res::tag(res::tag::memory, std::format("__pool_{}_{}", found - m_entries.begin(), wanted.name));
		found->format = wanted.format;
		found->usage = wanted.usage;
		found->size = wanted.size;
		found->sampling = wanted.sampling;
		make(*found);
	} else if (!m_textures.is_ready(found->texture)) {
		// The manager dropped it (clear_cache).
		make(*found);
	}
	if (!found->alive) {
		report_failure(wanted);
		return none;
	}
	found->taken = true;
	found->last_taken = m_frame;
	return static_cast<std::uint32_t>(found - m_entries.begin());
}

void rnd::target_pool::give_back(std::uint32_t target)
{
	ASSERT_MSG(target < m_entries.size() && m_entries[target].taken, "target_pool: target {} is not taken", target);
	m_entries[target].taken = false;
}

void rnd::target_pool::set_written(std::uint32_t target, const res::tag& output, const glm::ivec4& rect)
{
	ASSERT_MSG(target < m_entries.size() && m_entries[target].taken, "target_pool: target {} is not taken", target);
	entry& e = m_entries[target];
	e.last_written = m_frame;
	// The same view in the next frame copies no string.
	if (!(e.output == output)) {
		e.output = output;
	}
	e.rect = rect;
}

bool rnd::target_pool::holds_layer_of(std::uint32_t target, const res::tag& output, const glm::ivec4& rect) const
{
	ASSERT_MSG(target < m_entries.size() && m_entries[target].taken, "target_pool: target {} is not taken", target);
	return written_now_for(m_entries[target], output, rect);
}

rnd::driver::texture_handle rnd::target_pool::texture(std::uint32_t target) const
{
	ASSERT_MSG(target < m_entries.size() && m_entries[target].taken, "target_pool: target {} is not taken", target);
	return m_textures.binding(m_entries[target].texture).handle;
}

std::size_t rnd::target_pool::size() const noexcept
{
	return static_cast<std::size_t>(std::ranges::count(m_entries, true, &entry::alive));
}

void rnd::target_pool::make(entry& e)
{
	driver::texture_header header;
	header.data.extent.width = e.size.x;
	header.data.extent.height = e.size.y;
	header.data.format = e.format;
	header.usage = e.usage;
	header.wrap = e.sampling.wrap;
	header.min = e.sampling.min;
	header.mag = e.sampling.mag;
	header.depth_compare = e.sampling.compare;
	header.fixed_extent = e.sampling.fixed_extent;
	e.texture = m_textures.generate(e.tag, header);
	// generate() gives what is already there under the tag: another pool on these textures uses the same names.
	const driver::texture_header& made = m_textures.info(e.texture);
	e.alive = m_textures.is_ready(e.texture) && made.data.format == e.format && made.usage == e.usage
		&& made.data.extent.width == header.data.extent.width && made.data.extent.height == header.data.extent.height
		&& made.depth_compare == header.depth_compare && made.fixed_extent == header.fixed_extent;
	e.last_written = never;
}

void rnd::target_pool::free(entry& e)
{
	m_textures.remove(e.tag);
	e.alive = false;
}
