#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/desc/desc_system.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <boost/json.hpp>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The pass types behind a pipeline (EPIC-85 section 4, #1620 PR 2): the registry a pipeline's `primitive` is looked up in,
// and the engine's own types, which take every pass of the default pipeline as it is.

namespace {

class named_type final : public rnd::pipeline_pass_type
{
public:
	explicit named_type(std::string name) : m_name(std::move(name)) {}

	std::string_view name() const override { return m_name; }
	std::string_view params_schema() const override { return {}; }
	void validate(const boost::json::object&, std::vector<std::string>&) const override {}
	std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return nullptr; }

private:
	std::string m_name;
};

std::vector<std::string> names_of(const rnd::pipeline_pass_registry& registry)
{
	return registry.names();
}

struct runtime_fixture : test_util::null_engine_fixture
{
	runtime_fixture() : null_engine_fixture(false) {}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }
	desc::desc_system& descs() { return storage.require<desc::desc_system>(); }
	rnd::render_system& render() { return storage.require<rnd::render_system>(); }

	// Mounts res:// again without `missing` (engine files: engine:// is res:// here), as a project that lacks them would.
	void remove_engine_files(std::initializer_list<std::string_view> missing)
	{
		res::resource_system& rs = resources();
		rs.unregistrate_resolver(res::tag::default_protocol());
		auto& ram = rs.registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
		test_util::mount_repo_res(ram);
		for (const std::string_view file : missing) {
			BOOST_REQUIRE(ram.erase(rs.engine_file(file)));
		}
	}

	std::vector<std::string> problems_of(std::string_view type_name, const rnd::pass_desc& pass)
	{
		const rnd::pipeline_pass_type* type = render().pass_registry().find(type_name);
		BOOST_REQUIRE(type);
		boost::json::object params;
		pass.serialize(params);
		std::vector<std::string> problems;
		type->validate(params, problems);
		return problems;
	}
};

} // namespace

BOOST_AUTO_TEST_SUITE(PipelinePassRegistryTests)

BOOST_AUTO_TEST_CASE(ATypeIsFoundWhileItsRegistrationLives_AndASecondOfTheSameNameIsRefused)
{
	rnd::pipeline_pass_registry registry;
	{
		rnd::pass_type_registration first = registry.add(std::make_shared<named_type>("game.a"));
		rnd::pass_type_registration second = registry.add(std::make_shared<named_type>("game.b"));
		BOOST_TEST(names_of(registry) == (std::vector<std::string>{ "game.a", "game.b" }), boost::test_tools::per_element());
		BOOST_REQUIRE(registry.find("game.a"));
		BOOST_TEST(registry.find("game.a")->name() == "game.a");

		rnd::pass_type_registration again = registry.add(std::make_shared<named_type>("game.a"));
		BOOST_TEST(names_of(registry).size() == 2u);
		again.reset();
		BOOST_TEST(registry.find("game.a"));

		first.reset();
		BOOST_TEST(!registry.find("game.a"));
		BOOST_TEST(registry.find("game.b"));
	}
	BOOST_TEST(names_of(registry).empty());
	BOOST_TEST(!registry.find("nothing"));
}

BOOST_AUTO_TEST_CASE(AMovedRegistrationRemovesItsTypeOnce)
{
	rnd::pipeline_pass_registry registry;
	rnd::pass_type_registration moved;
	{
		rnd::pass_type_registration original = registry.add(std::make_shared<named_type>("game.a"));
		moved = std::move(original);
	}
	BOOST_TEST(registry.find("game.a"));
	moved.reset();
	BOOST_TEST(!registry.find("game.a"));
}

