#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

// A pipeline_desc built for the renderer (EPIC-85 section 3.2, #1620): every pass link merged over its `__parent`, then
// validated. Engine-only: a module never builds or holds one.
namespace rnd
{
	class pipeline_pass_registry;
	struct render_packet_t;

	struct compiled_pipeline_pass
	{
		// `<name>#<i>` for the i-th run of a pass of a repeat group.
		std::string name;
		// The name in the file, and the file's name of each target a repeat group exchanged, by the one it has here.
		std::string link_name;
		std::map<std::string, std::string, std::less<>> file_targets;
		// Where the link is in the file: "/passes/2", "/passes/2/passes/0".
		std::string pointer;
		bool enabled = true;
		// The link itself says `enabled: false`; without it a pass that is not enabled has a setting that does not match.
		bool off_in_file = false;
		std::optional<pass_when_desc> when;
		pass_desc pass;
		// Of a pipeline the renderer built: the views of views_of() it is left out of (leave_out_readers).
		std::uint32_t left_out = 0;
	};

	// The kinds of views the pass runs in by its `when.view`, a bit for each set of flags a view can have (k_view_conditions); none
	// when it is off.
	SNK_API std::uint32_t views_of(const compiled_pipeline_pass& pass);
	// The one bit of the kind of view a packet is.
	SNK_API std::uint32_t view_of(const render_packet_t& packet);

	// A `when.settings` condition and how it came out: nullopt while there is no variable `key`.
	struct setting_condition
	{
		std::string key;
		boost::json::value wanted;
		std::optional<bool> matched;
	};

	enum class setting_problem : std::uint8_t
	{
		none,
		no_variable,
		no_number,
		out_of_range,
	};

	struct setting_reading
	{
		// The default of the pipeline unless the configuration gives a number in the range.
		float value = 0.f;
		setting_problem problem = setting_problem::none;
	};

	// A number of the pipeline's settings and how it was read when the passes were built.
	struct number_condition
	{
		std::string name;
		pipeline_setting_desc declared;
		setting_reading read;
	};

	// The number now. Allocates nothing. Main thread.
	SNK_API setting_reading read_number_setting(const pipeline_setting_desc& declared);
	// Whether passes built with `condition` have to be built again: a number came to 0 or left it, or began or ceased to fit.
	// Any other change they see by themselves.
	SNK_API bool switches_passes(const number_condition& condition);

	struct compiled_pipeline
	{
		res::tag source;
		pipeline_color color = pipeline_color::display;
		// The pipeline's own targets, by name, as the passes refer to them.
		std::map<std::string, pipeline_target_desc, std::less<>> targets;
		// One per pass link, in file order (an unresolved link keeps an empty pass).
		std::vector<compiled_pipeline_pass> passes;
		std::vector<pipeline_problem> problems;
		// The conditions on settings the passes were built by, each once.
		std::vector<setting_condition> settings;
		// Every number the pipeline declares. Its value is read by the passes each frame, not kept here.
		std::vector<number_condition> numbers;

		bool ok() const noexcept { return problems.empty(); }

		const compiled_pipeline_pass* find_pass(std::string_view name) const
		{
			const auto it = std::ranges::find_if(passes, [&](const compiled_pipeline_pass& p) { return p.name == name; });
			return it == passes.end() ? nullptr : &*it;
		}

		bool sorts_by_hierarchy() const
		{
			return std::ranges::any_of(passes, [](const compiled_pipeline_pass& p) {
				return p.enabled && p.pass.filter && p.pass.filter->sort == pass_sort_mode::hierarchy;
			});
		}
	};

	// The loaded pass_desc a link's `__parent` names, or null with `failure` set to why.
	using pass_lookup_fn = std::function<const pass_desc*(const res::tag& parent, std::string& failure)>;

	// Whether the setting `key` equals `wanted`; nullopt when there is no such variable.
	using setting_lookup_fn = std::function<std::optional<bool>(const std::string& key, const boost::json::value& wanted)>;

	// The lookup over the configuration. Allocates nothing for a key, a boolean, a number or a string variable. Main thread.
	SNK_API std::optional<bool> setting_matches(const std::string& key, const boost::json::value& wanted);

	// Merges each link over its parent (a copy of the parent, the link's fields on top: objects per field, arrays whole,
	// null removes), then validates the result. Each problem is reported once, with a `/passes/N/...` pointer. A type of a module is
	// not asked for: it may be registered later (module_pass_problems).
	SNK_API compiled_pipeline compile_pipeline(desc::desc_system& desc_system, const pipeline_desc& pipeline,
		const pass_lookup_fn& find_pass, const setting_lookup_fn& setting = {});

	// Why a pass of a module's type (is_module_pass_type) is left out of the pipeline, which draws without it: there is no such type
	// now, its params do not fit the type's schema, or the type refuses the pass. Empty for a pass that is fine, that is off, or
	// that is of an engine type: what is wrong with that one stops the pipeline.
	SNK_API std::vector<pipeline_problem> module_pass_problems(const res::tag& pipeline, const compiled_pipeline_pass& pass,
		const pipeline_pass_registry& types);

	// What the passes left out (module_pass_problems) take with them: a pass that samples or loads a target nobody else wrote before
	// it is left out too, and so on along the pipeline; `view.color` and `view.depth` are always there. `views`, one per pass of a pipeline without problems: the views the pass is
	// drawn in, 0 for one left out; the views a reader loses are taken out of it. A problem for each such pass, at what it reads.
	SNK_API std::vector<pipeline_problem> leave_out_readers(const compiled_pipeline& pipeline, std::span<std::uint32_t> views);

	// compile_pipeline for a loaded pipeline: its parents come from the resource cache, where its load put them, and
	// its `when.settings` conditions are judged by the configuration. Main thread. A handle that is not loaded gives its pipeline_problems_of.
	SNK_API compiled_pipeline compile_pipeline(res::resource_system& resources, desc::desc_system& desc_system,
		const res::res_handle<pipeline_desc>& pipeline);

	// The `__parent` chain from `first` when it comes back to a tag already in it (`first` itself included):
	// `first`, ..., the repeated tag. Empty when the chain ends. `parent_of` gives a pass file's `__parent`, if any.
	SNK_API std::vector<res::tag> find_parent_cycle(const res::tag& first,
		const std::function<std::optional<res::tag>(const res::tag&)>& parent_of);

	// "a -> b -> a", for a problem's message.
	SNK_API std::string format_parent_chain(std::span<const res::tag> chain);
}
