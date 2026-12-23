#include <boost/test/unit_test.hpp>
#include "module_pass_scene.hpp"
#include "edt_pipeline_check.h"
#include <snk/game/gs_game_module.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <boost/json.hpp>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The code pass of a game module (#1627): registered through gs::module_context, gone before the module's own shutdown.

namespace {

struct pass_log
{
	int executed = 0;
	int instances = 0;
	int types = 0;
	int at_shutdown = -1;
	std::vector<bool> registered;
	std::function<void()> on_execute;
	std::function<void()> on_create;
	std::function<void()> on_validate;
	gs::module_context* context = nullptr;
};

struct module_options
{
	std::vector<std::string> names{ "game.outline" };
	std::string schema{ test_util::module_pass_scene::schema };
	std::string refusal{};
	bool throws = false;
};

class logged_pass final : public rnd::pass_instance
{
public:
	explicit logged_pass(pass_log& log) : m_log(log) { ++m_log.instances; }
	~logged_pass() override { --m_log.instances; }

	void execute(rnd::view_context& view, rnd::driver::driver_interface& driver) override
	{
		rnd::driver::render_pass_desc pass;
		if (!view.attachments(pass)) return;
		driver.begin_render_pass(pass);
		driver.end_render_pass();
		++m_log.executed;
		if (m_log.on_execute) m_log.on_execute();
	}

private:
	pass_log& m_log;
};

class logged_type final : public rnd::pipeline_pass_type
{
public:
	logged_type(pass_log& log, std::string name, const module_options& options)
		: m_log(log), m_name(std::move(name)), m_schema(options.schema), m_refusal(options.refusal) { ++m_log.types; }
	~logged_type() override { --m_log.types; }

	std::string_view name() const override { return m_name; }
	std::string_view params_schema() const override { return m_schema; }
	void validate(const boost::json::object&, std::vector<std::string>& problems) const override
	{
		if (m_log.on_validate) m_log.on_validate();
		if (!m_refusal.empty()) problems.push_back(m_refusal);
	}
	std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override
	{
		if (m_log.on_create) m_log.on_create();
		return std::make_unique<logged_pass>(m_log);
	}

private:
	pass_log& m_log;
	std::string m_name;
	std::string m_schema;
	std::string m_refusal;
};

class pass_module final : public gs::game_module
{
public:
	pass_module(pass_log& log, module_options options) : m_log(log), m_options(std::move(options)) {}
	std::string_view name() const override { return "pass_probe"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		auto& context = data.require<gs::module_context>();
		m_log.context = &context;
		for (const std::string& type : m_options.names) {
			m_log.registered.push_back(context.register_pass_type(std::make_unique<logged_type>(m_log, type, m_options)));
		}
		if (m_options.throws) throw std::runtime_error("registration failed");
	}

	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override { m_log.at_shutdown = m_log.instances + m_log.types; }

private:
	pass_log& m_log;
	module_options m_options;
};

struct module_pass_fixture : test_util::module_pass_scene
{
	// Here, not in the base: the module's shutdown writes to the log.
	~module_pass_fixture() { loader.shutdown_all_services(storage); }

	void load(module_options options = {}) { loader.load(std::make_unique<pass_module>(log, std::move(options)), storage); }
	void unload() { loader.unload("pass_probe", storage); }

	std::function<void()> refused_unload(int& refused)
	{
		return [this, &refused] {
			try {
				unload();
			} catch (const std::logic_error& error) {
				const std::string_view why = error.what();
				BOOST_TEST(why.find("a frame is drawn or a pipeline is built") != std::string_view::npos, why);
				++refused;
			}
		};
	}

	void check_drawn_without_the_module()
	{
		const int executed = log.executed;
		BOOST_TEST(log.instances == 0);
		BOOST_TEST(log.types == 0);
		BOOST_TEST(!render().pass_registry().find("game.outline"));
		BOOST_TEST(passes_of_a_frame() == 2u);
		BOOST_TEST(log.executed == executed);
	}