// A name without a dot is the engine's: a pipeline that names it is refused when the engine has no such type.
BOOST_AUTO_TEST_CASE(ATypeOfAModuleHasADotInItsName_AndOneOfTheEngineHasNot)
{
	rnd::pipeline_pass_registry registry;
	const rnd::pass_type_registration dotless = registry.add(std::make_shared<named_type>("outline"));
	const rnd::pass_type_registration dotted = registry.add_engine_type(std::make_shared<named_type>("game.outline"));
	BOOST_TEST(names_of(registry).empty());
	const rnd::pass_type_registration engine = registry.add_engine_type(std::make_shared<named_type>("outline"));
	const rnd::pass_type_registration module = registry.add(std::make_shared<named_type>("game.outline"));
	BOOST_TEST(names_of(registry) == (std::vector<std::string>{ "outline", "game.outline" }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(ATypeWhoseNameOrSchemaIsNotUsable_IsNotRegistered)
{
	struct odd_type final : rnd::pipeline_pass_type
	{
		std::string_view name() const override { return names ? "game.odd" : throw std::runtime_error("no name"); }
		std::string_view params_schema() const override { return schema; }
		void validate(const boost::json::object&, std::vector<std::string>&) const override {}
		std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return nullptr; }

		bool names = true;
		std::string schema;
	};
	rnd::pipeline_pass_registry registry;
	const auto type = std::make_shared<odd_type>();
	for (const std::string_view schema : { "{ no json", "[]", "{}", R"({"width":1})", R"({"name":"game.odd","fields":[{"name":"width","kind":"thick"}]})" }) {
		BOOST_TEST_INFO(schema);
		type->schema = schema;
		const rnd::pass_type_registration refused = registry.add(type);
		BOOST_TEST(!registry.find("game.odd"));
	}
	type->schema.clear();
	type->names = false;
	const rnd::pass_type_registration refused = registry.add(type);
	BOOST_TEST(names_of(registry).empty());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(PipelineEngineTypesTests, runtime_fixture)

BOOST_AUTO_TEST_CASE(TheEngineRegistersItsPrimitives)
{
	BOOST_TEST(names_of(render().pass_registry()) == (std::vector<std::string>{ "draw", "fullscreen", "debug_lines", "clear", "composite" }),
		boost::test_tools::per_element());
}

// The decision of #1620: the frame has no other path, so the default pipeline must load, compile and be taken by the
// engine's types without a problem.
BOOST_AUTO_TEST_CASE(TheDefaultPipeline_CompilesAndEveryPassIsTakenByItsType)
{
	auto handle = resources().require_sync<rnd::pipeline_desc>(resources().engine_file("pipelines/default.pipeline.desc"));
	test_util::pump(tasks);
	const rnd::compiled_pipeline pipeline = rnd::compile_pipeline(resources(), descs(), handle);
	for (const rnd::pipeline_problem& problem : pipeline.problems) {
		BOOST_ERROR(problem.json_pointer << ": " << problem.message);
	}
	BOOST_REQUIRE(!pipeline.passes.empty());

	for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
		BOOST_TEST_CONTEXT("pass " << pass.name) {
			BOOST_REQUIRE(pass.pass.primitive);
			const rnd::pipeline_pass_type* type = render().pass_registry().find(*pass.pass.primitive);
			BOOST_REQUIRE(type);
			boost::json::object params;
			pass.pass.serialize(params);
			std::vector<std::string> problems;
			type->validate(params, problems);
			BOOST_TEST(problems.empty());
			for (const std::string& problem : problems) BOOST_TEST_MESSAGE(problem);
			BOOST_TEST(type->create(params) != nullptr);
		}
	}
	// What the engine's types check of each pass (its shader files there) holds for the whole pipeline too.
	BOOST_TEST(render().set_pipeline(pipeline).empty());
}

// A mode the engine has no program for may be declared by the shaders (#1620 PR 3): no problem of the pass. The type makes a
// pass only for a mode of the pipeline that is set, which has its variants resolved.
BOOST_AUTO_TEST_CASE(ADrawPassOfAModeWithoutAnEngineProgram_IsNoProblemOfItsType)
{
	const rnd::pipeline_pass_type* draw = render().pass_registry().find("draw");
	BOOST_REQUIRE(draw);
	rnd::pass_desc pass;
	pass.primitive = "draw";
	pass.shader = rnd::pass_shader_desc{};
	pass.shader->source = rnd::pass_shader_source::shader_pass;
	pass.shader->shader_pass = "no_such_mode";
	boost::json::object params;
	pass.serialize(params);
	std::vector<std::string> problems;
	draw->validate(params, problems);
	BOOST_TEST(problems.empty());
	BOOST_TEST(draw->create(params) == nullptr);

	rnd::compiled_pipeline pipeline;
	pipeline.source = res::tag{ "memory://t/mode.pipeline.desc" };
	rnd::compiled_pipeline_pass& link = pipeline.passes.emplace_back();
	link.name = "mode";
	link.pass = pass;
	BOOST_TEST(render().set_pipeline(pipeline).empty());
	BOOST_TEST(draw->create(params) != nullptr);
}

BOOST_AUTO_TEST_CASE(AFullscreenPassWithoutItsShaders_IsAProblemOfItsType)
{
	const rnd::pipeline_pass_type* fullscreen = render().pass_registry().find("fullscreen");
	BOOST_REQUIRE(fullscreen);
	rnd::pass_desc pass;
	pass.primitive = "fullscreen";
	boost::json::object params;
	pass.serialize(params);
	std::vector<std::string> problems;
	fullscreen->validate(params, problems);
	BOOST_TEST(problems.size() == 1u);
}

BOOST_AUTO_TEST_CASE(AFullscreenPassWhoseShaderFileIsMissing_IsAProblemOfItsType)
{
	const rnd::pipeline_pass_type* fullscreen = render().pass_registry().find("fullscreen");
	BOOST_REQUIRE(fullscreen);
	rnd::pass_desc pass;
	pass.primitive = "fullscreen";
	pass.shader = rnd::pass_shader_desc{};
	pass.shader->vertex = res::tag{ "res://shaders/no_such.vert" };
	pass.shader->fragment = resources().engine_file("shaders/composition.frag");
	boost::json::object params;
	pass.serialize(params);
	std::vector<std::string> problems;
	fullscreen->validate(params, problems);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].find("res://shaders/no_such.vert") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ACompositePassWithoutItsShaderFile_IsAProblemOfItsType)
{
	remove_engine_files({ "shaders/overlay.frag" });
	rnd::pass_desc pass;
	pass.primitive = "composite";
	pass.source = rnd::pass_composite_source::overlays;
	const std::vector<std::string> problems = problems_of("composite", pass);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].find("overlay.frag") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheDepthOnlyFallbackWhoseShaderFileIsMissing_IsAProblemOfADrawPass)
{
	remove_engine_files({ "shaders/z_prepass.vert" });
	rnd::pass_desc pass;
	pass.primitive = "draw";
	pass.shader = rnd::pass_shader_desc{};
	pass.shader->source = rnd::pass_shader_source::shader_pass;
	pass.shader->shader_pass = "depth_only";
	const std::vector<std::string> problems = problems_of("draw", pass);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].find("z_prepass.vert") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ADebugLinesPassWhoseShaderFileIsMissing_IsAProblemOfItsType)
{
	remove_engine_files({ "shaders/debug_line.frag", "shaders/debug_text.vert" });
	rnd::pass_desc pass;
	pass.primitive = "debug_lines";
	const std::vector<std::string> problems = problems_of("debug_lines", pass);
	BOOST_REQUIRE_EQUAL(problems.size(), 2u);
	BOOST_TEST(problems[0].find("debug_line.frag") != std::string::npos);
	BOOST_TEST(problems[1].find("debug_text.vert") != std::string::npos);
}

