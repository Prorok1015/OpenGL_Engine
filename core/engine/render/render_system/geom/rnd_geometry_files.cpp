#include <snk/render/geom/rnd_geometry_files.h>
#include "rnd_geometry_binary.h"
#include <snk/common/eng_profiler.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <boost/json/array.hpp>
#include <boost/json/serialize.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

std::string rnd::geometry_write_problem(const res::tag& file, const geometry_desc& geometry, const geometry_file_options& options)
{
	return geometry_write_problem(file, geometry_view_of(geometry), options);
}

rnd::geometry_files rnd::encode_geometry_files(const res::tag& file, const geometry_desc& geometry,
	const geometry_file_options& options)
{
	return encode_geometry_files(file, geometry_view_of(geometry), options);
}

namespace
{
	// The check both writers make before anything is written, and the chunks they stage.
	std::string stage_chunks(const res::tag& file, const rnd::geometry_view& view,
		const rnd::geometry_file_options& options, rnd::detail::geometry_chunks& chunks)
	{
		if (std::string problem = rnd::geometry_write_problem(file, view, options); !problem.empty()) {
			return problem;
		}
		rnd::detail::fill_geometry_chunks(view, chunks);
		return {};
	}

	// The desc is written and its binary file was not committed (`error`): the desc goes back under the save's `lock`.
	std::string take_back_pair(res::resource_system& system, const res::desc_binary::save_lock& lock,
		const res::tag& file, const res::desc_binary_written& written, const std::vector<std::byte>& written_desc,
		const res::desc_binary::previous_desc& previous, const std::string& error, std::vector<res::tag>* left)
	{
		const res::file_operation back =
			res::desc_binary::take_back(system, lock, file, written, written_desc, previous);
		// The new desc may be on disk either way: what was loaded of the old one must not stay.
		system.signal_changed(file);
		if (!back) {
			// The desc stays and needs the staged file: both go back together or not at all. A desc that no longer
			// holds what this save wrote is not ours to name: whoever takes `left` away would remove it.
			if (left) {
				left->push_back(*res::desc_binary::staged_tag(file));
				const res::desc_binary::previous_desc now = res::desc_binary::read_previous_desc(system, lock, file);
				if (now.from == res::desc_binary::previous_desc::origin::top_layer && now.bytes == written_desc) {
					left->push_back(file);
				}
			}
			return std::format("{}; taking it back failed too, the desc and its staged file stay: {}", error,
				back.error);
		}
		using origin = res::desc_binary::previous_desc::origin;
		const std::string_view done = previous.from == origin::top_layer ? "the previous desc was put back"
			: previous.from == origin::lower_layer ? "the new desc was removed, the one of a lower layer shows again"
			: "the desc was removed";
		return std::format("{}; {}", error, done);
	}
}

std::string rnd::write_geometry_files(res::resource_system& system, const res::tag& file, const geometry_desc& geometry,
	const geometry_file_options& options, std::vector<res::tag>* left)
{
	PROFILE_SCOPE("geometry files write");
	const geometry_view view = geometry_view_of(geometry);
	detail::geometry_chunks chunks;
	if (std::string problem = stage_chunks(file, view, options, chunks); !problem.empty()) {
		return problem;
	}
	std::string desc_error;
	res::desc_binary::previous_desc previous;
	std::vector<std::byte> written_desc;
	try {
		// Held across save() (it nests) and the take-back of a failed commit: no other save of the pair comes between.
		const res::desc_binary::save_lock lock(file);
		const res::desc_binary_written written = res::desc_binary::save(system, file, chunks.chunks,
			[&](std::span<const res::binary_range> ranges) {
				previous = res::desc_binary::read_previous_desc(system, lock, file);
				written_desc = detail::geometry_desc_bytes(view, options, ranges);
				if (!system.store_sync(file, written_desc)) {
					desc_error = std::format("'{}' could not be written (see the log); its old pair stays readable", file.view());
					return false;
				}
				return true;
			});
		switch (written.failed_step) {
		case res::desc_binary_save_step::none:
			break;
		case res::desc_binary_save_step::staging:
			return written.error;
		case res::desc_binary_save_step::desc:
			// No desc names the staged file: it is stale, the caller may take it away.
			if (left) left->push_back(*res::desc_binary::staged_tag(file));
			return desc_error.empty() ? written.error : desc_error;
		case res::desc_binary_save_step::commit:
			return take_back_pair(system, lock, file, written, written_desc, previous, written.error, left);
		}
	} catch (const std::logic_error& e) {
		// A tag outside the writes the resource system allows.
		return std::format("'{}' may not be written: {}", file.view(), e.what());
	}
	// A store does not evict the cache (the resolver reports its own writes to subscribers only). The desc depends on its
	// binary file, so one signal reaches what was built from either.
	system.signal_changed(file);
	return {};
}

