#include "rnd_geom_manager.h"
#include <snk/common/eng_memory_report.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

rnd::geom_manager::geom_manager(rnd::driver::driver_interface* _driver, res::resource_system& res_sys)
	: m_res_sys(res_sys)
	, drv(_driver)
{
}

rnd::geom_manager::~geom_manager()
{
	ASSERT_MSG(on_owner_thread(), "geom_manager destruction: main thread only");
	for (const res::tag& tag : watched) {
		m_res_sys.unwatch(tag, this);
	}
}

void rnd::geom_manager::watch(const res::tag& geom_tag)
{
	if (watched.insert(geom_tag).second) {
		// keep_dependencies: the CPU desc is dropped after the upload, and a change of its .bin (EPIC-79) must still reach it.
		m_res_sys.watch(geom_tag, this, [this](const res::tag& changed) { on_changed(changed); }, true);
	}
}

void rnd::geom_manager::unwatch(const res::tag& geom_tag)
{
	if (watched.erase(geom_tag) != 0) {
		m_res_sys.unwatch(geom_tag, this);
	}
}

rnd::driver::vertex_array_interface* rnd::geom_manager::require_geometry(const res::tag& geom_tag)
{
	ASSERT_MSG(geom_tag.is_valid(), "geom tag is invalid!");
	ASSERT_MSG(on_owner_thread(), "geom_manager::require_geometry: main thread only");

	const auto pending = loading.find(geom_tag);
	if (const auto cached = cache.find(geom_tag); cached != cache.end()) {
		cached->second.last_used = m_frame;
		if (pending == loading.end()) {
			return cached->second.vertex_array.get();
		}
		// Its desc changed: the previous vertex array is drawn until the new one is built.
		if (pending->second.is_ready()) {
			res::res_handle<rnd::geometry_desc> changed = pending->second;
			loading.erase(pending);
			if (auto rebuilt = build(*changed)) {
				rebuilt->last_used = m_frame;
				cached->second = std::move(*rebuilt);
			} else {
				egLOG_WARN("render/geometry", "'{}' changed but gives no vertex array: the previous geometry stays",
					geom_tag.view());
			}
		} else if (pending->second.has_error()) {
			const std::string why = pending->second.error_text();
			loading.erase(pending);
			egLOG_WARN("render/geometry", "'{}' changed but failed to load ({}): the previous geometry stays until it "
				"changes again", geom_tag.view(), why);
		}
		return cached->second.vertex_array.get();
	}

	if (const auto failure = failed.find(geom_tag); failure != failed.end()) {
		failure->second.last_used = m_frame;
		if (!may_load_now(geom_tag, failure->second)) {
			return nullptr;
		}
		failed.erase(failure);
	}

	res::res_handle<rnd::geometry_desc> handle;
	if (pending == loading.end()) {
		// The tag comes from a component, which anything may have written (#697): the rule of what data may load holds here
		// too. Asked before the first load only: what is loaded or loading has passed it, and every draw comes through here.
		if (const std::string why = res::reference_problem(geom_tag); !why.empty()) {
			if (refused.insert(geom_tag).second) {
				egLOG_WARN("render/geometry", "{}", why);
			}
			return nullptr;
		}
		handle = m_res_sys.require<rnd::geometry_desc>(geom_tag);
		loading[geom_tag] = handle;
		watch(geom_tag);
	} else {
		handle = pending->second;
	}

	if (handle.is_ready()) {
		loading.erase(geom_tag);
		auto geometry = build(*handle);
		if (!geometry) {
			remember_failure(geom_tag, "it gives no vertex array");
			return nullptr;
		}
		geometry->last_used = m_frame;
		rnd::driver::vertex_array_interface* const built = geometry->vertex_array.get();
		cache.insert_or_assign(geom_tag, std::move(*geometry));
		return built;
	}

	if (handle.has_error()) {
		loading.erase(geom_tag);
		remember_failure(geom_tag, handle.error_text());
	}

	return nullptr;
}

bool rnd::geom_manager::may_load_now(const res::tag& geom_tag, failed_geometry& failure) const
{
	if (failure.changed) {
		return true;
	}
	if (!failure.missing || failure.looked_at + k_missing_geometry_look_frames > m_frame) {
		return false;
	}
	failure.looked_at = m_frame;
	if (!m_res_sys.exists(geom_tag)) {
		return false;
	}
	// An entity may still hold the block that failed, and a request would get it again.
	m_res_sys.evict_cached(geom_tag);
	return true;
}

void rnd::geom_manager::remember_failure(const res::tag& geom_tag, std::string_view why)
{
	failed.insert_or_assign(geom_tag, failed_geometry{ .last_used = m_frame, .looked_at = m_frame, .missing = !m_res_sys.exists(geom_tag) });
	egLOG_WARN("render/geometry", "'{}' is not drawn: {}. It is read again when its file changes", geom_tag.view(), why);
}

std::uint64_t rnd::geom_manager::version_of(const res::tag& geom_tag)
{
	return require_geometry(geom_tag) ? cache.at(geom_tag).version : 0;
}

