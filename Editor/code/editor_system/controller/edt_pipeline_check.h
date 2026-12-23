#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <boost/json/object.hpp>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace edt
{
	// What the pipeline window says about the value of its document (EPIC-85 section 5, #1628): the problems of the value as it is now, unsaved
	// edits included, and one line per pass link on what the link comes to once merged over its `__parent` (rnd::compile_pipeline's result;
	// the editor does not merge anything itself).
	struct pipeline_check
	{
		// With the pointer `/passes/N/...` and the scope the check was asked with.
		std::vector<rnd::pipeline_problem> problems;
		// A pass the links name is still loading: the problems say only what the file shows by itself.
		bool pending = false;
		// By link, in file order; empty for a link that did not resolve.
		std::vector<std::string> merged;
	};

	// "draw opaque, sort state -> view.color, depth" of a merged pass.
	std::string merged_pass_text(const rnd::pass_desc& pass);

	// The check over a value with the passes given by `pass_of` (null with a reason: it did not load). `types`: what the renderer can
	// draw with, for the passes of a game module; without it they are not checked. Main thread.
	pipeline_check check_pipeline_value(desc::desc_system& descs, const res::tag& scope, const boost::json::object& value,
		const rnd::pass_lookup_fn& pass_of, const rnd::pipeline_pass_registry* types = nullptr);

	// The check of a document's value with the `*.pass.desc` files it names asked for through the resource system (not blocking, held
	// while a link names them; asked again at every check, so a pass file that was fixed or edited is read as it is now). Main thread.
	// The checker must go before the resource system does.
	class pipeline_checker
	{
	public:
		pipeline_check check(res::resource_system& resources, desc::desc_system& descs, const res::tag& scope, const boost::json::object& value,
			const rnd::pipeline_pass_registry* types = nullptr);

		// The passes held now (one per file a link names).
		std::size_t held() const { return m_passes.size(); }

	private:
		using pass_handle = ::core::res::res_handle<rnd::pass_desc>;

		std::map<std::string, pass_handle> m_passes;
	};
}
