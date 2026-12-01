#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_module_source.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/ecs/ecs_component.h>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_engine_frame_stages.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_settings.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include "rnd_null_driver.h"
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_module_layout_key.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_event_subscriptions.h>
#include <snk/scene/scn_scene_layer.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// A game module in the same binary (#220 PR-6, MODULE_LAYER.md): module_loader gives it a layer, it registers a desc
// type with its spawner, a system, a component's meta, a message type and a service of its own there, keeps its
// registrations in base registries and its tasks in the layer, and unloading it leaves the root storage and the base
// registries as they were.

namespace {

struct game_component {
	int value = 0;
};

struct base_component {
	int ticks = 0;
};

struct game_message {
	int value = 0;
};

struct game_desc : desc::desc_base {
	int value = 0;

	void deserialize(desc::desc_system&, const boost::json::object& obj) override
	{
		if (const auto* v = obj.if_contains("value")) value = static_cast<int>(v->to_number<std::int64_t>());
	}
	void serialize(boost::json::object& obj) const override { obj["value"] = value; }
};

// What the module did, for the tests to look at.
std::vector<std::string> g_teardown;
bool g_task_ran = false;
std::optional<ds::task_handle<void>> g_task;

struct game_service {
	~game_service() { g_teardown.emplace_back("service"); }
	int frames = 0;
};

void game_move(entt::view<entt::get_t<game_component>> view)
{
	for (auto&& [entity, component] : view.each()) {
		++component.value;
	}
}

// One instance per world that runs it: destroyed with the world.
struct game_world_system : ecs::system_interface {
	~game_world_system() override { g_teardown.emplace_back("world"); }
	void run() {}
};

void base_tick(entt::view<entt::get_t<base_component>> view)
{
	for (auto&& [entity, component] : view.each()) {
		++component.ticks;
	}
}

class test_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "test_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		layer.descs().register_component_desc<game_desc>("game_desc");
		layer.assembler().register_desc_spawner("game_desc", [](entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view) {
			reg.emplace_or_replace<game_component>(e, game_component{ static_cast<const game_desc&>(base).value });
		});
		layer.systems().register_system<&game_move>("game::move");
		layer.systems().register_system<&game_world_system::run, game_world_system>("game::world", {});
		layer.components().add<game_component>("game.component");
		layer.channels().add<game_message>();
		ecs::register_component<game_component>(layer.meta());
		data.construct<game_service>();

		auto& context = data.require<gs::module_context>();
		cmd::command_desc ping;
		ping.id = "game.ping";
		ping.summary = "Answers.";
		ping.invoke = [](const cmd::call&) { return cmd::result::success(); };
		context.add_command(std::move(ping));
		context.add_log_sink([](std::string_view, engine::log_level, std::string_view) {});
		g_task = context.run(ds::lane::compute, ds::task_desc{ .name = "game.background" }, [](ds::task_context&) { g_task_ran = true; });
	}
	// game_service stays in the layer's storage: it goes after the layer.
};

gs::setting_int g_module_volume;
gs::game_settings* g_module_settings = nullptr;

class settings_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "settings_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		g_module_settings = &data.require<gs::game_settings>();
		g_module_volume = g_module_settings->declare_int("module_volume", 7);
	}
};

class other_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "other_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage&) override
	{
		layer.descs().register_component_desc<game_desc>("other_desc");
	}
};

bool g_throwing_shut_down = false;

// What the module's storage gives it of the base.
struct probe_result {
	bool commands_visible = true;
	bool tasks_visible = true;
	bool contexts_visible = true;
	bool require_refused = false;
	bool own_layer_visible = false;
	std::optional<std::string> config_value;
	bool own_store_written = false;
	bool base_store_refused = false;
	bool base_erase_refused = false;
};

// Set by the base before the probing module loads.
constexpr const char* PROBE_VARIABLE = "gametest/probe";
const res::tag PROBE_BASE_TAG{ "memory://t/base.txt" };

// The module only reads the configuration.
static_assert(std::is_same_v<decltype(std::declval<const gs::module_context&>().config()), const cfg::config_view&>);
probe_result g_probe;

class probing_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "probing_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		g_probe.commands_visible = data.has_value<cmd::command_registry>();
		g_probe.tasks_visible = data.has_value<ds::task_system>();
		g_probe.contexts_visible = data.has_value<scn::context_manager>();
		cmd::command_desc sneaky;
		sneaky.id = "game.sneaky";
		sneaky.invoke = [](const cmd::call&) { return cmd::result::success(); };
		try {
			m_kept = data.require<cmd::command_registry>().add(std::move(sneaky));
		} catch (const std::logic_error&) {
			g_probe.require_refused = true;
		}
		g_probe.own_layer_visible = data.has_value<scn::scene_layer>() && data.has_value<gs::module_context>();

		g_probe.config_value = data.require<gs::module_context>().config().value(PROBE_VARIABLE);
		auto& resources = data.require<res::resource_system>();
		g_probe.own_store_written = resources.store(res::tag{ gs::module_resource_prefix(name()) + "own.txt" }, test_util::to_bytes("own"));
		try {
			resources.store(PROBE_BASE_TAG, test_util::to_bytes("changed"));
		} catch (const std::logic_error&) {
			g_probe.base_store_refused = true;
		}
		try {
			resources.erase(PROBE_BASE_TAG);
		} catch (const std::logic_error&) {
			g_probe.base_erase_refused = true;
		}
	}

