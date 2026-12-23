#include <boost/test/unit_test.hpp>
#include "edt_render_pipeline_problems.h"
#include <snk/render/rnd_render_system.h>
#include <string>
#include <vector>

namespace {

rnd::pipeline_problem problem_of(std::string_view file, std::string_view code, std::string_view pointer)
{
	rnd::pipeline_problem out;
	out.scope = res::tag{ std::string(file) };
	out.code = std::string(code);
	out.json_pointer = std::string(pointer);
	out.message = "why";
	return out;
}

} // namespace

BOOST_AUTO_TEST_SUITE(EdtRenderPipelineProblems)

BOOST_AUTO_TEST_CASE(AModeWithoutAProgramIsAWarning_AnythingElseAnError)
{
	const auto rows = edt::pipeline_problem_publisher::to_problems({
		problem_of("res://a.pipeline.desc", rnd::k_mode_without_program_code, "/passes/1/shader/shader_pass"),
		problem_of("res://a.pipeline.desc", "pipeline/pass", "") });
	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::warning));
	BOOST_TEST(rows[0].message == "/passes/1/shader/shader_pass: why");
	BOOST_TEST((rows[1].severity == edt::problem_severity::error));
	BOOST_TEST(rows[1].message == "why");
}

BOOST_AUTO_TEST_CASE(TheRowsOfAnEditedFileAreLeftToItsWindow)
{
	edt::problem_list problems;
	edt::pipeline_problem_publisher publisher;
	bool edited = false;
	int asked = 0;
	const auto follow = [&](std::uint64_t generation) {
		publisher.follow(problems, generation, [&] {
			++asked;
			return std::vector<rnd::pipeline_problem>{ problem_of("res://a.pipeline.desc", "pipeline/pass", "") };
		}, [&](const res::tag&) { return edited; });
	};
	const auto count = [&] { return problems.count(edt::problem_severity::error); };

	follow(1);
	BOOST_TEST(count() == 1u);
	edited = true;
	follow(1);
	BOOST_TEST(count() == 0u);
	edited = false;
	follow(1);
	BOOST_TEST(count() == 1u);
	BOOST_TEST(asked == 1);
}

BOOST_AUTO_TEST_SUITE_END()
