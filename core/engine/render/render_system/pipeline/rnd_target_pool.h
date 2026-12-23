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
#include <string>
#include <string_view>
#include <vector>

namespace rnd
{
	class texture_manager;

	// The temporary targets of the pipelines (EPIC-85 section 3.2, #1621). A view takes one when a pass first writes it and
	// gives it back when it is done, so views that run one after the other share the targets of a size. A target taken holds
	// what an earlier view of the same picture drew there in this frame, if holds_layer_of() says so, else nothing defined. The textures are the texture manager's, so stats() counts their bytes. Main thread only.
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
			// The picture the view draws: the output (an invalid tag: the window) and the rectangle in it.
			const res::tag* output = &res::tag::null;
			glm::ivec4 rect{ 0 };
		};

		// `textures` must outlive the pool.
		explicit target_pool(texture_manager& textures);
		target_pool(const target_pool&) = delete;
		target_pool& operator=(const target_pool&) = delete;

		// Once per frame, before the first take.
		void begin_frame();
		// A view of this frame draws over the picture and wants the depth the views below left (camera_clear::none): views of
		// other pictures get other depth targets until the next frame. `output` must live as long.
		void keep_depth_of(const res::tag& output, const glm::ivec4& rect);

		// A free target like `wanted`, the one that holds a layer of its picture first, made when there is none; `none` when it
		// cannot be made (logged once per name and size). Making one first frees those of
		// its format and usage that neither this frame nor the last one took: a window being resized asks for another size
		// every frame, and would otherwise pile up grace_frames of them.
		std::uint32_t take(const request& wanted);
		void give_back(std::uint32_t target);
		// A view that draws into the rectangle `rect` of `output` (an invalid tag: the window) wrote the taken target.
		void set_written(std::uint32_t target, const res::tag& output, const glm::ivec4& rect);
		// Whether the last view that wrote the target did it in this frame and for the same rectangle of the same output: then
		// the two are layers of one picture, and what it holds belongs to both.
		bool holds_layer_of(std::uint32_t target, const res::tag& output, const glm::ivec4& rect) const;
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
			// Of the view that wrote it last.
			res::tag output;
			glm::ivec4 rect{ 0 };
			bool alive = false;
			bool taken = false;
		};

		struct kept_picture
		{
			const res::tag* output = nullptr;
			glm::ivec4 rect{ 0 };
		};

		struct failed_target
		{
			std::string name;
			glm::ivec2 size{ 0 };
		};

		std::vector<entry>::iterator find_free(const request& wanted);
		bool written_now_for(const entry& e, const res::tag& output, const glm::ivec4& rect) const;
		bool is_kept(const entry& e) const;
		void report_failure(const request& wanted);
		void make(entry& e);
		void free(entry& e);

		texture_manager& m_textures;
		// A freed entry is used again for the next target made, so the tags stay few.
		std::vector<entry> m_entries;
		std::vector<kept_picture> m_kept;
		std::vector<failed_target> m_failures;
		std::uint64_t m_frame = 0;
	};
}