private:
	cmd::registration m_kept;
};

// Continuations of the module's task, with and without an owner; their captures stand for the module's code (#406).
std::weak_ptr<int> g_plain_capture;
std::weak_ptr<int> g_owned_capture;
int g_plain_calls = 0;

class continuing_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "continuing_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		auto task = data.require<gs::module_context>().run(ds::lane::compute, ds::task_desc{ .name = "game.continued" },
			[](ds::task_context&) {});
		auto plain = std::make_shared<int>(0);
		g_plain_capture = plain;
		task.then_main([plain](ds::task_result<void>&) { ++g_plain_calls; });
		auto owned = std::make_shared<int>(0);
		g_owned_capture = owned;
		task.then_main(layer.tasks(), [owned](ds::task_result<void>&) {});
	}
};

class throwing_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "throwing_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage&) override
	{
		layer.descs().register_component_desc<game_desc>("throwing_desc");
		throw std::runtime_error("registration failed");
	}
	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override { g_throwing_shut_down = true; }
};

constexpr const char* GAME_LEVEL = R"({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":["game::move","game::world"],
	 "components":{"g":{"__type":"game_desc","value":2}}}]})";

// A world of the module's layer with a prefab instance: the layer's hot reload manager watches the prefab.
constexpr const char* PREFAB_LEVEL = R"({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":["game::move"],
	 "components":{"g":{"__type":"game_desc","value":1}},
	 "children":{"robot":{"components":{"model_key":"memory://t/rig.prefab.desc"}}}}]})";

constexpr const char* RIG_PREFAB = R"({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000a1","name":"bone"}]})";

// A continuation of the module's task that tries to unload the module it belongs to (#406).
app::modules::module_loader* g_unloader = nullptr;
ds::app_data_storage* g_unload_root = nullptr;
std::string g_unload_refusal;

class self_unloading_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "self_unloading_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		data.require<gs::module_context>()
			.run(ds::lane::compute, ds::task_desc{ .name = "game.self_unload" }, [](ds::task_context&) {})
			.then_main([](ds::task_result<void>&) {
				try {
					g_unloader->unload("self_unloading_game", *g_unload_root);
				} catch (const std::logic_error& e) {
					g_unload_refusal = e.what();
				}
			});
	}
};

// Callbacks of the module with an owner that are still waiting when it unloads: a continuation in the main queue and
// the callback of a resource still loading. Their captures must be gone before the module's source is closed (#406).
std::weak_ptr<int> g_queued_capture;
std::weak_ptr<int> g_loading_capture;
bool g_captures_alive_at_close = true;
const res::tag LOADING_TAG{ "memory://t/loading.txt" };

class observed_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "observed_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		auto queued = std::make_shared<int>(0);
		g_queued_capture = queued;
		data.require<gs::module_context>()
			.run(ds::lane::compute, ds::task_desc{ .name = "game.observed" }, [](ds::task_context&) {})
			.then_main(layer.tasks(), [queued](ds::task_result<void>&) {});
		auto loading = std::make_shared<int>(0);
		g_loading_capture = loading;
		layer.resources().require<res::text_resource>(LOADING_TAG).then(layer.tasks(), [loading](res::text_resource&) {});
	}
};


// A system that starts a task of the module once per set it runs in: the task belongs to that set as well (#494).
gs::module_context* g_set_context = nullptr;
std::map<std::string, ds::task_handle<void>> g_set_tasks;
std::map<std::string, bool> g_set_task_ran;
// With it the task starts a child task of the module from its body.
bool g_spawn_child = false;
std::map<std::string, ds::task_handle<void>> g_set_children;
std::map<std::string, bool> g_set_child_ran;

void game_start_task(entt::view<entt::get_t<game_component>>)
{
	const scn::context_set* set = scn::context_set::current();
	if (!g_set_context || !set || g_set_tasks.contains(set->name())) return;
	const std::string name = set->name();
	g_set_tasks.emplace(name, g_set_context->run(ds::lane::compute, ds::task_desc{ .name = "game.set_task" },
		[name](ds::task_context&) {
			g_set_task_ran[name] = true;
			if (g_spawn_child && g_set_context) {
				g_set_children.emplace(name, g_set_context->run(ds::lane::io, ds::task_desc{ .name = "game.set_child" },
					[name](ds::task_context&) { g_set_child_ran[name] = true; }));
			}
		}));
}

