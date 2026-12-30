#include "rnd_gpu_profiler.h"
#include <snk/driver/rnd_driver_interface.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/eng_profiler.h>
#include <cstring>
#include <format>
#include <unordered_map>
#include <memory>
#include <string>

static rnd::gpu_profiler g_gpu_profiler;

rnd::gpu_profiler& rnd::get_gpu_profiler()
{
	return g_gpu_profiler;
}

void rnd::gpu_profiler::init(driver::driver_interface& drv)
{
	drv_ = &drv;
	available_ = drv.supports_timer_queries();

	if (!available_) {
		egLOG_WARN("profiler/gpu", "GPU timer queries not supported — GPU profiling disabled");
		return;
	}

	for (auto& f : frames_) {
		f.zones.reserve(MAX_ZONES_PER_FRAME);
		f.submitted = false;
	}
}

void rnd::gpu_profiler::shutdown()
{
	if (!drv_) return;

	for (auto& f : frames_) {
		for (const uint32_t id : f.queries) drv_->destroy_timer_query(id);
		f = {};
	}

	available_ = false;
	drv_ = nullptr;
}

void rnd::gpu_profiler::begin_frame(uint64_t frame_number)
{
	if (!available_) return;

	current_frame_number_ = frame_number;

	// Collect results from the oldest frame slot before reusing it
	collect_and_push_results();

	auto& frame = frames_[current_frame_slot_];
	frame.zones.clear();
	frame.submitted = false;
	frame.queries_used = 0;
	frame.rest_count = 0;
	frame.rest_end = 0;
	dropped_ = 0;
}

void rnd::gpu_profiler::end_frame()
{
	if (!available_) return;

	auto& frame = frames_[current_frame_slot_];
	frame.submitted = true;

	// If no zones were recorded this frame, clear cache immediately —
	// the passes stopped running, no point showing stale data.
	if (frame.zones.empty()) {
		cached_results_.clear();
	}

	current_frame_slot_ = (current_frame_slot_ + 1) % FRAME_LATENCY;
}

void rnd::gpu_profiler::begin_zone(const char* name)
{
	if (!available_) return;

	auto& frame = frames_[current_frame_slot_];
	if (frame.zones.size() >= MAX_ZONES_PER_FRAME) {
		++dropped_;
		if (frame.rest_count++ == 0) {
			frame.rest_begin = acquire_query();
			take_timestamp(frame.rest_begin);
		}
		if (!told_full_) {
			told_full_ = true;
			egLOG_DEBUG("profiler/gpu", "a frame has more than {} GPU zones: the rest is measured together (the first is '{}')", MAX_ZONES_PER_FRAME, name);
		}
		return;
	}

	uint32_t begin_q = acquire_query();
	take_timestamp(begin_q);

	pending_zone zone;
	zone.name = name;
	zone.begin_query = begin_q;
	zone.end_query = 0;
	zone.frame_number = current_frame_number_;
	frame.zones.push_back(zone);
}

void rnd::gpu_profiler::end_zone()
{
	if (!available_) return;

	auto& frame = frames_[current_frame_slot_];
	if (dropped_ > 0) {
		if (--dropped_ == 0) {
			// Taken again by every one of them: the last stays.
			if (frame.rest_end == 0) frame.rest_end = acquire_query();
			take_timestamp(frame.rest_end);
		}
		return;
	}
	if (frame.zones.empty()) return;

	// Find the last zone without an end query
	for (auto it = frame.zones.rbegin(); it != frame.zones.rend(); ++it) {
		if (it->end_query == 0) {
			it->end_query = acquire_query();
			take_timestamp(it->end_query);
			return;
		}
	}
}

void rnd::gpu_profiler::collect_and_push_results()
{
	if (!available_) return;

	// Persistent cache: original zone name → stable "[GPU] name" string.
	// The overlay uses const char* pointer identity as map key,
	// so we must return the SAME pointer for the same zone name every time.
	static std::unordered_map<const char*, std::unique_ptr<char[]>> name_cache;

	auto get_stable_name = [&](const char* raw_name) -> const char* {
		auto it = name_cache.find(raw_name);
		if (it == name_cache.end()) {
			char name_buf[256];
			auto formatted = std::format_to_n(name_buf, sizeof(name_buf) - 1, "[GPU] {}", raw_name);
			*formatted.out = '\0';
			auto buf = std::make_unique<char[]>(formatted.size + 1);
			std::memcpy(buf.get(), name_buf, formatted.size + 1);
			it = name_cache.emplace(raw_name, std::move(buf)).first;
		}
		return it->second.get();
	};

	// Try to collect new results from the oldest submitted frame
	uint32_t collect_slot = current_frame_slot_;
	auto& frame = frames_[collect_slot];

	if (frame.submitted && !frame.zones.empty()) {
		if (drv_->is_query_ready(frame.last_query)) {
			// New results available — update cache
			cached_results_.clear();
			const auto between = [this](uint32_t begin_query, uint32_t end_query) {
				const uint64_t begin_ns = drv_->get_query_result_ns(begin_query);
				const uint64_t end_ns = drv_->get_query_result_ns(end_query);
				return end_ns > begin_ns ? static_cast<float>(end_ns - begin_ns) / 1000.0f : 0.0f;
			};

			for (auto& zone : frame.zones) {
				if (zone.end_query == 0) continue;
				cached_results_.push_back({ get_stable_name(zone.name), between(zone.begin_query, zone.end_query) });
			}
			if (frame.rest_end != 0) {
				cached_results_.push_back({ ds::profiler_name(std::format("[GPU] {} more", frame.rest_count)), between(frame.rest_begin, frame.rest_end) });
			}

			frame.zones.clear();
			frame.submitted = false;
		}
	}

	// Always push cached results — GPU data present every frame
	push_to_ring_buffer(cached_results_);
}

void rnd::gpu_profiler::push_to_ring_buffer(const std::vector<cached_zone>& zones)
{
	if (zones.empty()) return;

	auto& td = ds::profiler_get_thread_data();
	for (auto& z : zones) {
		td.push_entry(z.stable_name, z.duration_us, ds::profiler_timeline::gpu);
	}
}

uint32_t rnd::gpu_profiler::acquire_query()
{
	auto& frame = frames_[current_frame_slot_];
	if (frame.queries_used == frame.queries.size()) frame.queries.push_back(drv_->create_timer_query());
	return frame.queries[frame.queries_used++];
}

void rnd::gpu_profiler::take_timestamp(uint32_t query)
{
	drv_->timestamp_query(query);
	frames_[current_frame_slot_].last_query = query;
}
