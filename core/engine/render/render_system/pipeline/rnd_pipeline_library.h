#pragma once
#include "rnd_pipeline_runtime.h"
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/common/snk_api.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace rnd
{
	// The project's default pipeline: `configured` ("render/default_pipeline") over the manifest's; empty, the engine's,
	// when neither names a res:// or engine:// tag.
	SNK_API res::tag default_pipeline_of(const std::string& configured, const std::string& manifest);

	// The runtimes of the pipelines cameras name (EPIC-85 section 5, #1622): each follows its file and its passes, and keeps
	// the last one that built when a change does not. A pipeline not asked for in k_unused_frames updates is dropped, the kept
	// one excepted. A pass of a module's type is left out while there is no such type, and is back when it is registered. Main
	// thread; update() between frames.
	class SNK_API pipeline_library
	{
	public:
		static constexpr std::uint64_t k_unused_frames = 120;

		// `prepare` is told a compiled pipeline before its passes are made (the materials' pass modes).
		pipeline_library(res::resource_system& resources, desc::desc_system& descs, const pipeline_pass_registry& registry,
			const frame_stream_buffer& stream, std::function<void(const compiled_pipeline&)> prepare = {});
		~pipeline_library();
		pipeline_library(const pipeline_library&) = delete;
		pipeline_library& operator=(const pipeline_library&) = delete;

		// The runtime that draws `tag`, or null while it has none (still loading, or never built): the caller draws with its
		// fallback. The first call for a tag asks for it and builds it at once when it is loaded; later calls allocate nothing.
		pipeline_runtime* find(const res::tag& tag);
		// The runtime `tag` has now, or null; unlike find() it asks for nothing.
		const pipeline_runtime* built(const res::tag& tag) const;
		// Once a frame: drops what nothing asks for any more, builds what has loaded since a change or the first ask.
		void update();
		// `tag` is never dropped; one tag at a time, an empty one keeps none.
		void keep(const res::tag& tag) { m_kept = tag; }
		bool holds(const res::tag& tag) const { return m_entries.contains(tag); }
		// Forgets `tag` and its runtime, the kept one too; the next find() starts afresh.
		void drop(const res::tag& tag);
		// Whether `tag` is held and a change of it is not built yet.
		bool pending(const res::tag& tag) const;
		// The next update() builds `tag` again from what is loaded; an unknown tag is ignored.
		void rebuild(const res::tag& tag);
		// Before a pass type goes (a module unloads): its passes leave every runtime, a last good one included, and the pipelines
		// that had them are built again at the next update(). Nothing is built here.
		void drop_type(std::string_view type);
		// Every runtime held, a last good one included.
		void for_each_runtime(const std::function<void(const res::tag&, pipeline_runtime&)>& visit);

		// The problems of the last build of `tag`: why it did not build, or the module passes left out of one that did
		// (pipeline_runtime::left_out). Empty for one that built whole or is not known.
		const std::vector<pipeline_problem>& problems(const res::tag& tag) const;
		// Every tag held, with the problems of its last build and the runtime it has (null: none).
		void for_each(const std::function<void(const res::tag&, const std::vector<pipeline_problem>&, const pipeline_runtime*)>& visit) const;
		// Moves with every finished build.
		std::uint64_t generation() const noexcept { return m_generation; }

	private:
		struct entry
		{
			::core::res::res_handle<pipeline_desc> handle;
			std::unique_ptr<pipeline_runtime> runtime;
			std::vector<pipeline_problem> problems;
			// What the last build read of the configuration.
			std::vector<setting_condition> settings;
			std::vector<number_condition> numbers;
			// The .shader.desc files of the last build's `shader_override`, watched with this entry as the owner.
			std::vector<res::tag> overrides;
			bool pending = true;
			std::uint64_t asked_at = 0;
		};

		void build(entry& pipeline);
		// Whether a module type the runtime lacks is registered now.
		bool can_be_completed(const entry& pipeline) const;
		void watch_overrides(entry& pipeline, const compiled_pipeline& compiled);
		void unwatch(const res::tag& tag, entry& pipeline);
		void on_changed(const res::tag& tag);

		res::resource_system& m_resources;
		desc::desc_system& m_descs;
		const pipeline_pass_registry& m_registry;
		const frame_stream_buffer& m_stream;
		std::function<void(const compiled_pipeline&)> m_prepare;
		std::unordered_map<res::tag, entry> m_entries;
		std::uint64_t m_generation = 0;
		std::uint64_t m_types_seen = 0;
		std::uint64_t m_frame = 0;
		res::tag m_kept;
	};
}