	pass_log log;
};

} // namespace

BOOST_FIXTURE_TEST_SUITE(GsModulePassTests, module_pass_fixture)

BOOST_AUTO_TEST_CASE(APassOfAModuleDraws_IsLeftOutAfterTheUnload_AndIsBackWithTheNextLoad)
{
	load();
	BOOST_REQUIRE_EQUAL(log.registered.size(), 1u);
	BOOST_TEST(log.registered.front());
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(log.executed > 0);
	BOOST_TEST(problem_codes().empty());

	unload();
	// The passes and the type went before the module's own shutdown.
	BOOST_TEST(log.at_shutdown == 0);
	check_drawn_without_the_module();
	BOOST_TEST(problem_codes() == no_type, boost::test_tools::per_element());

	load();
	const int executed = log.executed;
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(log.executed > executed);
	BOOST_TEST(problem_codes().empty());
}

BOOST_AUTO_TEST_CASE(AModuleThatThrowsAfterItRegistered_LeavesNoType)
{
	BOOST_CHECK_THROW(load({ .throws = true }), std::runtime_error);
	BOOST_REQUIRE_EQUAL(log.registered.size(), 1u);
	BOOST_TEST(log.registered.front());
	check_drawn_without_the_module();
}

BOOST_AUTO_TEST_CASE(ATypeIsRefused_WithATakenNameOrWithoutADot)
{
	load({ .names = { "game.outline", "game.outline", "outline", "clear" } });
	BOOST_TEST((log.registered == std::vector<bool>{ true, false, false, false }));
	BOOST_TEST(log.types == 1);
	BOOST_TEST(render().pass_registry().find("clear") != nullptr);
	BOOST_TEST(passes_of_a_frame() == 3u);
}

BOOST_AUTO_TEST_CASE(ATypeWithABrokenSchemaIsRefused)
{
	load({ .schema = "{ not json" });
	BOOST_TEST((log.registered == std::vector<bool>{ false }));
	check_drawn_without_the_module();
}

BOOST_AUTO_TEST_CASE(AnEngineThatDrawsNothing_RefusesAType)
{
	load();
	auto* layer = storage.require<scn::context_manager>().game_layer();
	BOOST_REQUIRE(layer);
	gs::module_context headless(*layer, nullptr, nullptr);
	BOOST_TEST(!headless.register_pass_type(std::make_unique<logged_type>(log, "game.other", module_options{})));
	BOOST_TEST(log.types == 1);
}

BOOST_AUTO_TEST_CASE(TheUnloadFromAPass_IsRefused_AndTheModuleStays)
{
	load();
	int refused = 0;
	log.on_execute = refused_unload(refused);
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(refused == log.executed);
	BOOST_TEST(refused > 0);
	BOOST_TEST(log.instances == 1);
	log.on_execute = {};

	BOOST_TEST(!render().running_passes());
	unload();
	check_drawn_without_the_module();
}

BOOST_AUTO_TEST_CASE(TheUnloadWhileAPipelineIsBuilt_IsRefused)
{
	load();
	int refused = 0;
	log.on_create = refused_unload(refused);
	test_util::pump(tasks);
	render().set_default_pipeline(pipeline);
	BOOST_TEST(refused == 1);
	BOOST_TEST(!render().running_passes());
	log.on_create = {};
	unload();
	check_drawn_without_the_module();
}

// The editor's pipeline window asks the type outside a frame and a build of the renderer.
BOOST_AUTO_TEST_CASE(TheUnloadWhileTheEditorChecksAPipeline_IsRefused)
{
	load();
	int refused = 0;
	log.on_validate = refused_unload(refused);
	const auto no_parents = [](const res::tag&, std::string&) -> const rnd::pass_desc* { return nullptr; };
	const edt::pipeline_check checked = edt::check_pipeline_value(storage.require<desc::desc_system>(), pipeline,
		boost::json::parse(outlined).as_object(), no_parents, &render().pass_registry());
	BOOST_TEST(checked.problems.empty());
	BOOST_TEST(refused == 1);
	BOOST_TEST(log.types == 1);
	BOOST_TEST(!render().running_passes());
	log.on_validate = {};
	unload();
	check_drawn_without_the_module();
}

