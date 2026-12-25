#pragma once
#include <cstdint>
#include <snk/render/rnd_render_context.h>
#include <snk/driver/rnd_driver_interface.h>

namespace rnd {
	// A pass of the engine or the editor (render_system::add_render_pass). A module cannot add one, the render system is hidden
	// from it (#1903): its own are pass types (gs::module_context::register_pass_type). Pinned, since the SDK's render_init makes a
	// render system in any storage: raised with any change of its bases or virtual functions (check_vtable_pins.py).
	inline constexpr std::uint32_t render_pass_interface_abi_revision = 1;

	struct render_pass_interface {
		virtual ~render_pass_interface() = default;
		virtual void execute(render_context& context, driver::driver_interface& driver) = 0;

		// A pass that works on the whole frame (it uploads the data of all packets) runs once, over every packet,
		// before the packets are drawn group by group. Every other pass runs once per view of the window (is_window_view)
		// and sees only the packet of that view: after its pipeline, or right before the pipeline lays overlays over it.
		virtual bool once_per_frame() const { return false; }
	};
}
