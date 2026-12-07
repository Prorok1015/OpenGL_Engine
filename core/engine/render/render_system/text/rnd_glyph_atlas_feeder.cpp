#include <snk/render/text/rnd_glyph_atlas_feeder.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <snk/common/engine_assert.h>

namespace rnd
{
	namespace
	{
		constexpr std::string_view k_reason_not_loaded = "font is not loaded";

		glyph_atlas_feeder::batch_result all_failed(std::span<const glyph_request> requests, std::string_view reason)
		{
			glyph_atlas_feeder::batch_result result;
			result.failures.reserve(requests.size());
			for (const glyph_request& request : requests) {
				result.failures.emplace_back(request, std::string{ reason });
			}
			return result;
		}
	}

	glyph_atlas_feeder::glyph_atlas_feeder(glyph_atlas& atlas, std::shared_ptr<const glyph_rasterizer_interface> rasterizer,
		font_lookup lookup, task_port tasks, glyph_feeder_limits limits)
		: m_atlas(atlas)
		, m_rasterizer(std::move(rasterizer))
		, m_lookup(std::move(lookup))
		, m_tasks(std::move(tasks))
		, m_limits(limits)
	{
		ASSERT_MSG(m_rasterizer != nullptr && static_cast<bool>(m_lookup) && static_cast<bool>(m_tasks),
			"glyph atlas feeder needs a rasterizer, a font lookup and a task port");
		m_limits.max_glyphs_per_batch = std::max<std::size_t>(m_limits.max_glyphs_per_batch, 1);
		m_limits.max_batches_in_flight = std::max<std::size_t>(m_limits.max_batches_in_flight, 1);
	}

	glyph_atlas_feeder::~glyph_atlas_feeder()
	{
		*m_alive = false;
		for (batch& each : m_batches) {
			each.stop.request_stop();
			release(each.requests);
		}
		release(m_waiting);
	}

	void glyph_atlas_feeder::release(std::span<const glyph_request> requests)
	{
		for (const glyph_request& request : requests) {
			m_atlas.release(request);
		}
	}

	void glyph_atlas_feeder::tick()
	{
		m_atlas.take_requests(m_taken);
		m_waiting.insert(m_waiting.end(), m_taken.begin(), m_taken.end());
		// A request queued before a clear of the atlas is stale there: its raster would be dropped.
		const std::uint64_t generation = m_atlas.generation();
		std::erase_if(m_waiting, [this, generation](const glyph_request& request) {
			if (request.atlas_generation == generation) {
				return false;
			}
			m_atlas.release(request);
			return true;
		});
		if (!m_rasterizer || !m_lookup || !m_tasks) {
			return;
		}

		std::vector<glyph_request> deferred;
		while (!m_waiting.empty() && m_batches.size() < m_limits.max_batches_in_flight) {
			const std::uint64_t font = m_waiting.front().key.font;
			const std::uint64_t font_generation = m_waiting.front().font_generation;
			std::vector<glyph_request> requests;
			requests.reserve(std::min(m_limits.max_glyphs_per_batch, m_waiting.size()));
			std::size_t kept = 0;
			for (const glyph_request& request : m_waiting) {
				if (request.key.font == font && request.font_generation == font_generation
					&& requests.size() < m_limits.max_glyphs_per_batch) {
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
			// A newer load of the font: the atlas drops these on its note_font. An older one: the lookup has not caught up
			// with the request yet, so the requests wait for a later tick.
			if (source.font->generation() > font_generation) {
				release(requests);
				continue;
			}
			if (source.font->generation() < font_generation) {
				deferred.insert(deferred.end(), requests.begin(), requests.end());
				continue;
			}

			const std::uint64_t id = m_next_id++;
			m_batches.push_back(batch{ .id = id, .font = font, .font_generation = font_generation, .stop = {},
				.requests = requests });
			batch_work work = [rasterizer = m_rasterizer, source = std::move(source), requests = std::move(requests),
								  own = m_batches.back().stop.get_token()](std::stop_token stop) {
				if (own.stop_requested()) {
					return batch_result{ .rasters = {}, .failures = {}, .cancelled = requests };
				}
				std::stop_source either;
				const auto on_own = [&either] { either.request_stop(); };
				const std::stop_callback by_feeder(own, on_own);
				const std::stop_callback by_port(stop, on_own);
				// A throw would reach the port as a batch that did not finish: released, its glyphs submitted again each frame.
				try {
					const std::vector<std::byte>& bytes = source.font->bytes();
					return rasterizer->rasterize(std::span<const std::byte>{ bytes }, source.face_index, requests,
						either.get_token());
				} catch (const std::exception& error) {
					return all_failed(requests, error.what());
				} catch (...) {
					return all_failed(requests, "unknown error");
				}
			};
			batch_done done = [alive = m_alive, this, id](batch_result result) {
				if (*alive) {
					finish(id, std::move(result));
				}
			};
			m_tasks(std::move(work), std::move(done));
		}
		m_waiting.insert(m_waiting.end(), deferred.begin(), deferred.end());
	}

	void glyph_atlas_feeder::cancel_font(std::uint64_t font, std::uint64_t generation)
	{
		for (batch& each : m_batches) {
			if (each.font == font && each.font_generation < generation) {
				each.stop.request_stop();
			}
		}
		std::erase_if(m_waiting, [this, font, generation](const glyph_request& request) {
			if (request.key.font != font || request.font_generation >= generation) {
				return false;
			}
			m_atlas.release(request);
			return true;
		});
	}

	void glyph_atlas_feeder::finish(std::uint64_t id, batch_result result)
	{
		const auto it = std::ranges::find(m_batches, id, &batch::id);
		ASSERT_MSG(it != m_batches.end(), "glyph batch {} finished twice or was never submitted", id);
		if (it == m_batches.end()) {
			return;
		}
		const bool cancelled = it->stop.stop_requested();
		const std::vector<glyph_request> requests = std::move(it->requests);
		m_batches.erase(it);
		// cancel_font: the font is forgotten or reloaded, so nothing of the batch is current. A fail() here would mark
		// glyphs of a live font as failed until the next clear.
		if (!cancelled) {
			for (glyph_raster& raster : result.rasters) {
				m_atlas.insert(std::move(raster));
			}
			for (const auto& [request, reason] : result.failures) {
				m_atlas.fail(request, reason);
			}
		}
		// What the result left out (result.cancelled by the port's own stop, an empty result of a task that never ran)
		// would stay in flight until the next clear; it is not submitted again here, only requested again.
		release(requests);
	}
}