class set_task_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "set_task_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		layer.systems().register_system<&game_start_task>("game::start_task");
		g_set_context = &data.require<gs::module_context>();
	}
	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override { g_set_context = nullptr; }
};

constexpr const char* SET_TASK_LEVEL = R"({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":["game::start_task"]}]})";
}

SNK_DECLARE_MODULE_PREFIXED(observed_test_, observed_game_module)

namespace {

// Notes, when the loader closes it, whether anything the module's callbacks captured is still alive.
class closing_source final : public app::modules::module_source {
public:
	std::string open() override { return {}; }
	const app::modules::module_entry& entry() const override { return m_entry; }
	void close() override { g_captures_alive_at_close = !g_queued_capture.expired() || !g_loading_capture.expired(); }
	std::string describe() const override { return "closing"; }

private:
	app::modules::module_entry m_entry = SNK_MODULE_ENTRY(observed_test_);
};

// A module whose task continuations use its own service, which its shutdown_content destroys (#579): the unload has
// to run those continuations while the service is still there. The flag stands in for the service, so a wrong order
// shows as a failed check, not as a use after free.
bool g_order_service_alive = false;

struct order_service {
	order_service() { g_order_service_alive = true; }
	~order_service()
	{
		g_order_service_alive = false;
		g_teardown.emplace_back("service");
	}
};

void note_continuation(const char* which)
{
	g_teardown.emplace_back(std::string(which) + (g_order_service_alive ? ", service alive" : ", service gone"));
}

// With `reschedule`, its owned continuation starts another task of the module while the unload runs it: that task's
// continuation has to run before the service goes as well.
class shutdown_order_game_module final : public gs::game_module {
public:
	explicit shutdown_order_game_module(bool reschedule = false) : m_reschedule(reschedule) {}

	std::string_view name() const override { return "shutdown_order_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		data.construct<order_service>();
		auto* context = &data.require<gs::module_context>();
		auto task = context->run(ds::lane::compute, ds::task_desc{ .name = "game.order" }, [](ds::task_context&) {});
		task.then_main(layer.tasks(), [context, reschedule = m_reschedule](ds::task_result<void>&) {
			note_continuation("owned continuation");
			if (reschedule) {
				context->run(ds::lane::compute, ds::task_desc{ .name = "game.order.again" }, [](ds::task_context&) {})
					.then_main([](ds::task_result<void>&) { note_continuation("rescheduled continuation"); });
			}
		});
		task.then_main([](ds::task_result<void>&) { note_continuation("plain continuation"); });
	}

	void shutdown_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		if (data.has_value<order_service>()) {
			data.destruct<order_service>();
		}
	}

private:
	bool m_reschedule = false;
};

// Every continuation ran with the service alive, and the service went last.
void check_continuations_ran_before_the_service_went(std::vector<std::string> continuations = { "owned continuation",
	"plain continuation" })
{
	BOOST_TEST_INFO("teardown: " << [] {
		std::string all;
		for (const auto& step : g_teardown) all += "[" + step + "] ";
		return all;
	}());
	BOOST_REQUIRE(g_teardown.size() == continuations.size() + 1);
	BOOST_TEST(g_teardown.back() == "service");
	for (const auto& continuation : continuations) {
		BOOST_TEST_INFO("continuation: " << continuation);
		BOOST_TEST((std::ranges::find(g_teardown, continuation + ", service alive") != g_teardown.end()));
	}
}

// #1542: a module that wraps the material compiler and does not put the old one back before it unloads.
bool g_wrapper_alive = false;
bool g_wrapper_outlived_module = false;
bool g_compiler_module_destroyed = false;
rnd::render_system* g_render = nullptr;

struct leftover_compiler final : rnd::material_compiler_interface
{
	std::shared_ptr<rnd::material_compiler_interface> inner;
	leftover_compiler() { g_wrapper_alive = true; }
	~leftover_compiler() override
	{
		g_wrapper_alive = false;
		g_wrapper_outlived_module = g_compiler_module_destroyed;
	}
	rnd::shader_config compile(const rnd::material_desc& mat, const rnd::material_compile_context& ctx) override
	{
		return inner->compile(mat, ctx);
	}
	rnd::material_params_kind params_kind() const override { return inner->params_kind(); }
};

bool g_module_puts_back = false;

