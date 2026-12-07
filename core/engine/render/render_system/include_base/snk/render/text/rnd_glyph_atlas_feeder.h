#pragma once

#include <snk/common/snk_api.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace rnd
{
	// A font a batch is rasterized from; `font` empty when the id names no loaded font.
	struct glyph_font_source
	{
		std::shared_ptr<const font_resource> font;
		std::uint32_t face_index = 0;
	};

	struct glyph_feeder_limits
	{
		std::size_t max_glyphs_per_batch = 128;
		std::size_t max_batches_in_flight = 2;
	};

	// Feeds glyph_atlas::take_requests to a rasterizer in batches and hands the results back to the atlas (EPIC-68
	// section 4.2). Main thread only, like the atlas; only the work of a batch runs elsewhere.
	class SNK_API glyph_atlas_feeder
	{
	public:
		using batch_result = glyph_rasterizer_interface::batch_result;
		// Maps the atlas's opaque font id to its font.
		using font_lookup = std::function<glyph_font_source(std::uint64_t font)>;
		using batch_work = std::function<batch_result(std::stop_token stop)>;
		using batch_done = std::function<void(batch_result result)>;
		// Runs `work` (on a worker, ds::lane::compute) and then calls `done` exactly once with its result, on the main
		// thread; a batch whose done never comes keeps its slot of max_batches_in_flight. Tests may run both at once
		// inside the call. A stop of the port's own token (a worker pool shutting down) drops the batch's cancelled
		// requests: they are released in the atlas (glyph_atlas::release), so a later request queues them again.
		using task_port = std::function<void(batch_work work, batch_done done)>;

		// `atlas` outlives the feeder; every submitted work holds `rasterizer`.
		glyph_atlas_feeder(glyph_atlas& atlas, std::shared_ptr<const glyph_rasterizer_interface> rasterizer,
			font_lookup lookup, task_port tasks, glyph_feeder_limits limits = {});
		// Cancels every batch in flight: a work not started yet returns without rasterizing, and done does nothing. The
		// requests of those batches and the waiting ones are released in the atlas.
		~glyph_atlas_feeder();
		glyph_atlas_feeder(const glyph_atlas_feeder&) = delete;
		glyph_atlas_feeder& operator=(const glyph_atlas_feeder&) = delete;

		// Takes the atlas's new requests and submits batches of one font each while fewer than max_batches_in_flight
		// are running; the rest wait here for a later tick. Requests of a font the lookup has not loaded fail; those of
		// another generation than the lookup's font are dropped (the atlas clears on its note_font). Every request the
		// feeder drops without a raster or a failure is released in the atlas. A rasterizer that throws fails every request
		// of its batch with the exception's message.
		void tick();
		// Stops the batches of `font` in flight whose requests are of a font generation below `generation`, and drops
		// such waiting requests: their results reach the atlas neither as rasters nor as failures. Pass the new
		// generation after a reload (note_font), UINT64_MAX after the atlas forgets the font.
		void cancel_font(std::uint64_t font, std::uint64_t generation);

		std::size_t waiting() const noexcept { return m_waiting.size(); }
		std::size_t in_flight() const noexcept { return m_batches.size(); }

	private:
		struct batch
		{
			std::uint64_t id = 0;
			std::uint64_t font = 0;
			std::uint64_t font_generation = 0;
			std::stop_source stop;
			// Released in the atlas when the batch ends: those its result placed or failed are no longer in flight there.
			std::vector<glyph_request> requests;
		};

		void release(std::span<const glyph_request> requests);

		void finish(std::uint64_t id, batch_result result);

		glyph_atlas& m_atlas;
		std::shared_ptr<const glyph_rasterizer_interface> m_rasterizer;
		font_lookup m_lookup;
		task_port m_tasks;
		glyph_feeder_limits m_limits;
		std::vector<glyph_request> m_taken;
		std::vector<glyph_request> m_waiting;
		std::vector<batch> m_batches;
		std::uint64_t m_next_id = 1;
		// Done callbacks may run after the feeder is gone: they check this flag first.
		std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
	};
}
