#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>

#include "card_pictures.h"
#include "ui_sandbox_scene.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_metrics_command.h>
#include <snk/application/app_module_layer.h>
#include <snk/application/app_loop_service_interface.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/application/application.h>
#include <snk/command/cmd_registry.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/game/gs_game_module.h>
#include <snk/platform/plt_hardware.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_memory.h>
#include <snk/resource/res_system.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What a collection of 1, 100 and 1000 cards costs (#48, budgets of the acceptance): the sandbox's level with 12 shared pictures and
// the one with a 512 x 512 picture for every card, in whole engine frames on the null backend, by the answers of metrics.get.
//   - CardsBench/OnePictureForEveryCard (every CI run): the cards in view have their own pictures and the null driver counts them.
//   - CardsBench/OneHundredAndThousandCards (disabled, by name in an optimized build): the report, SNK_BENCH_JSON (default
//     bench_cards.json). No limits: the owner chooses them by these numbers. No GPU and no driver time is in them.

namespace
{
	namespace tt = boost::unit_test;
	namespace json = boost::json;
	using bench_clock = std::chrono::steady_clock;

	constexpr glm::ivec2 k_window{ 1920, 1080 };
	// The step of a row of the level's grid: item_size.y + spacing.y.
	constexpr float k_row = 204.f;
	constexpr int k_settle = 60;
	constexpr std::size_t k_windows = 4;
	// Many times what the longest run takes, also under a sanitizer.
	constexpr std::chrono::seconds k_run_limit{ 60 };

	class cards_module final : public gs::game_module
	{
	public:
		std::string_view name() const override { return "cards_game"; }
		std::vector<std::string_view> depends_on() const override { return {}; }

	protected:
		void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
		{
			sandbox::register_card_pictures_system(layer.systems(), data.require<gs::module_context>());
		}
	};

	double number(const json::object& from, std::string_view section, std::string_view field)
	{
		return from.at(section).as_object().at(field).to_number<double>();
	}

	struct cards_fixture : test_util::ui_scene_input_fixture
	{
		cards_fixture(int count, bool own_pictures) : ui_scene_input_fixture(test_util::fixture_window::null, true)
		{
			fnt::register_font_support(storage.require<res::resource_system>(), storage.require<desc::desc_system>());
			storage.require<rnd::text_services>().set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(),
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
			auto& metrics = storage.require<ds::frame_metrics>();
			metrics.memory().set_process_probe([]() -> std::optional<ds::process_memory> {
				const auto use = platform::process_memory();
				if (!use) return std::nullopt;
				return ds::process_memory{ use->bytes, use->resident ? ds::process_memory_kind::resident : ds::process_memory_kind::committed };
			});
			resource_rows = metrics.memory().add("resource", [this](ds::memory_rows& rows) {
				res::report_memory(storage.require<res::resource_system>(), sizes, rows);
			});
			command = app::register_metrics_command(storage.require<cmd::command_registry>(), metrics, tasks, nullptr);

			if (!storage.has_value<ds::task_system>()) {
				storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
			}
			storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(storage.require<scn::context_manager>(), &tasks);
			loader.load(std::make_unique<cards_module>(), storage);

			level_path = own_pictures ? "levels/ui_scene_own_pictures.desc" : "levels/ui_scene.desc";
			std::ifstream file(std::filesystem::path{ SNK_TEST_PROJECT_DIR } / "res" / level_path, std::ios::binary);
			std::string text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
			constexpr std::string_view k_count = R"("count" : 1000)";
			const std::size_t at = text.find(k_count);
			BOOST_REQUIRE_MESSAGE(at != std::string::npos, "the grid of " << level_path << " has no 1000 cards");
			text.replace(at, k_count.size(), std::format(R"("count" : {})", count));
			BOOST_REQUIRE(storage.require<res::resource_system>().store(res::tag::make(level_path), test_util::to_bytes(text)));

			open(k_window, 1.f);
			frames(k_settle);
		}

		~cards_fixture()
		{
			loader.shutdown_all_services(storage);
			storage.require<rnd::text_services>().set_glyph_rasterizer(nullptr, {});
			fnt::unregister_font_support(storage.require<res::resource_system>());
		}

		rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }
		std::size_t live_cards() { return state_of("hud").view<const scn::ui_item>().size(); }

		json::object metrics_now()
		{
			const cmd::result answer = storage.require<cmd::command_registry>().invoke("metrics.get", json::object{});
			BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
			return answer.value.as_object();
		}

		// Frames until `done`, asked after each one, says so; `before` runs ahead of the update of each.
		// Fails when that has not come in k_run_limit: `what` it waited for.
		void run_until(std::string_view what, const std::function<bool()>& done, const std::function<void()>& before = {})
		{
			const auto start = bench_clock::now();
			std::size_t run = 0;
			bool late = false;
			auto& stages = storage.require<app::frame_stage_registry>();
			stages.add_stage("cards_before", app::builtin_stage::update, app::stage_side::before, [&](app::stage_context&) {
				storage.require<ds::frame_metrics>().watch();
				if (before) before();
			});
			stages.add_stage("cards_after", app::builtin_stage::present, app::stage_side::after, [&](app::stage_context& frame) {
				++run;
				late = bench_clock::now() - start > k_run_limit;
				if (late || done()) frame.storage.require<app::app_loop_service_interface>().request_stop();
			});
			app::application application;
			BOOST_TEST(application.run(storage) == 0);
			stages.remove_stage("cards_before");
			stages.remove_stage("cards_after");
			BOOST_REQUIRE_MESSAGE(!late, "waited " << k_run_limit.count() << " s and " << run << " frames for " << what);
		}

		// The averages of k_windows windows of the metrics and the worst frame of them; the first window is left out, the start
		// of the run is in it.
		json::object measure(const std::function<void()>& before = {})
		{
			std::vector<json::object> answers;
			const ds::metrics_window* const window_now = storage.require<ds::frame_metrics>().window();
			std::optional<std::pair<std::uint32_t, float>> last;
			if (window_now) last = { window_now->frames, window_now->frame_ms };
			run_until("the windows of the frame metrics", [&] {
				const ds::metrics_window* shown = storage.require<ds::frame_metrics>().window();
				if (!shown || last == std::pair{ shown->frames, shown->frame_ms }) return false;
				last = { shown->frames, shown->frame_ms };
				answers.push_back(metrics_now());
				return answers.size() > k_windows;
			}, before);
			answers.erase(answers.begin());

			double frame_count = 0.0;
			double ms = 0.0;
			double worst = 0.0;
			double draws = 0.0;
			double triangles = 0.0;
			for (const json::object& answer : answers) {
				const double shown = number(answer, "frame", "frames");
				frame_count += shown;
				ms += (number(answer, "frame", "ms") - number(answer, "frame", "wait_ms")) * shown;
				worst = std::max(worst, number(answer, "frame", "worst_ms"));
				draws += number(answer, "draws", "calls") * shown;
				triangles += number(answer, "draws", "triangles") * shown;
			}
			return json::object{ { "frames", frame_count }, { "ms", ms / frame_count }, { "worst_ms", worst },
				{ "draws", draws / frame_count }, { "triangles", triangles / frame_count }, { "cpu", answers.back().at("cpu") } };
		}

		json::object memory_now()
		{
			// The owners are asked once a second: past that, the numbers are of what is there now.
			const auto start = bench_clock::now();
			run_until("a new memory report", [&] { return bench_clock::now() - start > std::chrono::milliseconds{ 1200 }; });
			const json::object answer = metrics_now();
			return json::object{ { "memory", answer.at("memory") }, { "video_memory", answer.at("video_memory") } };
		}

		scn::ui_scroll& scroll() { return state_of("hud").get<scn::ui_scroll>(hud_node("cards")); }

