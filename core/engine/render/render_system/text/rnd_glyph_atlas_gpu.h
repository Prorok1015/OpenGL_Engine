#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <cstdint>
#include <span>
#include <vector>

namespace rnd
{
	class texture_manager;

	// The pages of the glyph atlas as R8 textures of the texture manager (#1653), tagged page_tag(n). Engine-internal: the
	// render init owns one next to text_services. Main thread only.
	class SNK_API glyph_atlas_gpu_pages
	{
	public:
		explicit glyph_atlas_gpu_pages(texture_manager& textures);
		// Removes the pages' textures: destroyed after the text_services its ports went to, before the texture manager.
		~glyph_atlas_gpu_pages();
		glyph_atlas_gpu_pages(const glyph_atlas_gpu_pages&) = delete;
		glyph_atlas_gpu_pages& operator=(const glyph_atlas_gpu_pages&) = delete;

		static res::tag page_tag(std::uint32_t page);

		// Ports that call this object: it must outlive the atlas they are given to.
		glyph_atlas_ports ports();

		// False when the page got no R8 texture of page_size (none could be made, or its tag holds another texture).
		bool make_page(std::uint32_t page, int page_size);
		void upload(std::uint32_t page, const atlas_region& region, std::span<const std::uint8_t> pixels);
		// No id for a page that was not made (or whose texture could not be).
		texture_id page(std::uint32_t page) const noexcept;
		std::uint32_t pages() const noexcept { return static_cast<std::uint32_t>(m_pages.size()); }

	private:
		texture_manager& m_textures;
		std::vector<texture_id> m_pages;
	};
}
