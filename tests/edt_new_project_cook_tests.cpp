#include <boost/test/unit_test.hpp>
#include "edt_template_ids.h"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/desc/desc_schema_desc.h>
#include <snk/game_cook/gck_cook.h>
#include <snk/gui/gui_gui_service_init.h>
#include <snk/project/prj_create.h>
#include <snk/render/rnd_render_service_init.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>

// What a person gets from File > New Project is packaged as it is: the engine's version and ids of its own are there, so
// the cook asks for no migration (#224).
namespace {

namespace fs = std::filesystem;

// The template module's types: the module itself is not built into the tests.
class template_config final : public desc::schema_desc<template_config>
{
public:
	static constexpr std::string_view __type = "game.config";
	using base_type = desc::desc_base;

	float player_speed = 4.0f;
	int goal = 10;

	BOOST_DESCRIBE_CLASS(template_config, (), (player_speed, goal), (), ())
};

class template_spin final : public desc::schema_desc<template_spin, desc::schema_kind::component>
{
public:
	static constexpr std::string_view __type = "game.spin_desc";
	using base_type = desc::desc_base;

	float speed = 90.0f;

	BOOST_DESCRIBE_CLASS(template_spin, (), (speed), (), ())
};

}

BOOST_FIXTURE_TEST_SUITE(EdtNewProjectCookTests, test_util::scene_env)

BOOST_AUTO_TEST_CASE(ANewProjectCooksWithoutAMigration)
{
	engine::render::register_render_descs(*descs);
	engine::gui::register_gui_descs(*descs);
	descs->register_document<template_config>("game.config");
	descs->register_component_desc<template_spin>("game.spin_desc");
	test_util::temp_dir dir{ "new_project_cook" };
	const fs::path project = dir.path() / "game";
	const auto created = prj::create_project(fs::path{ SNK_EDITOR_DATA_DIR } / "templates" / "projects" / "empty", project, "Game",
		[](const fs::path& staging) { return edt::give_template_fresh_ids(staging); });
	BOOST_REQUIRE_MESSAGE(created.error.empty(), created.error);

	gck::cook_request request;
	request.project = project;
	request.engine_resources = SNK_CORE_RES_DIR;
	request.output = dir.path() / "out" / "Game.pak";
	const gck::cook_report report = gck::cook_project(request, { *descs, {}, {} });
	std::string problems;
	for (const gck::problem& found : report.problems) problems += gck::to_text(found) + "\n";
	BOOST_TEST((report.status == gck::cook_status::ok), problems);
	// The start scene's effect and unlit node bring their files into the game (#2041).
	for (const char* file : { "engine://particles/sparks.prefab.desc", "res://materials/ball.mat.desc", "engine://materials/unlit.mat.desc" }) {
		BOOST_TEST((std::ranges::find(report.files, std::string_view{ file }, &gck::packed_file::path) != report.files.end()), file);
	}
}

BOOST_AUTO_TEST_SUITE_END()
