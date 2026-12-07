#include <snk/render/text/rnd_glyph_atlas_feeder.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <string_view>
#include <utility>
#include <vector>

#include <snk/common/engine_assert.h>

namespace rnd
{
	namespace
	{
		constexpr std::string_view k_reason_not_loaded = "font is not loaded";
	}

	glyph_atlas_feeder::glyph_atlas_feeder(glyph_atlas& atlas, glyph_rasterizer_interface& rasterizer, font_lookup lookup,
		task_port tasks, glyph_feeder_limits limits)
		: m_atlas(atlas)
		, m_rasterizer(rasterizer)
		, m_lookup(std::move(lookup))
		, m_tasks(std::move(tasks))
		, m_limits(limits)
	{
		ASSERT_MSG(static_cast<bool>(m_lookup) && static_cast<bool>(m_tasks), "glyph atlas feeder needs a font lookup and a task port");
		m_limits.max_glyphs_per_batch = std::max<std::size_t>(m_limits.max_glyphs_per_batch, 1);
		m_limits.max_batches_in_flight = std::max<std::size_t>(m_limits.max_batches_in_flight, 1);
	}

	glyph_atlas_feeder::~glyph_atlas_feeder()
	{
		*m_alive = false;
		for (batch& each : m_batches) {
			each.stop.request_stop();
		}
	}

	void glyph_atlas_feeder::tick()
	{
		m_atlas.take_requests(m_taken);
		m_waiting.insert(m_waiting.end(), m_taken.begin(), m_taken.end());
		// A request queued before a clear of the atlas is stale there: its raster would be dropped.
		const std::uint64_t generation = m_atlas.generation();
		std::erase_if(m_waiting, [generation](const glyph_request& request) { return request.atlas_generation != generation; });
		if (!m_lookup || !m_tasks) {
			return;
		}

		while (!m_waiting.empty() && m_batches.size() < m_limits.max_batches_in_flight) {
			const std::uint64_t font = m_waiting.front().key.font;
			std::vector<glyph_request> requests;
			requests.reserve(std::min(m_limits.max_glyphs_per_batch, m_waiting.size()));
			std::size_t kept = 0;
			for (const glyph_request& request : m_waiting) {
				if (request.key.font == font && requests.size() < m_limits.max_glyphs_per_batch) {
					requests.push_back(request);
				} else {
					m_waiting[kept++] = request;
				}
			}
			m_waiting.resize(kept);

			glyph_font_source source = m_lookup(font);
			if (!source.font) {
				for (const glyph_request& request : requests) {
					m_atlas.fail(request, k_reason_not_loaded);
				}
				continue;
			}

			const std::uint64_t id = m_next_id++;
			m_batches.push_back(batch{ .id = id, .font = font, .stop = {} });
			batch_work work = [rasterizer = &m_rasterizer, source = std::move(source), requests = std::move(requests),
								  own = m_batches.back().stop.get_token()](std::stop_token stop) {
				std::stop_source either;
				const auto on_own = [&either] { either.request_stop(); };
				const std::stop_callback by_feeder(own, on_own);
				const std::stop_callback by_port(stop, on_own);
				const std::vector<std::byte>& bytes = source.font->bytes();
				return rasterizer->rasterize(std::span<const std::byte>{ bytes }, source.face_index, requests,
					either.get_token());
			};
			batch_done done = [alive = m_alive, this, id](batch_result result) {
				if (*alive) {
					finish(id, std::move(result));
				}
			};
			m_tasks(std::move(work), std::move(done));
		}
	}

	void glyph_atlas_feeder::cancel_font(std::uint64_t font)
	{
		for (batch& each : m_batches) {
			if (each.font == font) {
				each.stop.request_stop();
			}
		}
		std::erase_if(m_waiting, [font](const glyph_request& request) { return request.key.font == font; });
	}

	void glyph_atlas_feeder::finish(std::uint64_t id, batch_result result)
	{
		const auto it = std::ranges::find(m_batches, id, &batch::id);
		ASSERT_MSG(it != m_batches.end(), "glyph batch {} finished twice or was never submitted", id);
		if (it == m_batches.end()) {
			return;
		}
		const bool cancelled = it->stop.stop_requested();
		m_batches.erase(it);
		// cancel_font: the font is forgotten or reloaded, so nothing of the batch is current. A fail() here would mark
		// glyphs of a live font as failed until the next clear.
		if (cancelled) {
			return;
		}
		for (glyph_raster& raster : result.rasters) {
			m_atlas.insert(std::move(raster));
		}
		for (const auto& [request, reason] : result.failures) {
			m_atlas.fail(request, reason);
		}
		// Stopped by the task port alone (a worker pool shutting down): still current, so they wait for another batch.
		m_waiting.insert(m_waiting.end(), result.cancelled.begin(), result.cancelled.end());
	}
}