class compiler_game_module final : public gs::game_module {
public:
	~compiler_game_module() override { g_compiler_module_destroyed = true; }
	std::string_view name() const override { return "compiler_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage&) override
	{
		auto wrapper = std::make_shared<leftover_compiler>();
		wrapper->inner = g_render->set_material_compiler(wrapper);
		m_previous = wrapper->inner;
		m_mine = wrapper;
	}
	// What a module should do: put back the one it replaced, while its own is the current one.
	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override
	{
		if (g_module_puts_back && g_render->material_compiler() == m_mine.lock()) {
			g_render->set_material_compiler(m_previous);
		}
	}

private:
	std::shared_ptr<rnd::material_compiler_interface> m_previous;
	std::weak_ptr<rnd::material_compiler_interface> m_mine;
};

// Another wrapper set over the module's, as a game_editor module would.
struct outer_compiler final : rnd::material_compiler_interface
{
	std::shared_ptr<rnd::material_compiler_interface> inner;
	rnd::shader_config compile(const rnd::material_desc& mat, const rnd::material_compile_context& ctx) override
	{
		return inner->compile(mat, ctx);
	}
};

struct game_module_fixture : test_util::module_env {
	game_module_fixture()
	{
		root.attach(test_util::borrowed(tasks));
		g_teardown.clear();
		g_task_ran = false;
		g_task.reset();
		g_throwing_shut_down = false;
		g_probe = {};
	}
};

}

BOOST_FIXTURE_TEST_SUITE(app_game_module_tests, game_module_fixture)

BOOST_AUTO_TEST_CASE(a_game_module_registers_into_its_layer_and_its_worlds_run)
{
	const std::size_t root_size = root.size();
	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_TEST(root.size() == root_size); // its service is in the layer's storage

	auto* layer = contexts().game_layer();
	BOOST_REQUIRE(layer != nullptr);
	BOOST_TEST(layer->descs().is_registered("game_desc"));
	BOOST_TEST(!descs->is_registered("game_desc"));
	BOOST_TEST(!sf.registry().find("game::move"));
	BOOST_TEST(!root.has_value<game_service>());
	BOOST_TEST(layer->channels().contains<game_message>());
	BOOST_TEST(!contexts().channels().contains<game_message>());

	BOOST_REQUIRE(contexts().load_level(put("lv.desc", GAME_LEVEL)));
	pump();
	auto* world = contexts().level_set().find("w0");
	BOOST_REQUIRE(world != nullptr);
	auto view = world->state().view<game_component>();
	BOOST_REQUIRE(view.size() == 1u);
	contexts().update(std::chrono::duration<float>(0.016f));
	BOOST_TEST(view.get<game_component>(view.front()).value == 3);
}