		// Once through the whole list, a row a frame: every picture is asked for the first time.
		json::object first_pass()
		{
			std::vector<double> times;
			bench_clock::time_point last = bench_clock::now();
			run_until("the end of the list", [&] {
				const auto now = bench_clock::now();
				times.push_back(std::chrono::duration<double, std::milli>(now - last).count());
				last = now;
				return scroll().offset >= scroll().max;
			}, [&] { scroll().offset += k_row; });
			// The start of the run is in the first one.
			if (times.size() > 1) times.erase(times.begin());
			double sum = 0.0;
			for (const double time : times) sum += time;
			return json::object{ { "frames", times.size() }, { "ms", sum / static_cast<double>(times.size()) }, { "worst_ms", std::ranges::max(times) } };
		}

		// To and fro, a row a frame.
		json::object scrolling()
		{
			float step = -k_row;
			return measure([&] {
				scn::ui_scroll& list = scroll();
				if (list.offset <= 0.f) step = k_row;
				if (list.offset >= list.max) step = -k_row;
				list.offset += step;
			});
		}

		std::uint64_t picture_bytes()
		{
			auto& hud = state_of("hud");
			const entt::entity card = hud.view<const scn::ui_item>().front();
			const res::tag& shown = hud.get<scn::ui_image>(scn::find_node(hud, card, "art")).texture;
			return rnd::texture_bytes(textures().info(textures().id_of(shown)));
		}

		res::resource_sizes sizes;
		ds::memory_registration resource_rows;
		cmd::registration command;
		app::modules::module_loader loader;
	};

	std::string env_value(const char* name)
	{
#ifdef _MSC_VER
		char* buffer = nullptr;
		std::size_t length = 0;
		if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) return {};
		std::string value(buffer);
		std::free(buffer);
		return value;
#else
		const char* value = std::getenv(name);
		return value ? std::string(value) : std::string();
#endif
	}

	std::uint64_t video_bytes_of(const json::object& shown, std::string_view what)
	{
		for (const json::value& row : shown.at("video_memory").as_object().at("rows").as_array()) {
			if (row.as_object().at("what").as_string() == what) return row.as_object().at("bytes").to_number<std::uint64_t>();
		}
		return 0;
	}
}

BOOST_AUTO_TEST_SUITE(CardsBench)

BOOST_AUTO_TEST_CASE(OnePictureForEveryCard)
{
	cards_fixture fx(12, true);
	const std::size_t cards = fx.live_cards();
	BOOST_TEST(cards == 12u);
	constexpr auto k_side = static_cast<std::uint64_t>(sandbox::k_card_picture_side);
	BOOST_TEST(fx.picture_bytes() == k_side * k_side * 4u);
	const json::object held = fx.memory_now();
	BOOST_TEST(video_bytes_of(held, "runtime images") == cards * fx.picture_bytes());

	std::set<std::string> shown;
	auto& hud = fx.state_of("hud");
	for (const auto [card, item] : hud.view<const scn::ui_item>().each()) {
		const res::tag& picture = hud.get<scn::ui_image>(scn::find_node(hud, card, "art")).texture;
		BOOST_TEST(fx.textures().is_ready(fx.textures().id_of(picture)));
		shown.insert(std::string{ picture.view() });
	}
	BOOST_TEST(shown.size() == cards);
	BOOST_TEST((sandbox::card_picture(0) != sandbox::card_picture(1)));
}

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(OneHundredAndThousandCards, * tt::disabled())
{
	json::array sets;
	for (const bool own_pictures : { false, true }) {
		for (const int count : { 1, 100, 1000 }) {
			cards_fixture fx(count, own_pictures);
			json::object set{ { "cards", count }, { "own_pictures", own_pictures }, { "live_cards", fx.live_cards() },
				{ "picture_bytes", fx.picture_bytes() } };
			set["rest"] = fx.measure();
			set["memory_at_start"] = fx.memory_now();
			set["first_pass"] = fx.first_pass();
			set["memory_after_pass"] = fx.memory_now();
			set["scroll"] = fx.scrolling();
			BOOST_TEST(number(set, "rest", "draws") > 0.0);
			sets.push_back(std::move(set));
		}
	}
	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_cards.json" } : path_env;
	const json::object report{
		{ "benchmark", "cards" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "picture_side", sandbox::k_card_picture_side },
		{ "sets", std::move(sets) },
	};
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(report) << '\n';
	BOOST_TEST(out.good());
}

BOOST_AUTO_TEST_SUITE_END()