// A view drawn on request asks for its pipeline while the frame is extracted.
BOOST_AUTO_TEST_CASE(TheUnloadWhileTheExtractionBuildsAPipeline_IsRefused)
{
	auto* world = storage.require<scn::context_manager>().get_set("pictures").find("main");
	BOOST_REQUIRE(world);
	auto& reg = world->state();
	const entt::entity camera = reg.view<scn::camera_component>().front();
	reg.get<scn::camera_component>(camera).color_targets.push_back(res::tag{ res::tag::memory, "__module_pass_rt" });
	reg.get<scn::camera_pipeline>(camera).refresh = scn::camera_refresh::on_request;
	load();
	int refused = 0;
	log.on_create = refused_unload(refused);
	test_util::pump(tasks);
	BOOST_REQUIRE_EQUAL(run_frames(2), 2);
	BOOST_TEST(refused == 1);
	BOOST_TEST(log.executed > 0);
}

BOOST_AUTO_TEST_CASE(TheReleaseOfTheTypesFromAPass_IsRefused_AndTheUnloadStillTakesThem)
{
	load();
	BOOST_REQUIRE(log.context);
	log.on_execute = [this] { log.context->release_pass_types(); };
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(log.instances == 1);
	BOOST_TEST(log.types == 1);
	log.on_execute = {};
	unload();
	BOOST_TEST(log.at_shutdown == 0);
	check_drawn_without_the_module();
}

BOOST_AUTO_TEST_CASE(ThePassThatReadsTheModulesTarget_GoesAndComesBackWithIt_AlsoInABrokenFile)
{
	const std::string_view chain = R"({"__type":"pipeline_desc","__version":1,"targets":{
			"base":{"format":"RGBA8","size":"view"},"glow":{"format":"RGBA8","size":"view"},"final":{"format":"RGBA8","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"base","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline","inputs":["base"],"targets":{"color":[{"name":"glow","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"compose","primitive":"clear","inputs":["glow"],"targets":{"color":[{"name":"final","load":"clear"}]}}]})";
	for (const bool broken : { false, true }) {
		BOOST_TEST_CONTEXT("broken file: " << broken) {
			change(chain);
			load();
			BOOST_TEST(passes_of_a_frame() == 3u);
			if (broken) change("{ not json");
			BOOST_TEST(passes_of_a_frame() == 3u);
			unload();
			BOOST_TEST(passes_of_a_frame() == 1u);
			load();
			BOOST_TEST(passes_of_a_frame() == 3u);
			unload();
		}
	}
}

BOOST_AUTO_TEST_CASE(TheLastGoodPipelineOfABrokenFile_LosesThePass_AndGetsItBack)
{
	load();
	BOOST_TEST(passes_of_a_frame() == 3u);
	change("{ not json");
	BOOST_TEST(passes_of_a_frame() == 3u);
	const std::vector<std::string> broken = problem_codes();
	BOOST_TEST(!broken.empty());

	unload();
	check_drawn_without_the_module();
	BOOST_TEST(problem_codes() == broken, boost::test_tools::per_element());

	load();
	const int executed = log.executed;
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(log.executed > executed);
}

BOOST_AUTO_TEST_CASE(APassTheModuleRefused_IsAskedAgain_WhenTheNextBuildOfTheModuleIsLoaded)
{
	load({ .refusal = "no outline today" });
	BOOST_TEST(passes_of_a_frame() == 2u);
	BOOST_TEST(problem_codes().size() == 1u);
	unload();
	check_drawn_without_the_module();
	BOOST_TEST(problem_codes() == no_type, boost::test_tools::per_element());

	load();
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(problem_codes().empty());
}

BOOST_AUTO_TEST_SUITE_END()
