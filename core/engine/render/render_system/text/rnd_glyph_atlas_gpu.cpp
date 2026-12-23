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
	out.make_page = [this](std::uint32_t page, int page_size) { return make_page(page, page_size); };
	out.upload = [this](std::uint32_t page, const atlas_region& region, std::span<const std::uint8_t> pixels) {
		upload(page, region, pixels);
	};
	out.page_texture = [this](std::uint32_t index) { return page(index); };
	return out;
}

bool rnd::glyph_atlas_gpu_pages::make_page(std::uint32_t page, int page_size)
{
	ASSERT_MSG(m_textures.on_owner_thread(), "glyph_atlas_gpu_pages::make_page: main thread only");
	ASSERT_MSG(page == m_pages.size(), "glyph atlas page {} made out of order ({} made)", page, m_pages.size());
	if (page >= m_pages.size()) {
		m_pages.resize(static_cast<std::size_t>(page) + 1);
	}
	// Each page uploads page_size^2 zero bytes once, at creation; the atlas makes at most max_bytes / page bytes pages.
	const auto side = static_cast<std::size_t>(page_size > 0 ? page_size : 0);
	const res::tag tag = page_tag(page);
	const texture_id id = m_textures.generate(tag, glm::ivec2{ page_size, page_size }, driver::texture_header::TYPE::R8,
		std::vector<unsigned char>(side * side, 0));
	if (!id.is_valid()) {
		egLOG_WARN("fonts", "glyph atlas page {} of {} px has no texture: its glyphs are not drawn", page, page_size);
		return false;
	}
	// generate keeps a texture the tag already has, which need not be a page.
	const driver::texture_header& made = m_textures.info(id);
	const auto side_px = static_cast<std::uint32_t>(side);
	const bool is_page = made.type == driver::TEXTURE_TYPE::TEXTURE_2D && made.data.format == driver::texture_header::TYPE::R8
		&& made.data.extent.width == side_px && made.data.extent.height == side_px && made.data.mip_levels <= 1;
	if (!ENGINE_VERIFY(is_page, "glyph atlas page {}: '{}' is already a texture of {}x{} that is not an R8 page of {} px; "
		"the page has no texture", page, tag.view(), made.data.extent.width, made.data.extent.height, page_size)) {
		return false;
	}
	m_pages[page] = id;
	return true;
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
