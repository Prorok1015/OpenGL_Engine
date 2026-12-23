#pragma once
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/render/rnd_render_context.h>
#include <snk/render/rnd_render_packet.hpp>

#include <boost/json/fwd.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The pass types of a render pipeline (EPIC-85 section 4, #1620). The engine's primitives (draw, fullscreen) and code
// passes (debug_lines) implement them, and a module its own code passes (gs::module_context::register_pass_type, #1627). The three
// interfaces are pinned from the first step: +1 on any change to their bases or virtual functions, the module layout key
// mixes the revisions in and tools/ci/vtable_pins.json pins them (#922).
namespace rnd
{
	inline constexpr std::uint32_t view_context_abi_revision = 1;
	inline constexpr std::uint32_t pass_instance_abi_revision = 1;
	inline constexpr std::uint32_t pipeline_pass_type_abi_revision = 1;

	// One view (a camera's packet) as one pass of the pipeline sees it while it runs. Everything that belongs to the view
	// is here; a pass_instance keeps no state of a view, it is shared by all the views of its pipeline.
	class view_context
	{
	public:
		virtual ~view_context() = default;

		// The packet of the view: its camera, draws, lights and sky.
		virtual const render_packet_t& packet() const = 0;
		// What the renderer offers a pass: textures, geometry, programs, materials, set 0.
		virtual render_context& renderer() = 0;
		// Whether the camera draws into a texture rather than the window.
		virtual bool target_is_texture() const = 0;
		// The rectangle of the view in the targets attachments() gave, for set_viewport; the camera's viewport before it.
		virtual glm::ivec4 render_area() const = 0;

		// The attachments of the pass in this view, as its `targets` say: a target the pass loads is attached only when it
		// is there, one it clears (or clears as the camera does) is made first. False when the view has nothing to draw
		// into: a colour target the pass loads is not there. The debug name is the pass's name.
		virtual bool attachments(driver::render_pass_desc& pass) = 0;
		// The texture of the pass's input `index` (its `inputs`, in order); null when it was not written this frame.
		virtual driver::texture_handle input(std::uint32_t index) = 0;

		// The vertex array of the frame's vertex stream (stream_vertex), for the frame_stream_geometry draws; null in a frame
		// without one.
		virtual driver::vertex_array_interface* frame_stream() = 0;
	};

	// One pass of a built pipeline. Made once when the pipeline is built, run in the frame for each view the pass draws.
	// It draws view.packet() only: view.renderer().packets() is the layer group of whichever view is due, and a view that
	// another one shows is drawn while that is a group of its consumer (view_order, #1624).
	// A module's is destroyed when the module unloads, between frames, with the driver still there: what it made of the driver
	// goes in its destructor (destroy_pipelines_of before a shader).
	class pass_instance
	{
	public:
		virtual ~pass_instance() = default;
		virtual void execute(view_context& view, driver::driver_interface& driver) = 0;
	};

	// A kind of pass a pipeline's `primitive` names. `pass` is the pass as the pipeline merged it (its JSON).
	class pipeline_pass_type
	{
	public:
		virtual ~pipeline_pass_type() = default;

		virtual std::string_view name() const = 0;
		// The schema of the pass fields the type reads beyond the common ones; empty when it reads only those.
		virtual std::string_view params_schema() const = 0;
		// What is wrong with `pass` for this type, one message each, beyond what the pipeline checks for every pass.
		virtual void validate(const boost::json::object& pass, std::vector<std::string>& problems) const = 0;
		// The instance for one pass of a pipeline; null when `pass` cannot make one (validate says why).
		virtual std::unique_ptr<pass_instance> create(const boost::json::object& pass) const = 0;
	};
}
