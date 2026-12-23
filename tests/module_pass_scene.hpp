#pragma once
#include "rnd_pipeline_call_fixture.hpp"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace test_util {

// A camera drawn by a pipeline whose second pass of three is a module's ("game.outline"), and a loader for that module.
struct module_pass_scene : render_scene_fixture
{
	static constexpr std::string_view outlined = R"({"__type":"pipeline_desc","__version":1,"targets":{"glow":{"format":"RGBA8","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"glow","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline","params":{"width":2},"targets":{"color":[{"name":"glow","load":"load"}]}},
		{"__type":"pass_desc","__version":1,"name":"again","primitive":"clear","targets":{"color":[{"name":"glow","load":"clear"}]}}]})";
	static constexpr std::string_view schema = R"({"name":"game.outline","version":1,"kind":"component","fields":[
		{"name":"width","key":"/width","kind":"f32","default":1}]})";

	module_pass_scene() : render_scene_fixture(false)
	{
		driver = dynamic_cast<rnd::driver::null::driver*>(render().get_driver());
		BOOST_REQUIRE(driver);
		if (!storage.has_value<ds::task_system>()) {
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}
		auto& contexts = storage.require<scn::context_manager>();
		storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(contexts, &tasks);

		put(outlined);
		// Not in "level": the worlds of that set go with every load and unload of a module.
		contexts.create_set("pictures");
		auto& world = contexts.create_context("pictures", "main", scn::context_kind::level);
		add_camera(world, 0, { 0, 0, 64, 64 });
		auto& reg = world.state();
		for (const entt::entity camera : reg.view<scn::camera_component>()) {
			scn::camera_pipeline view;
			view.pipeline = pipeline;
			reg.emplace<scn::camera_pipeline>(camera, view);
		}
	}

	~module_pass_scene() { loader.shutdown_all_services(storage); }

	rnd::render_system& render() { return storage.require<rnd::render_system>(); }

	void put(std::string_view text)
	{
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(memory_files->store(pipeline, std::vector<std::byte>(data, data + text.size())));
	}

	void change(std::string_view text)
	{
		put(text);
		storage.require<res::resource_system>().signal_changed(pipeline);
		pump(tasks);
	}

	// The passes of a frame in which nothing is still loading.
	std::size_t passes_of_a_frame()
	{
		pump(tasks);
		BOOST_REQUIRE_EQUAL(run_frames(2), 2);
		const std::size_t before = driver->calls().render_pass_begins;
		BOOST_REQUIRE_EQUAL(run_frames(1), 1);
		return driver->calls().render_pass_begins - before;
	}

	std::vector<std::string> problem_codes()
	{
		std::vector<std::string> codes;
		for (const rnd::pipeline_problem& problem : render().pipeline_problems()) codes.push_back(problem.code);
		return codes;
	}

	const res::tag pipeline{ res::tag::memory, "outlined.pipeline.desc" };
	const std::vector<std::string> no_type{ "pipeline/unknown_primitive" };
	rnd::driver::null::driver* driver = nullptr;
	app::modules::module_loader loader;
};

}