std::string rnd::write_new_geometry_files(res::resource_system& system, const res::tag& file,
	const geometry_desc& geometry, const geometry_file_options& options, std::vector<res::tag>* left)
{
	PROFILE_SCOPE("geometry files write new");
	const geometry_view view = geometry_view_of(geometry);
	detail::geometry_chunks chunks;
	if (std::string problem = stage_chunks(file, view, options, chunks); !problem.empty()) {
		return problem;
	}
	try {
		const res::desc_binary::save_lock lock(file);
		const std::optional<res::tag> binary = res::desc_binary::binary_tag(file);
		const std::optional<res::tag> staged = res::desc_binary::staged_tag(file);
		if (!binary || !staged) {
			return std::format("'{}' is not named <name>.<ext>.desc: it has no binary file", file.view());
		}
		// Only the top layer counts: a lower layer's pair gets a pair of its own above it. Every write below is a
		// create as well, so a file that appears after this look refuses it too.
		for (const res::tag& taken : { file, *binary }) {
			if (system.exists_in_top(taken)) return std::format("'{}' exists: nothing was written", taken.view());
		}
		const res::desc_binary_written written = res::desc_binary::write_pending_new(system, lock, file, chunks.chunks);
		if (!written) return written.error;
		const std::vector<std::byte> written_desc = detail::geometry_desc_bytes(view, options, written.ranges);
		if (const res::file_operation created = system.create_in_top_sync(file, written_desc); !created) {
			// No desc names the staged file: it goes, while it still holds what this save staged.
			if (const res::file_operation dropped = res::desc_binary::drop_pending(system, lock, file, written);
				!dropped && left) {
				left->push_back(*staged);
			}
			return std::format("'{}' was not written: {}", file.view(), created.error);
		}
		// Not tried twice: a binary file that appeared refuses again.
		if (const res::file_operation committed = res::desc_binary::commit_pending_new(system, lock, file, written);
			!committed) {
			const std::string error = std::format("'{}' was written, its binary file was not committed: {}", file.view(),
				committed.error);
			return take_back_pair(system, lock, file, written, written_desc, {}, error, left);
		}
	} catch (const std::logic_error& e) {
		return std::format("'{}' may not be written: {}", file.view(), e.what());
	}
	system.signal_changed(file);
	return {};
}

std::string rnd::read_geometry_file(res::resource_system& system, const res::tag& file, const boost::json::object& desc,
	geometry_desc& out)
{
	PROFILE_SCOPE("geometry file read");
	try {
		detail::read_geometry_json(out, desc);
		if (detail::binary_state_of(out) == detail::geometry_binary_state::not_loaded) {
			detail::load_geometry_binary(system, file, out, true);
		}
	} catch (const res::load_error& e) {
		return e.what();
	} catch (const std::exception& e) {
		return std::format("geometry '{}': {}", file.view(), e.what());
	}
	return {};
}

std::string rnd::decode_geometry_files(const res::tag& file, const boost::json::object& desc, std::span<const std::byte> binary,
	geometry_desc& out)
{
	PROFILE_SCOPE("geometry file decode");
	try {
		detail::read_geometry_json(out, desc);
		if (detail::binary_state_of(out) == detail::geometry_binary_state::not_loaded) {
			detail::decode_geometry_binary(file, binary, out);
		} else if (!binary.empty()) {
			return std::format("geometry '{}' holds its data as arrays, but a binary file came with it", file.view());
		} else {
			detail::check_geometry_arrays(file, out);
		}
	} catch (const res::load_error& e) {
		return e.what();
	} catch (const std::exception& e) {
		return std::format("geometry '{}': {}", file.view(), e.what());
	}
	return {};
}

bool rnd::holds_geometry_arrays(const boost::json::object& desc)
{
	const boost::json::value* vertices = desc.if_contains("vertices");
	return vertices != nullptr && vertices->is_array();
}
