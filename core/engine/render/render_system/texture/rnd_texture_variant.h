#pragma once
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/image/img_ktx2.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ds { class task_system; }

namespace rnd
{
	// The tag of a downscaled variant of a texture (#1611): `<texture>?max=N`, N in 1..16384.
	inline constexpr std::uint32_t k_max_variant_side = 16384;

	struct variant_split
	{
		// The desc of the texture: the tag without its query (the tag itself when it has none).
		res::tag source;
		// 0 for a tag without a query.
		std::uint32_t max_side = 0;
		// Why the query is not the one form that is understood; empty when it is, or when there is none.
		std::string problem;
	};

	variant_split split_texture_variant(const res::tag& tag);

	// The pixels of a variant as a worker made them: rows bottom first, `format` of as many channels as the picture had.
	struct variant_image
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
		std::vector<unsigned char> bytes;
		// Instead of `bytes` for a compressed picture: its levels from `first_level` on.
		std::shared_ptr<const img::block_image> blocks;
		std::uint32_t first_level = 0;

		std::uint64_t byte_size() const;
	};

	// What the loader of a texture type says when a variant is asked for: its picture is not there yet, it will never be, or the
	// work to do on a worker. The work holds its own references to what it reads and touches nothing the main thread owns.
	struct variant_plan
	{
		enum class state : std::uint8_t { waiting, failed, work };
		state what = state::waiting;
		std::function<std::optional<variant_image>()> work;
	};
	using variant_begin_fn = std::function<variant_plan(const res::res_handle<rnd::texture_desc>& txm, std::uint32_t max_side)>;
	using variant_finish_fn = std::function<driver::texture_owner(driver::driver_interface* drv, const rnd::texture_desc& txm, variant_image&& image)>;

	// The engine-internal way into the variants of a texture_manager (not an SDK interface): a loader per texture type and the
	// task system the workers run on (none: the work runs at once on the main thread).
	struct SNK_API variant_access
	{
		static void register_loader(texture_manager& textures, const std::string& txm_type, variant_begin_fn begin, variant_finish_fn finish);
		static void set_task_system(texture_manager& textures, ds::task_system* tasks);
	};
}
