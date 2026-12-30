#pragma once
#include <snk/command/cmd_registration.h>
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_handle.h>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rnd
{
	// A frame read back from a render target: 4 bytes (RGBA8) a pixel, the top row first.
	struct captured_image
	{
		glm::ivec2 size{ 0 };
		std::vector<std::byte> rgba;
	};

	// What a request may ask for as the picture (not the target): a longer side or more pixels is refused before the
	// target is read. The defaults are the limits of the service; a caller that serves an untrusted client asks for less.
	struct capture_limits
	{
		int max_side = 8192;
		std::int64_t max_pixels = 32LL * 1024 * 1024;
		// The target itself is read back whole before it is scaled, so this bounds the source: a target with more
		// pixels is refused (status failed) whatever size is asked. The service ceiling applies.
		std::int64_t max_source_pixels = 32LL * 1024 * 1024;
		// With no size asked, the picture is the target scaled down (proportions kept, never up) until it fits max_side
		// and max_pixels, instead of a refusal when the target is bigger than they allow.
		bool fit = false;
	};

	enum class capture_status : std::uint8_t
	{
		ok,
		unknown_view,	// no such id, or none registered
		invalid_size,	// the requested size is too big (a side above max_side, more than max_pixels in all)
		failed,			// the view has no texture, the texture is too big to read back, or the driver cannot read it
		drawing,		// no texture yet, but its owner is drawing one: ask again in a frame or two
	};

	// `error` says why when `status` is not ok.
	struct capture_result
	{
		capture_status status = capture_status::ok;
		captured_image image;
		std::string error;

		bool ok() const { return status == capture_status::ok; }
	};

	// Reads the final render target of a view back to the CPU. The views are named by whoever owns them (the editor
	// registers its scene and game views, a game its own): the service knows ids and how to get the texture of
	// each, nothing about editors or cameras.
	// A capture is a read of the target as the last finished render left it, so it belongs on the frame boundary: the
	// `viewport.capture` command runs in the `tasks` stage, after the previous frame was presented and before the
	// next one renders. Main thread only (the thread of the driver).
	class SNK_API capture_service
	{
	public:
		// The texture a view renders to right now; null while it has none (nothing loaded, view hidden). It is asked
		// on every capture and the handle is checked against the driver then, so a target that was destroyed or made
		// again (a resize) since is a missing target, not a read of whatever took its place.
		using target_provider = std::function<driver::texture_handle()>;

		// `drv` must outlive the service.
		explicit capture_service(driver::driver_interface& drv);
		capture_service(const capture_service&) = delete;
		capture_service& operator=(const capture_service&) = delete;

		// Names a view. An empty or taken id is refused (logged): the handle is then not active. The provider is
		// called on every capture. The handle removes the view; it stays harmless if the service dies first.
		[[nodiscard]] cmd::registration add_target(std::string id, target_provider provider);
		// `coming` (asked when the provider gave nothing): true when the view draws its texture on demand and it is on the way.
		[[nodiscard]] cmd::registration add_target(std::string id, target_provider provider, std::function<bool()> coming);

		bool has_target(std::string_view id) const;
		// In registration order; the first one is what capture() reads for an empty id.
		std::vector<std::string> target_ids() const;

		// Limits on what a capture may allocate: a longer side or more pixels than this is refused (the size of the
		// target counts too, since reading it back is the biggest allocation).
		static constexpr int max_side = 8192;
		static constexpr std::int64_t max_pixels = 32LL * 1024 * 1024;

		// `size` > 0 in a component scales the image to it (nearest neighbour); with one component 0 the other
		// decides and the aspect stays (a derived side above the limit is refused). {0, 0}: the size of the target.
		// `limits` bound the picture; they are checked before the target is read, the derived side included. With limits
		// tighter than the defaults the size of the target has to fit them too when no size is asked.
		capture_result capture(std::string_view id, glm::ivec2 size = { 0, 0 }, capture_limits limits = {}) const;

		// Opaque RGB PNG; the alpha of the target is dropped. Empty for an empty image.
		static std::vector<std::byte> encode_png(const captured_image& image);

	private:
		struct target
		{
			std::uint64_t key = 0;
			std::string id;
			target_provider provider;
			std::function<bool()> coming;
		};

		driver::driver_interface& m_driver;
		std::vector<target> m_targets;
		std::uint64_t m_next_key = 1;
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
	};
}
