#pragma once
#include "rnd_pipeline_runtime.h"
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/common/snk_api.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace rnd
{
	// The runtimes of the pipelines cameras name (EPIC-85 section 5, #1622): each follows its file and its passes, and keeps
	// the last one that built when a change does not. Main thread; update() between frames.
	class SNK_API pipeline_library
	{
	public:
		// `prepare` is told a compiled pipeline before its passes are made (the materials' pass modes).
		pipeline_library(res::resource_system& resources, desc::desc_system& descs, const pipeline_pass_registry& registry,
			const frame_stream_buffer& stream, std::function<void(const compiled_pipeline&)> prepare = {});
		~pipeline_library();
		pipeline_library(const pipeline_library&) = delete;
		pipeline_library& operator=(const pipeline_library&) = delete;

		// The runtime that draws `tag`, or null while it has none (still loading, or never built): the caller draws with its
		// fallback. The first call for a tag asks for it and builds it at once when it is loaded; later calls allocate nothing.
		pipeline_runtime* find(const res::tag& tag);
		// Builds what has loaded since a change or the first ask.
		void update();
		// The next update() builds `tag` again from what is loaded; an unknown tag is ignored.
		void rebuild(const res::tag& tag);
		// Every runtime held, a last good one included (a pass type that goes away must leave all of them, #1627).
		void for_each_runtime(const std::function<void(const res::tag&, pipeline_runtime&)>& visit);

		// The problems of the last build of `tag`; empty for one that built or is not known.
		const std::vector<pipeline_problem>& problems(const res::tag& tag) const;
		bool holds(const res::tag& tag) const { return m_entries.contains(tag); }
		// Every tag asked for, with the problems of its last build and the runtime it has (null: none).
		void for_each(const std::function<void(const res::tag&, const std::vector<pipeline_problem>&, const pipeline_runtime*)>& visit) const;
		// Moves with every finished build.
		std::uint64_t generation() const noexcept { return m_generation; }

	private:
		struct entry
		{
			::core::res::res_handle<pipeline_desc> handle;
			std::unique_ptr<pipeline_runtime> runtime;
			std::vector<pipeline_problem> problems;
			bool pending = true;
		};

		void build(entry& pipeline);
		void on_changed(const res::tag& tag);

		res::resource_system& m_resources;
		desc::desc_system& m_descs;
		const pipeline_pass_registry& m_registry;
		const frame_stream_buffer& m_stream;
		std::function<void(const compiled_pipeline&)> m_prepare;
		std::unordered_map<res::tag, entry> m_entries;
		std::uint64_t m_generation = 0;
	};
}
