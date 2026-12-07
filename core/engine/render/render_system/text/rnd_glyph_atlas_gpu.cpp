#include "rnd_glyph_atlas_gpu.h"

#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <cstddef>
#include <format>
#include <vector>

rnd::glyph_atlas_gpu_pages::glyph_atlas_gpu_pages(texture_manager& textures)
	: m_textures(textures)
{
}

rnd::glyph_atlas_gpu_pages::~glyph_atlas_gpu_pages()
{
	for (std::uint32_t index = 0; index < m_pages.size(); ++index) {
		if (m_pages[index].is_valid()) {
			m_textures.remove(page_tag(index));
		}
	}
}

res::tag rnd::glyph_atlas_gpu_pages::page_tag(std::uint32_t page)
{
	return res::tag{ res::tag::memory, std::format("glyph_atlas/page_{}", page) };
}

rnd::glyph_atlas_ports rnd::glyph_atlas_gpu_pages::ports()
{
	glyph_atlas_ports out;
	out.make_page = [this](std::uint32_t page, int page_size) { make_page(page, page_size); };
	out.upload = [this](std::uint32_t page, const atlas_region& region, std::span<const std::uint8_t> pixels) {
		upload(page, region, pixels);
	};
	return out;
}

void rnd::glyph_atlas_gpu_pages::make_page(std::uint32_t page, int page_size)
{
	ASSERT_MSG(m_textures.on_owner_thread(), "glyph_atlas_gpu_pages::make_page: main thread only");
	ASSERT_MSG(page == m_pages.size(), "glyph atlas page {} made out of order ({} made)", page, m_pages.size());
	if (page >= m_pages.size()) {
		m_pages.resize(static_cast<std::size_t>(page) + 1);
	}
	const auto side = static_cast<std::size_t>(page_size > 0 ? page_size : 0);
	m_pages[page] = m_textures.generate(page_tag(page), glm::ivec2{ page_size, page_size },
		driver::texture_header::TYPE::R8, std::vector<unsigned char>(side * side, 0));
	if (!m_pages[page].is_valid()) {
		egLOG_WARN("fonts", "glyph atlas page {} of {} px has no texture: its glyphs are not drawn", page, page_size);
	}
}

void rnd::glyph_atlas_gpu_pages::upload(std::uint32_t page, const atlas_region& region,
	std::span<const std::uint8_t> pixels)
{
	const texture_id id = this->page(page);
	// make_page already warned about a page without a texture.
	if (!id.is_valid() || region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0) {
		return;
	}
	driver::texture_region target;
	target.x = static_cast<std::uint32_t>(region.x);
	target.y = static_cast<std::uint32_t>(region.y);
	target.width = static_cast<std::uint32_t>(region.width);
	target.height = static_cast<std::uint32_t>(region.height);
	m_textures.update_region(id, target, pixels);
}

rnd::texture_id rnd::glyph_atlas_gpu_pages::page(std::uint32_t page) const noexcept
{
	return page < m_pages.size() ? m_pages[page] : texture_id{};
}