// A disabled pass never runs, so what it names is not checked: its missing type does not fail the pipeline.
BOOST_AUTO_TEST_CASE(SetPipeline_TakesAPipelineWhoseDisabledPassHasNoType)
{
	rnd::compiled_pipeline pipeline;
	pipeline.source = res::tag{ "memory://t/disabled.pipeline.desc" };
	rnd::compiled_pipeline_pass& off = pipeline.passes.emplace_back();
	off.name = "off";
	off.enabled = false;
	off.pass.primitive = "no_such_type";
	BOOST_TEST(render().set_pipeline(pipeline).empty());
}

// A pipeline that did not compile is not made runnable: set_pipeline forwards its compile problems, adds none of its own,
// and leaves no pipeline set.
BOOST_AUTO_TEST_CASE(SetPipeline_ForwardsTheCompileProblems)
{
	rnd::compiled_pipeline pipeline;
	pipeline.source = res::tag{ "memory://t/broken.pipeline.desc" };
	rnd::pipeline_problem problem;
	problem.code = "pipeline.broken";
	problem.json_pointer = "/passes/0";
	problem.message = "the link names no pass";
	pipeline.problems.push_back(problem);
	pipeline.passes.emplace_back().name = "unresolved";

	const std::vector<std::string> problems = render().set_pipeline(pipeline);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].find("the link names no pass") != std::string::npos);
	BOOST_TEST(problems[0].find("/passes/0") != std::string::npos);
}

// The runtime's own problems: a pass whose type is not registered, and a type that makes no pass for it.
BOOST_AUTO_TEST_CASE(SetPipeline_ReportsAMissingTypeAndATypeThatMadeNoPass)
{
	rnd::pass_type_registration fake = render().pass_registry().add_engine_type(std::make_shared<named_type>("makes_nothing"));
	rnd::compiled_pipeline pipeline;
	pipeline.source = res::tag{ "memory://t/runtime.pipeline.desc" };
	rnd::compiled_pipeline_pass& unknown = pipeline.passes.emplace_back();
	unknown.name = "unknown";
	unknown.pass.primitive = "no_such_type";
	rnd::compiled_pipeline_pass& empty = pipeline.passes.emplace_back();
	empty.name = "empty";
	empty.pass.primitive = "makes_nothing";

	const std::vector<std::string> problems = render().set_pipeline(pipeline);
	BOOST_REQUIRE_EQUAL(problems.size(), 2u);
	BOOST_TEST(problems[0] == "pass 'unknown': no pass type 'no_such_type'");
	BOOST_TEST(problems[1] == "pass 'empty': its type 'makes_nothing' made no pass");
	fake.reset();
}

BOOST_AUTO_TEST_SUITE_END()