std::optional<rnd::geom_manager::built_geometry> rnd::geom_manager::build(rnd::geometry_desc& desc)
{
	// Built aside and moved in last: a failure or an exception leaves no half-made record in the cache.
	built_geometry geometry;
	geometry.vertex_array = create_geometry(desc);
	if (!geometry.vertex_array) {
		return std::nullopt;
	}
	geometry.indices.assign(desc.indices.begin(), desc.indices.end());
	const std::uint32_t stride = desc.layout.get_stride();
	geometry.version = ++m_built;
	geometry.vertex_bytes = desc.vertices.size();
	geometry.vertex_count = stride == 0 ? std::uint64_t{ 0 } : std::uint64_t{ desc.vertices.size() / stride };
	return geometry;
}

void rnd::geom_manager::report_memory(ds::memory_rows& rows) const
{
	std::uint64_t video = 0;
	std::uint64_t kept = 0;
	for (const auto& [tag, geometry] : cache) {
		const std::uint64_t index_bytes = geometry.indices.size() * sizeof(std::uint32_t);
		video += geometry.vertex_bytes + index_bytes;
		kept += index_bytes + geometry.checked.size() * sizeof(std::pair<const checked_range, bool>);
	}
	rows.video("geometry", video, cache.size());
	rows.cpu("indices kept to check draws", kept, cache.size());
}

void rnd::geom_manager::on_changed(const res::tag& geom_tag)
{
	ASSERT_MSG(on_owner_thread(), "geom_manager::on_changed: main thread only");
	if (const auto failure = failed.find(geom_tag); failure != failed.end()) {
		// Read at its next draw: it may not be drawn any more.
		failure->second.changed = true;
		return;
	}
	if (!cache.contains(geom_tag) && !loading.contains(geom_tag)) {
		return;
	}
	// The change evicted the block from the resource cache: this reads the new data, once.
	loading.insert_or_assign(geom_tag, m_res_sys.require<rnd::geometry_desc>(geom_tag));
}

void rnd::geom_manager::begin_frame()
{
	ASSERT_MSG(on_owner_thread(), "geom_manager::begin_frame: main thread only");
	++m_frame;
	for (auto it = cache.begin(); it != cache.end();) {
		// Also one whose reload is in flight: a geometry nobody draws is not built again.
		if (it->second.last_used + k_unused_frames_kept < m_frame) {
			loading.erase(it->first);
			unwatch(it->first);
			it = cache.erase(it);
		} else {
			++it;
		}
	}
	for (auto it = failed.begin(); it != failed.end();) {
		if (it->second.last_used + k_unused_frames_kept < m_frame) {
			unwatch(it->first);
			it = failed.erase(it);
		} else {
			++it;
		}
	}
}

bool rnd::geom_manager::draw_fits(const res::tag& geom_tag, std::uint32_t count, std::uint32_t base_vertex, std::uint32_t base_index)
{
	if (count == 0) return true;
	const auto found = cache.find(geom_tag);
	if (found == cache.end()) return true;
	built_geometry& geometry = found->second;
	geometry.last_used = m_frame;

	const checked_range range{ base_index, count, base_vertex };
	if (const auto known = geometry.checked.find(range); known != geometry.checked.end()) return known->second;

	const std::uint64_t end = static_cast<std::uint64_t>(base_index) + count;
	bool fits = end <= geometry.indices.size();
	if (fits) {
		const auto first = geometry.indices.begin() + static_cast<std::ptrdiff_t>(base_index);
		const std::uint32_t highest = *std::max_element(first, first + static_cast<std::ptrdiff_t>(count));
		fits = static_cast<std::uint64_t>(base_vertex) + highest < geometry.vertex_count;
	}
	if (!fits && !geometry.warned) {
		geometry.warned = true;
		egLOG_WARN("render/geometry", "'{}': draws outside its {} indices and {} vertices are left out; the first is indices {}..{} from vertex {}",
			geom_tag.view(), geometry.indices.size(), geometry.vertex_count, base_index, end, base_vertex);
	}
	// Past the cap a range is checked at every draw rather than answered wrongly.
	if (geometry.checked.size() < k_checked_ranges_cap) {
		geometry.checked.emplace(range, fits);
	}
	return fits;
}

rnd::driver::vertex_array_interface* rnd::geom_manager::find_geometry(res::tag geom_tag)
{
	auto it = cache.find(geom_tag);
	if (it != cache.end()) {
		return it->second.vertex_array.get();
	}

	return nullptr;
}

std::unique_ptr<rnd::driver::vertex_array_interface> rnd::geom_manager::create_geometry(rnd::geometry_desc& geom_desc)
{
	auto vertex_array = drv->create_vertex_array();
	std::shared_ptr<rnd::driver::buffer_interface> vertex_buffer = drv->create_buffer();
	vertex_buffer->set_layout(geom_desc.layout);
	vertex_buffer->set_data(geom_desc.vertices);
	vertex_array->add_vertex_buffer(vertex_buffer);
	std::shared_ptr<rnd::driver::buffer_interface> index_buffer = drv->create_buffer();
	index_buffer->set_data(geom_desc.indices);
	vertex_array->set_index_buffer(index_buffer);
	return vertex_array;
}