#include "rnd_pipeline_primitives.h"
#include <snk/common/eng_profiler.h>
#include <snk/driver/rnd_render_pass.h>
#include "rnd_gpu_profiler.h"

#include <boost/json.hpp>

namespace
{
	// The load ops of its targets are the whole pass (EPIC-85 section 4).
	class clear_pass final : public rnd::pass_instance
	{
	public:
		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Clear");
			PROFILE_GPU_SCOPE("Pass.Clear");
			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			drv.begin_render_pass(pass);
			drv.end_render_pass();
		}
	};

	class clear_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		std::string_view name() const override { return "clear"; }
		std::string_view params_schema() const override { return {}; }
		void validate(const boost::json::object&, std::vector<std::string>&) const override {}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override
		{
			return std::make_unique<clear_pass>();
		}
	};
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_clear_pass_type()
{
	return std::make_shared<clear_pass_type>();
}