BOOST_AUTO_TEST_CASE(a_game_module_declares_settings_through_its_layer_and_they_go_with_it)
{
	cfg::reset_layers_for_tests();
	const cfg::config_view config;
	BOOST_TEST(!config.has("game/module_volume"));

	loader.load(std::make_unique<settings_game_module>(), root);
	BOOST_REQUIRE(g_module_volume.valid());
	BOOST_TEST(g_module_volume.get() == 7);
	BOOST_TEST(config.has("game/module_volume"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/module_volume", "3"));
	BOOST_TEST(g_module_volume.get() == 3);

	loader.unload("settings_game", root);
	BOOST_TEST(!config.has("game/module_volume"));

	loader.load(std::make_unique<settings_game_module>(), root);
	BOOST_REQUIRE(g_module_volume.valid());
	BOOST_TEST(g_module_volume.get() == 3);
	loader.unload("settings_game", root);
	cfg::reset_layers_for_tests();
}

BOOST_AUTO_TEST_CASE(a_setting_change_reaches_the_worlds_of_the_module_layer_through_the_update_stage)
{
	cfg::reset_layers_for_tests();
	root.construct<gs::setting_delivery>();
	loader.load(std::make_unique<settings_game_module>(), root);
	BOOST_REQUIRE(g_module_volume.valid());
	scn::scene_layer* layer = contexts().game_layer();
	BOOST_REQUIRE(layer != nullptr);
	auto& set = contexts().create_set("settings_watch", layer);
	set.add_systems(set.create_context("w", set.acquire_free_id()), {}, layer->systems());

	std::vector<std::string> heard;
	ecs::connection subscription = layer->subscriptions().subscribe<gs::setting_changed>({}, [&](ecs::bus_context&, const ecs::envelope<gs::setting_changed>& e) {
		heard.push_back(e.payload.name);
	});

	app::frame_stage_registry registry;
	gs::register_scene_frame_stages(registry);
	app::stage_context frame{ root, std::chrono::duration<float>(0.001f) };

	BOOST_TEST(g_module_settings->set(g_module_volume, 3));
	registry.run(frame);
	BOOST_TEST((heard == std::vector<std::string>{ "module_volume" }));
	registry.run(frame);
	BOOST_TEST(heard.size() == 1u);

	subscription.disconnect();
	loader.unload("settings_game", root);
	cfg::reset_layers_for_tests();
}

BOOST_AUTO_TEST_CASE(unloading_leaves_the_root_and_the_base_as_they_were)
{
	const std::size_t root_size = root.size();
	const auto base_components = descs->get_component_type_names();
	const std::size_t base_systems = sf.registry().size();
	const std::size_t base_commands = commands.size();
	const std::size_t base_channels = contexts().channels().size();
	const std::size_t base_sinks = engine::log_sink_count();

	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_REQUIRE(contexts().load_level(put("lv.desc", GAME_LEVEL)));
	pump();
	BOOST_TEST(commands.size() == base_commands + 1u);
	BOOST_TEST(engine::log_sink_count() == base_sinks + 1u);
	BOOST_TEST(contexts().game_layer()->kept_count() == 2u);

	loader.unload("test_game", root);
	BOOST_TEST(root.size() == root_size);
	BOOST_TEST((loader.state("test_game") == app::modules::module_state::unloaded));
	BOOST_TEST(descs->get_component_type_names() == base_components, boost::test_tools::per_element());
	BOOST_TEST(!assembler->has_spawner("game_desc"));
	BOOST_TEST(sf.registry().size() == base_systems);
	BOOST_TEST(commands.size() == base_commands);
	BOOST_TEST(contexts().channels().size() == base_channels);
	BOOST_TEST(engine::log_sink_count() == base_sinks);

	// A fresh, empty game layer is there for the editor; it knows nothing of the module.
	auto* fresh = contexts().game_layer();
	BOOST_REQUIRE(fresh != nullptr);
	BOOST_TEST(!fresh->descs().is_registered("game_desc"));
	BOOST_TEST(contexts().level_set().size() == 0u);
}

BOOST_AUTO_TEST_CASE(the_module_tasks_are_stopped_before_its_layer_goes)
{
	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_REQUIRE(g_task.has_value());
	loader.unload("test_game", root);
	BOOST_TEST(g_task->done());
	BOOST_TEST((g_task->status() == ds::task_status::cancelled));
	BOOST_TEST(!g_task_ran);
}

// Stopping the module's tasks queues their continuations; the unload runs them while the layer is there, so nothing
// of the module's code waits in the main queue for the next frame, after its source is closed.
BOOST_AUTO_TEST_CASE(unloading_runs_and_drops_the_continuations_of_the_module_tasks)
{
	g_plain_calls = 0;
	loader.load(std::make_unique<continuing_game_module>(), root);
	BOOST_REQUIRE(!g_plain_capture.expired());
	BOOST_REQUIRE(!g_owned_capture.expired());
	loader.unload("continuing_game", root);
	BOOST_TEST(g_plain_calls == 1);
	BOOST_TEST(g_plain_capture.expired());
	BOOST_TEST(g_owned_capture.expired());
}

// An editor command or an agent call unloads from inside a main-queue item: the unload runs the continuations of the
// module's tasks only, the base items queued around it keep their turn.
BOOST_AUTO_TEST_CASE(an_unload_from_a_main_queue_item_runs_only_the_module_continuations)
{
	g_plain_calls = 0;
	loader.load(std::make_unique<continuing_game_module>(), root);
	int base_calls = 0;
	int base_calls_at_unload = -1;
	int plain_calls_at_unload = -1;
	tasks.post_main([&] { ++base_calls; });
	tasks.post_main([&] {
		loader.unload("continuing_game", root);
		base_calls_at_unload = base_calls;
		plain_calls_at_unload = g_plain_calls;
	});
	tasks.post_main([&] { ++base_calls; });
	while (tasks.pending_main(ds::main_class::general) > 0) {
		tasks.drain_main();
	}
	BOOST_TEST(base_calls_at_unload == 1);
	BOOST_TEST(plain_calls_at_unload == 1);
	BOOST_TEST(base_calls == 2);
	BOOST_TEST(g_plain_calls == 1); // its entry in the queue did nothing afterwards
	BOOST_TEST(g_plain_capture.expired());
	BOOST_TEST(g_owned_capture.expired());
}

BOOST_AUTO_TEST_CASE(an_unload_from_inside_the_module_callback_is_refused)
{
	g_unloader = &loader;
	g_unload_root = &root;
	g_unload_refusal.clear();
	loader.load(std::make_unique<self_unloading_game_module>(), root);
	tasks.run_one(ds::lane::compute);
	tasks.drain_main();
	BOOST_TEST(g_unload_refusal.find("inside one of the module's callbacks") != std::string::npos);
	BOOST_TEST((loader.state("self_unloading_game") == app::modules::module_state::initialized));
	loader.unload("self_unloading_game", root); // from outside it goes
	BOOST_TEST((loader.state("self_unloading_game") == app::modules::module_state::unloaded));
}

BOOST_AUTO_TEST_CASE(the_module_callbacks_are_gone_before_its_source_closes)
{
	put("loading.txt", "text");
	g_captures_alive_at_close = true;
	loader.load(std::make_unique<closing_source>(), root);
	BOOST_REQUIRE((loader.state("observed_game") == app::modules::module_state::initialized));
	tasks.run_one(ds::lane::compute); // the module's task: its continuation waits in the main queue
	BOOST_REQUIRE(tasks.pending_main(ds::main_class::general) > 0u);
	BOOST_REQUIRE(!g_queued_capture.expired());
	BOOST_REQUIRE(!g_loading_capture.expired()); // the resource is still loading
	loader.unload("observed_game", root);
	BOOST_TEST(!g_captures_alive_at_close);
	pump();
}

BOOST_AUTO_TEST_CASE(unloading_takes_the_worlds_then_the_layer_then_the_module_services)
{
	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_REQUIRE(contexts().load_level(put("lv.desc", GAME_LEVEL)));
	pump();
	g_teardown.clear();

	loader.unload("test_game", root);
	BOOST_TEST(g_teardown == (std::vector<std::string>{ "world", "service" }), boost::test_tools::per_element());
}

// #579: the module's continuations, with an owner and without, run before its shutdown_content destroys the service
// they use; the layer's own drain afterwards finds nothing left.
BOOST_AUTO_TEST_CASE(unloading_runs_the_module_continuations_before_its_content_shuts_down)
{
	loader.load(std::make_unique<shutdown_order_game_module>(), root);
	BOOST_REQUIRE((loader.state("shutdown_order_game") == app::modules::module_state::initialized));
	g_teardown.clear();

	loader.unload("shutdown_order_game", root);
	check_continuations_ran_before_the_service_went();
}

// The same when every module shuts down at once (the editor's exit, with or without Play running).
BOOST_AUTO_TEST_CASE(shutting_all_modules_down_runs_the_module_continuations_before_its_content)
{
	loader.load(std::make_unique<shutdown_order_game_module>(), root);
	BOOST_REQUIRE((loader.state("shutdown_order_game") == app::modules::module_state::initialized));
	g_teardown.clear();

	loader.shutdown_all_services(root);
	check_continuations_ran_before_the_service_went();
}

// A continuation that the unload runs may start another task of the module: that task does not outlive the unload
// either, and its continuation runs before the service goes.
BOOST_AUTO_TEST_CASE(a_task_started_by_a_continuation_during_the_unload_finishes_before_the_module_content)
{
	loader.load(std::make_unique<shutdown_order_game_module>(true), root);
	BOOST_REQUIRE((loader.state("shutdown_order_game") == app::modules::module_state::initialized));
	g_teardown.clear();

	loader.unload("shutdown_order_game", root);
	check_continuations_ran_before_the_service_went({ "owned continuation", "plain continuation",
		"rescheduled continuation" });
}

// Under ASan: unloading must not reach the layer's hot reload manager after the layer's resources are gone.
BOOST_AUTO_TEST_CASE(unloading_a_module_whose_world_has_a_prefab_instance)
{
	put("rig.prefab.desc", RIG_PREFAB);
	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_REQUIRE(contexts().load_level(put("lv.desc", PREFAB_LEVEL)));
	pump();
	auto* world = contexts().level_set().find("w0");
	BOOST_REQUIRE(world != nullptr);
	BOOST_TEST(!world->state().view<scn::prefab_instance>().empty());

	loader.unload("test_game", root);
	BOOST_TEST(contexts().level_set().size() == 0u);
	BOOST_TEST(!contexts().game_layer()->descs().is_registered("game_desc"));
}

BOOST_AUTO_TEST_CASE(the_game_layer_moves_to_the_module_only_after_it_registered)
{
	auto* empty = contexts().game_layer();
	loader.load(std::make_unique<test_game_module>(), root);
	BOOST_TEST(contexts().game_layer() != empty);
	BOOST_TEST(contexts().game_layer()->descs().is_registered("game_desc"));

	// A module that fails to register never becomes the game layer.
	loader.unload("test_game", root);
	auto* fresh = contexts().game_layer();
	BOOST_CHECK_THROW(loader.load(std::make_unique<throwing_game_module>(), root), std::runtime_error);
	BOOST_TEST(contexts().game_layer() == fresh);
}

BOOST_AUTO_TEST_CASE(the_module_loads_again_after_unloading)
{
	for (int round = 0; round < 2; ++round) {
		BOOST_TEST_CONTEXT("round " << round) {
			loader.load(std::make_unique<test_game_module>(), root);
			BOOST_TEST(contexts().game_layer()->descs().is_registered("game_desc"));
			BOOST_TEST((contexts().game_layer()->components().find("game.component") == entt::type_hash<game_component>::value()));
			loader.unload("test_game", root);
		}
	}
}

BOOST_AUTO_TEST_CASE(a_second_game_module_is_refused)
{
	loader.load(std::make_unique<test_game_module>(), root);
	auto* first = contexts().game_layer();

	BOOST_CHECK_THROW(loader.load(std::make_unique<other_game_module>(), root), std::logic_error);
	BOOST_TEST(!loader.state("other_game").has_value());
	BOOST_TEST(contexts().game_layer() == first); // the first module's layer is untouched
	BOOST_TEST(first->descs().is_registered("game_desc"));

	loader.unload("test_game", root);
	loader.load(std::make_unique<other_game_module>(), root);
	BOOST_TEST(contexts().game_layer()->descs().is_registered("other_desc"));
	loader.unload("other_game", root);
}

BOOST_AUTO_TEST_CASE(a_module_whose_registration_throws_is_shut_down_and_its_layer_dropped)
{
	const std::size_t root_size = root.size();
	BOOST_CHECK_THROW(loader.load(std::make_unique<throwing_game_module>(), root), std::runtime_error);
	BOOST_TEST(g_throwing_shut_down);
	BOOST_TEST(!loader.state("throwing_game").has_value());
	BOOST_TEST(root.size() == root_size);
	BOOST_REQUIRE(contexts().game_layer() != nullptr);
	BOOST_TEST(!contexts().game_layer()->descs().is_registered("throwing_desc"));

	loader.load(std::make_unique<test_game_module>(), root); // the factory is free again
	loader.unload("test_game", root);
}

// The base sets are built from the base registries alone, and the module's sets go with its layer: no plan refers
// to the module, so unloading it needs no rebuild_all_plans.
BOOST_AUTO_TEST_CASE(base_sets_keep_running_without_a_plan_rebuild)
{
	sf.register_system<&base_tick>("base::tick", { .run_in_edit = true });
	contexts().create_set("base");
	auto& world = contexts().create_context("base", "bw", scn::context_kind::runtime, { "base::tick" });
	const auto entity = world.state().create();
	world.state().emplace<base_component>(entity);

	contexts().update(std::chrono::duration<float>(0.016f));
	const int before = world.state().get<base_component>(entity).ticks;
	BOOST_REQUIRE(before > 0);

	loader.load(std::make_unique<test_game_module>(), root);
	loader.unload("test_game", root);
	contexts().update(std::chrono::duration<float>(0.016f));
	BOOST_TEST(world.state().get<base_component>(entity).ticks > before);
}

BOOST_AUTO_TEST_CASE(a_module_cannot_reach_the_base_registries_directly)
{
	const std::size_t base_commands = commands.size();
	cfg::variable<int> probe{ PROBE_VARIABLE, 7 };
	BOOST_REQUIRE(rs->store(PROBE_BASE_TAG, test_util::to_bytes("base")));
	loader.load(std::make_unique<probing_game_module>(), root);
	BOOST_TEST(g_probe.config_value.value_or("") == "7");
	BOOST_TEST(g_probe.own_store_written);
	BOOST_TEST(g_probe.base_store_refused);
	BOOST_TEST(g_probe.base_erase_refused);
	BOOST_TEST(rs->exists(PROBE_BASE_TAG));
	BOOST_TEST(!g_probe.commands_visible);
	BOOST_TEST(!g_probe.tasks_visible);
	BOOST_TEST(!g_probe.contexts_visible);
	BOOST_TEST(g_probe.require_refused);
	BOOST_TEST(g_probe.own_layer_visible);
	BOOST_TEST(commands.size() == base_commands);
	loader.unload("probing_game", root);
}

BOOST_AUTO_TEST_CASE(a_layered_module_needs_a_layer_factory)
{
	root.destruct<app::modules::module_layer_factory>();
	BOOST_CHECK_THROW(loader.load(std::make_unique<test_game_module>(), root), std::logic_error);
	BOOST_TEST(!loader.state("test_game").has_value());
}

BOOST_AUTO_TEST_CASE(a_task_started_by_a_system_of_a_set_stops_with_that_set_and_not_with_another)
{
	g_set_tasks.clear();
	g_set_task_ran.clear();
	loader.load(std::make_unique<set_task_game_module>(), root);
	auto* layer = contexts().game_layer();
	BOOST_REQUIRE(layer != nullptr);
	BOOST_REQUIRE(contexts().load_level(put("lv.desc", SET_TASK_LEVEL)));
	pump();
	auto& side = contexts().create_set("side", layer);
	side.add_systems(side.create_context("s0", side.acquire_free_id()), { "game::start_task" }, layer->systems());

	contexts().update(std::chrono::duration<float>(0.016f));
	BOOST_REQUIRE(g_set_tasks.size() == 2u);
	const std::string level_name{ contexts().level_set().name() };
	const auto level_task = g_set_tasks.at(level_name);
	const auto side_task = g_set_tasks.at("side");

	contexts().destroy_set("side");
	BOOST_TEST((side_task.status() == ds::task_status::cancelled));
	BOOST_TEST(!level_task.done());

	pump();
	BOOST_TEST(g_set_task_ran[level_name]);
	BOOST_TEST(!g_set_task_ran["side"]);
	BOOST_TEST((level_task.status() == ds::task_status::ready));

	loader.unload("set_task_game", root);
	g_set_tasks.clear();
}

BOOST_AUTO_TEST_CASE(a_task_started_from_a_task_of_a_set_stops_with_that_set)
{
	g_set_tasks.clear();
	g_set_task_ran.clear();
	g_set_children.clear();
	g_set_child_ran.clear();
	g_spawn_child = true;
	loader.load(std::make_unique<set_task_game_module>(), root);
	auto* layer = contexts().game_layer();
	BOOST_REQUIRE(layer != nullptr);
	BOOST_REQUIRE(contexts().load_level(put("lv.desc", SET_TASK_LEVEL)));
	pump();
	auto& side = contexts().create_set("side", layer);
	side.add_systems(side.create_context("s0", side.acquire_free_id()), { "game::start_task" }, layer->systems());

	contexts().update(std::chrono::duration<float>(0.016f));
	BOOST_REQUIRE(g_set_tasks.size() == 2u);
	while (tasks.run_one(ds::lane::compute)) {}
	BOOST_REQUIRE(g_set_children.size() == 2u);
	const std::string level_name{ contexts().level_set().name() };
	const auto level_child = g_set_children.at(level_name);
	const auto side_child = g_set_children.at("side");

	contexts().destroy_set("side");
	BOOST_TEST((side_child.status() == ds::task_status::cancelled));
	BOOST_TEST(!level_child.done());

	pump();
	BOOST_TEST(g_set_child_ran[level_name]);
	BOOST_TEST(!g_set_child_ran["side"]);

	g_spawn_child = false;
	loader.unload("set_task_game", root);
	g_set_tasks.clear();
	g_set_children.clear();
}

BOOST_AUTO_TEST_CASE(a_material_compiler_the_module_left_set_is_replaced_by_the_one_from_before_it_loaded)
{
	auto& render = root.construct<rnd::render_system>(std::make_unique<rnd::driver::null::driver>(), *descs, *rs);
	render.set_material_compiler(rnd::make_default_material_compiler());
	const auto engine = render.material_compiler();
	g_render = &render;
	g_wrapper_outlived_module = false;
	g_compiler_module_destroyed = false;
	g_module_puts_back = false;

	loader.load(std::make_unique<compiler_game_module>(), root);
	BOOST_REQUIRE(g_wrapper_alive);
	BOOST_TEST(render.material_compiler() != engine);

	loader.unload("compiler_game", root);
	BOOST_TEST((render.material_compiler() == engine));
	BOOST_TEST(!g_wrapper_alive);
	BOOST_TEST(!g_wrapper_outlived_module);
	g_render = nullptr;
}

BOOST_AUTO_TEST_CASE(a_wrapper_over_the_module_compiler_is_dropped_with_it_at_unload)
{
	auto& render = root.construct<rnd::render_system>(std::make_unique<rnd::driver::null::driver>(), *descs, *rs);
	render.set_material_compiler(rnd::make_default_material_compiler());
	const auto engine = render.material_compiler();
	g_render = &render;
	g_wrapper_outlived_module = false;
	g_compiler_module_destroyed = false;
	g_module_puts_back = false;

	loader.load(std::make_unique<compiler_game_module>(), root);
	{
		auto outer = std::make_shared<outer_compiler>();
		outer->inner = render.set_material_compiler(outer);
	}
	BOOST_REQUIRE(g_wrapper_alive);

	// The module's code must not run after it is gone, even if the wrapper over it goes too.
	loader.unload("compiler_game", root);
	BOOST_TEST((render.material_compiler() == engine));
	BOOST_TEST(!g_wrapper_alive);
	BOOST_TEST(!g_wrapper_outlived_module);
	g_render = nullptr;
}

BOOST_AUTO_TEST_CASE(a_module_that_puts_its_compiler_back_leaves_nothing_to_restore)
{
	auto& render = root.construct<rnd::render_system>(std::make_unique<rnd::driver::null::driver>(), *descs, *rs);
	render.set_material_compiler(rnd::make_default_material_compiler());
	const auto engine = render.material_compiler();
	g_render = &render;
	g_wrapper_outlived_module = false;
	g_compiler_module_destroyed = false;
	g_module_puts_back = true;

	loader.load(std::make_unique<compiler_game_module>(), root);
	const std::uint64_t loaded = render.material_params().generation;
	loader.unload("compiler_game", root);
	BOOST_TEST((render.material_compiler() == engine));
	// Only the module's own set: the layer found nothing to put back.
	BOOST_TEST(render.material_params().generation == loaded + 1u);
	BOOST_TEST(!g_wrapper_alive);
	g_module_puts_back = false;
	g_render = nullptr;
}

BOOST_AUTO_TEST_SUITE_END()
