#include <boost/test/unit_test.hpp>
#include "edt_task_list_model.h"
#include "edt_service_commands.h"
#include <snk/editor/edt_job_service.h>
#include <boost/json/object.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using state = edt::task_list_model::state;

	struct task_list_fixture
	{
		static ds::task_system_config manual()
		{
			ds::task_system_config config;
			config.mode = ds::policy::manual;
			return config;
		}

		ds::task_system tasks{ manual() };
		edt::job_service jobs{ tasks };
		cmd::command_registry commands;
		std::vector<edt::registration> registrations = edt::register_job_commands(commands, jobs);
		int asked = 0;
		ds::lifetime owner{ ds::lifetime_option::cancel_on_destroy };
		edt::task_list_model model{ { [this](std::string_view id, boost::json::value args) {
				++asked;
				return commands.invoke(id, args, cmd::origin::ui());
			},
			[this] { return tasks.snapshot(); } } };

		std::uint64_t job(const char* name)
		{
			return jobs.start(ds::lane::compute, { name, "test" }, owner, [](ds::task_context&) { return 1; }, {});
		}

		void finish_all()
		{
			while (tasks.run_one(ds::lane::compute)) {}
			while (tasks.drain_main() > 0) {}
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(TaskListModelTests, task_list_fixture)

BOOST_AUTO_TEST_CASE(AJobIsListedOnce_AndAnEngineTaskHasNoCancel)
{
	const std::uint64_t import = job("import");
	const auto decode = tasks.run(ds::lane::compute, { "decode", "engine" }, owner, [](ds::task_context&) {});
	model.refresh(1.0);
	BOOST_REQUIRE(model.rows().size() == 2u);
	BOOST_TEST(model.rows()[0].id == import);
	BOOST_TEST(model.rows()[0].editor_job);
	BOOST_TEST(model.rows()[0].cancellable);
	BOOST_TEST((model.rows()[0].status == state::waiting));
	BOOST_TEST(model.rows()[1].id == decode.id());
	BOOST_TEST(!model.rows()[1].editor_job);
	BOOST_TEST(!model.rows()[1].cancellable);
	finish_all();
	model.refresh(2.0);
	BOOST_TEST(model.rows().empty());
}

BOOST_AUTO_TEST_CASE(ACancelledJob_IsShownCancelledForAWhile_ADoneOneIsNot)
{
	const std::uint64_t cancelled = job("cancel me");
	job("let me finish");
	model.refresh(1.0);
	model.cancel(cancelled);
	BOOST_TEST(model.refusal().empty());
	model.refresh(1.01);
	BOOST_REQUIRE(model.rows().size() == 2u);
	BOOST_TEST((model.rows()[0].status == state::cancelling));
	BOOST_TEST(!model.rows()[0].cancellable);

	finish_all();
	model.refresh(2.0);
	BOOST_REQUIRE(model.rows().size() == 1u);
	BOOST_TEST(model.rows()[0].id == cancelled);
	BOOST_TEST((model.rows()[0].status == state::cancelled));

	for (double now = 3.0; now < 2.0 + edt::task_list_model::k_cancelled_shown_seconds; now += 1.0) model.refresh(now);
	BOOST_TEST(model.rows().size() == 1u);
	model.refresh(2.0 + edt::task_list_model::k_cancelled_shown_seconds);
	BOOST_TEST(model.rows().empty());
}

BOOST_AUTO_TEST_CASE(AVetoedJob_HasNoCancel)
{
	const std::uint64_t id = job("past the point of no return");
	jobs.set_cancel_veto(id, [](bool) { return std::optional<std::string>("already writing"); });
	model.refresh(1.0);
	BOOST_REQUIRE(model.rows().size() == 1u);
	BOOST_TEST(!model.rows()[0].cancellable);
	model.cancel(id);
	BOOST_TEST(model.refusal().find("already writing") != std::string::npos);
	finish_all();
}

BOOST_AUTO_TEST_CASE(ItAsksOnlyWhenDrawn_AndForgetsWhatItShowedWhileClosed)
{
	const std::uint64_t id = job("gone while closed");
	model.refresh(1.0);
	model.refresh(1.1);
	BOOST_TEST(asked == 1);
	jobs.cancel(id);
	finish_all();
	BOOST_TEST(asked == 1);
	model.refresh(1.0 + 2.0 * edt::task_list_model::k_closed_after_seconds);
	BOOST_TEST(model.rows().empty());
}

BOOST_AUTO_TEST_SUITE_END()
