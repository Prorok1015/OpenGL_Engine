#include "rnd_target_pool.h"
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/common/engine_assert.h>

#include <algorithm>
#include <format>

namespace
{
	bool same_sampling(const rnd::render_targets::sampling& a, const rnd::render_targets::sampling& b)
	{
		return a.min == b.min && a.mag == b.mag && a.wrap == b.wrap;
	}
}

rnd::target_pool::target_pool(texture_manager& textures)
	: m_textures(textures)
{
}

void rnd::target_pool::begin_frame()
{
	++m_frame;
	for (entry& e : m_entries) {
		if (e.alive && !e.taken && e.last_taken + grace_frames < m_frame) {
			free(e);
		}
	}
}

std::uint32_t rnd::target_pool::take(const request& wanted)
{
	const auto fits = [&](const entry& e) {
		return e.alive && !e.taken && e.format == wanted.format && e.usage == wanted.usage && e.size == wanted.size
			&& same_sampling(e.sampling, wanted.sampling);
	};
	auto found = std::ranges::find_if(m_entries, fits);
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
	const entry& e = m_entries[target];
	return e.last_written == m_frame && e.output == output && e.rect == rect;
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
	e.texture = m_textures.generate(e.tag, header);
	e.alive = m_textures.is_ready(e.texture);
	e.last_written = never;
}

void rnd::target_pool::free(entry& e)
{
	m_textures.remove(e.tag);
	e.alive = false;
}
