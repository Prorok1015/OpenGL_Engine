#pragma once
// The sandbox's generator system (#1825) in a test, registered by a game module as the sandbox's own does, with a test service
// that answers at once.

#include "generator.h"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/scene/level/scn_context_manager.h>

#include <chrono>
#include <memory>
#include <string_view>
#include <vector>

namespace test_util
{
	class generator_module final : public gs::game_module
	{
	public:
		explicit generator_module(std::vector<sandbox::picture_request>& asked) : m_asked(asked) {}
		std::string_view name() const override { return "generator_game"; }
		std::vector<std::string_view> depends_on() const override { return {}; }

	protected:
		void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
		{
			sandbox::register_generator_system(layer.systems(), data.require<gs::module_context>(),
				[&asked = m_asked](const sandbox::picture_request& request, ds::task_context& task) {
					asked.push_back(request);
					return sandbox::draw_test_picture(request, task, std::chrono::milliseconds{ 0 });
				});
		}

	private:
		std::vector<sandbox::picture_request>& m_asked;
	};

	// The module loaded into the services of `storage`, whose tasks run on `tasks`; unloaded with this.
	class generator_game
	{
	public:
		generator_game(ds::app_data_storage& storage, ds::task_system& tasks) : m_storage(storage)
		{
			if (!storage.has_value<ds::task_system>()) {
				storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
			}
			storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(storage.require<scn::context_manager>(), &tasks);
			m_loader.load(std::make_unique<generator_module>(asked), storage);
		}
		~generator_game() { m_loader.shutdown_all_services(m_storage); }
		generator_game(const generator_game&) = delete;
		generator_game& operator=(const generator_game&) = delete;

		// What the service was asked.
		std::vector<sandbox::picture_request> asked;

	private:
		ds::app_data_storage& m_storage;
		app::modules::module_loader m_loader;
	};
}
