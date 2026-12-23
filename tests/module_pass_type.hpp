#pragma once
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <boost/json.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace test_util {

// "game.fill", a code pass as a game module would register it: it applies the load ops of its targets.
struct fill_pass_type final : rnd::pipeline_pass_type
{
	struct pass final : rnd::pass_instance
	{
		void execute(rnd::view_context& view, rnd::driver::driver_interface& driver) override
		{
			rnd::driver::render_pass_desc desc;
			if (!view.attachments(desc)) return;
			driver.begin_render_pass(desc);
			driver.end_render_pass();
		}
	};

	std::string_view name() const override { return "game.fill"; }
	std::string_view params_schema() const override { return {}; }
	void validate(const boost::json::object&, std::vector<std::string>&) const override {}
	std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return std::make_unique<pass>(); }
};

}
