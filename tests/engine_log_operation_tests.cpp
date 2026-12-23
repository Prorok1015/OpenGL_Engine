#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "test_manual_tasks.hpp"
#include <snk/command/cmd_registry.h>
#include <snk/common/logger/engine_log_operation.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// What a warning or an error says of the operation it was logged in (#1817).

namespace
{
	using engine::log_operation;

	struct captured_log
	{
		captured_log()
		{
			sink = engine::add_log_sink([this](std::string_view category, engine::log_level, std::string_view message) {
				if (category == "test/operation" || category == "task") lines.emplace_back(message);
			});
		}

		bool has(std::string_view wanted) const
		{
			return std::ranges::any_of(lines, [wanted](const std::string& line) { return line == wanted; });
		}

		std::vector<std::string> lines;
		engine::log_sink_handle sink; // last: removed first
	};

	void warning_system() { egLOG_WARN("test/operation", "from a system"); }

	struct warning_pass_type final : rnd::pipeline_pass_type
	{
		struct pass final : rnd::pass_instance
		{
			void execute(rnd::view_context&, rnd::driver::driver_interface&) override { egLOG_WARN("test/operation", "nothing to draw"); }
		};

		std::string_view name() const override { return "game.warning"; }
		std::string_view params_schema() const override { return {}; }
		void validate(const boost::json::object&, std::vector<std::string>&) const override {}
		std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return std::make_unique<pass>(); }
	};
}

BOOST_FIXTURE_TEST_SUITE(LogOperationTests, captured_log)

BOOST_AUTO_TEST_CASE(AWarning_NamesTheOperationsAroundIt_TheInnermostFirst)
{
	egLOG_WARN("test/operation", "outside");
	{
		const log_operation command("command", "viewport.capture");
		{
			const log_operation pass("pass", "opaque", "pipeline", "main.pipeline.desc");
			egLOG_ERROR("test/operation", "no pipeline");
			egLOG_INFO("test/operation", "a note");
		}
		egLOG_WARN("test/operation", "after the pass");
	}
	egLOG_WARN("test/operation", "outside again");

	const std::vector<std::string> expected{ "outside", "no pipeline [in: pass 'opaque' of pipeline 'main.pipeline.desc' < command 'viewport.capture']", "a note",
		"after the pass [in: command 'viewport.capture']", "outside again" };
	BOOST_TEST(lines == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(TheJournal_KeepsWhatTheListenersSee)
{
	const std::uint64_t from = engine::log_journal_next_seq();
	const log_operation command("command", "file.save");
	egLOG_WARN("test/operation", "not written");
	const engine::log_page page = engine::read_log_journal({ .since_seq = from, .category = "test/operation" });
	BOOST_REQUIRE_EQUAL(page.entries.size(), 1u);
	BOOST_TEST(page.entries[0].text == "not written [in: command 'file.save']");
}

BOOST_AUTO_TEST_CASE(ATask_IsNotAPartOfTheOperationThatRanItInline)
{
	ds::task_system tasks{ test_util::manual_tasks() };
	const auto task = tasks.run(ds::lane::compute, { .name = "decode" }, [](ds::task_context&) { egLOG_WARN("test/operation", "slow"); });
	{
		const log_operation command("command", "file.save");
		BOOST_TEST(tasks.run_one(ds::lane::compute));
		egLOG_WARN("test/operation", "back");
	}
	BOOST_TEST(has("slow [in: task 'decode']"));
	BOOST_TEST(has("back [in: command 'file.save']"));
}

BOOST_AUTO_TEST_CASE(AContinuationThatThrows_NamesItsTask)
{
	ds::task_system tasks{ test_util::manual_tasks() };
	ds::lifetime owner;
	auto bound = tasks.run(ds::lane::compute, { .name = "import cat.png" }, owner, [](ds::task_context&) { return 1; });
	auto free = tasks.run(ds::lane::io, { .name = "read" }, [](ds::task_context&) { return 1; });
	bound.then_main(owner, [](const ds::task_result<int>&) { throw std::runtime_error("no room"); });
	free.then_main(owner, [](const ds::task_result<int>&) { throw std::runtime_error("no file"); });
	test_util::pump(tasks);
	const auto names = [this](std::string_view error, std::string_view task) {
		return std::ranges::any_of(lines, [&](const std::string& line) {
			return line.find(error) != std::string::npos && line.find(task) != std::string::npos;
		});
	};
	BOOST_TEST(names("threw: no room", "[in: continuation of task 'import cat.png'"));
	BOOST_TEST(names("threw: no file", "[in: continuation of task 'read'"));
}

BOOST_AUTO_TEST_CASE(ACommand_IsNamed)
{
	cmd::command_registry commands;
	cmd::command_desc desc;
	desc.id = "test.warn";
	desc.summary = "warns";
	desc.args_schema = cmd::no_args_schema();
	desc.invoke = [](const cmd::call&) {
		egLOG_WARN("test/operation", "from a command");
		return cmd::result::success();
	};
	const cmd::registration registered = commands.add(std::move(desc));
	BOOST_REQUIRE(registered.active());

	BOOST_TEST(commands.invoke("test.warn", cmd::call{}).ok);
	BOOST_TEST(has("from a command [in: command 'test.warn']"));
}

BOOST_AUTO_TEST_CASE(ASystem_IsNamedWithItsWorld)
{
	ecs::system_factory systems;
	systems.register_system<&warning_system>("game::spin");
	scn::context_set set("level", nullptr);
	set.create_context("main", 0);
	set.create_context("ui", 1);
	set.add_systems(set.get("main"), { "game::spin" }, systems);
	set.add_systems(set.get("ui"), { "game::spin" }, systems);
	set.update(std::chrono::duration<float>(0.001f));
	BOOST_TEST(has("from a system [in: system 'game::spin' of world 'main']"));
	BOOST_TEST(has("from a system [in: system 'game::spin' of world 'ui']"));
}

BOOST_FIXTURE_TEST_CASE(AWarningInsideAPass_NamesThePassAndItsPipeline, test_util::render_scene_fixture)
{
	const rnd::pass_type_registration registration =
		storage.require<rnd::render_system>().pass_registry().add(std::make_shared<warning_pass_type>());
	const res::tag pipeline{ res::tag::memory, "log_operation/view.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"complain","primitive":"game.warning","targets":{"color":[{"name":"view.color","load":"load"}]}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(pipeline, std::vector<std::byte>(data, data + text.size())));
	auto& world = add_world("main");
	add_camera(world, 0, { 0, 0, 64, 64 });
	auto& reg = world.state();
	scn::camera_pipeline view;
	view.pipeline = pipeline;
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front(), view);

	captured_log log;
	BOOST_REQUIRE_EQUAL(run_frames(6), 6);
	BOOST_TEST(log.has("nothing to draw [in: pass 'complain' of pipeline 'memory://log_operation/view.pipeline.desc']"));
}

BOOST_AUTO_TEST_SUITE_END()
