#pragma once
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_handle.h>
#include <snk/driver/rnd_texture_interface.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace rnd
{
	class texture_manager;

	// The temporary targets of the pipelines (EPIC-85 section 3.2, #1621). A view takes one when a pass first writes it and
	// gives it back when it is done, so views that run one after the other share the targets of a size. A target taken holds
	// what the view before left there in this frame, if holds_this_frame() says so, else nothing defined. The textures are the texture manager's, so stats() counts their bytes. Main thread only.
	class SNK_API target_pool
	{
	public:
		// A target nobody took for this many frames is freed.
		static constexpr std::uint64_t grace_frames = 8;
		static constexpr std::uint32_t none = ~0u;

		struct request
		{
			// The pipeline's name of the target; names the texture, not part of what makes two targets the same.
			std::string_view name;
			driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
			driver::texture_usage usage = driver::texture_usage::color_target;
			glm::ivec2 size{ 0 };
			render_targets::sampling sampling{};
		};

		// `textures` must outlive the pool.
		explicit target_pool(texture_manager& textures);
		target_pool(const target_pool&) = delete;
		target_pool& operator=(const target_pool&) = delete;

		// Once per frame, before the first take.
		void begin_frame();

		// A free target like `wanted`, made when there is none; `none` when it cannot be made. Making one first frees those of
		// its format and usage that neither this frame nor the last one took: a window being resized asks for another size
		// every frame, and would otherwise pile up grace_frames of them.
		std::uint32_t take(const request& wanted);
		// `written`: a pass drew into it, so the next view of the frame that takes it finds that.
		void give_back(std::uint32_t target, bool written);
		// Whether a view wrote the target earlier in this frame and gave it back.
		bool holds_this_frame(std::uint32_t target) const;
		// The texture of a taken target.
		driver::texture_handle texture(std::uint32_t target) const;

		// Targets that have a texture now.
		std::size_t size() const noexcept;

	private:
		static constexpr std::uint64_t never = ~std::uint64_t{ 0 };

		struct entry
		{
			res::tag tag;
			texture_id texture;
			driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
			driver::texture_usage usage = driver::texture_usage::color_target;
			glm::ivec2 size{ 0 };
			render_targets::sampling sampling{};
			std::uint64_t last_taken = 0;
			std::uint64_t last_written = never;
			bool alive = false;
			bool taken = false;
		};

		void make(entry& e);
		void free(entry& e);

		texture_manager& m_textures;
		// A freed entry is used again for the next target made, so the tags stay few.
		std::vector<entry> m_entries;
		std::uint64_t m_frame = 0;
	};
}
