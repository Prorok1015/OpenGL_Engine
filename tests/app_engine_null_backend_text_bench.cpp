#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <memory_resource>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What texts cost a frame (US-68-J #1659, EPIC-68 section 4.11): the extract stage, the render stage on the null backend and
// the number of draws, with 10 000 glyphs in view at rest and with a tenth of the texts new every frame, and with 1000 cards of
// a name and a text of three lines. The font and its rasterizer are the tests' own: FreeType is not measured. The layout of a
// UI is UiGridBench's (#1637). Report-only, without a limit until one is chosen by the first numbers; the JSON is named by
// SNK_BENCH_JSON (default bench_text.json).

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;
using bench_clock = std::chrono::steady_clock;

constexpr int k_texts = 250;
constexpr int k_glyphs_per_text = 40;
constexpr std::size_t k_glyphs = std::size_t{ k_texts } * k_glyphs_per_text;
constexpr int k_changed_a_frame = k_texts / 10;
constexpr int k_cards = 1000;
constexpr int k_name_glyphs = 12;
// Two words fit a line of the card, a third does not.
constexpr int k_card_words = 6;
constexpr int k_word_glyphs = 10;
constexpr std::uint32_t k_card_lines = 3;
constexpr std::size_t k_card_glyphs = std::size_t{ k_cards } * (k_name_glyphs + k_card_words * k_word_glyphs);
constexpr int k_warm_up_frames = 30;
constexpr int k_measured_frames = 300;
constexpr float k_text_size = 10.f;
constexpr glm::ivec2 k_view{ 1920, 1080 };

const res::tag k_font{ "memory://text_bench/a.tfont" };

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

double milliseconds(bench_clock::duration took)
{
	return std::chrono::duration<double, std::milli>(took).count();
}

double percentile(std::vector<double> values, double part)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	const auto rank = static_cast<std::size_t>(std::ceil(part * static_cast<double>(values.size())));
	return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
}

class square_rasterizer final : public rnd::glyph_rasterizer_interface
{
public:
	batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
		std::stop_token) const override
	{
		batch_result result;
		for (const rnd::glyph_request& request : requests) {
			rnd::glyph_raster raster;
			raster.request = request;
			raster.size = { 8, 8 };
			raster.pixels.assign(64, std::uint8_t{ 255 });
			result.rasters.push_back(std::move(raster));
		}
		return result;
	}
};

// `length` letters that differ for every `number` up to 26^length.
std::string letters(std::uint64_t number, int length)
{
	std::string out(static_cast<std::size_t>(length), 'A');
	for (char& letter : out) {
		letter = static_cast<char>('A' + number % 26);
		number /= 26;
	}
	return out;
}

struct text_times
{
	std::vector<double> extract;
	std::vector<double> render;
	// Of the last frame.
	std::size_t texts = 0;
	std::size_t glyphs = 0;
	std::size_t draws = 0;
	std::uint32_t most_lines = 0;
};

struct text_bench_fixture : test_util::null_engine_fixture
{
	text_bench_fixture() : null_engine_fixture(false)
	{
		storage.require<res::resource_system>().registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		storage.require<rnd::text_services>().set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) { done(work(std::stop_token{})); });
		std::string font = "glyph 32 300\n";
		for (int letter = 'A'; letter <= 'Z'; ++letter) font += std::format("glyph {} 600\n", letter);
		memory_files->files[k_font] = test_util::to_bytes(font);

		world = &storage.require<scn::context_manager>().create_context("level", "text", scn::context_kind::runtime);
		auto& reg = world->state();
		const entt::entity eye = reg.create();
		reg.emplace<scn::world_transform>(eye);
		auto& camera = reg.emplace<scn::camera_component>(eye);
		camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_view } };
		camera.projection = scn::camera_projection::ortho;
		// A unit is a pixel.
		camera.ortho_size = static_cast<float>(k_view.y);
	}

	~text_bench_fixture()
	{
		storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	entt::entity spawn(std::string value, const glm::vec2& at, const glm::vec2& box = {})
	{
		auto& reg = world->state();
		const entt::entity e = reg.create();
		scn::text_component text;
		text.text = std::move(value);
		text.font = k_font;
		text.size = k_text_size;
		text.box = box;
		reg.emplace<scn::text_component>(e, std::move(text));
		const glm::vec3 place{ at.x - 0.5f * k_view.x, 0.5f * k_view.y - at.y, -5.f };
		reg.emplace<scn::world_transform>(e, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, place) });
		return e;
	}

	// `prepare` runs before the extract stage of each frame, untimed.
	text_times run(int warm_up, int measured_frames, const std::function<void(int)>& prepare)
	{
		text_times out;
		int frame = 0;
		bench_clock::time_point start;
		auto& stages = storage.require<app::frame_stage_registry>();
		const auto begin = [&](app::stage_context&) { start = bench_clock::now(); };
		const auto end = [&](std::vector<double>& times) {
			const double took = milliseconds(bench_clock::now() - start);
			if (frame >= warm_up) times.push_back(took);
		};
		stages.add_stage("text_bench_extract", app::builtin_stage::extract, app::stage_side::before, [&](app::stage_context& context) {
			prepare(frame);
			begin(context);
		});
		stages.add_stage("text_bench_extracted", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
			end(out.extract);
			count(out);
		});
		stages.add_stage("text_bench_render", app::builtin_stage::render, app::stage_side::before, begin);
		stages.add_stage("text_bench_rendered", app::builtin_stage::render, app::stage_side::after, [&](app::stage_context&) {
			end(out.render);
			++frame;
		});
		BOOST_TEST(run_frames(warm_up + measured_frames) == warm_up + measured_frames);
		for (const char* name : { "text_bench_extract", "text_bench_extracted", "text_bench_render", "text_bench_rendered" }) {
			stages.remove_stage(name);
		}
		return out;
	}

	void count(text_times& out)
	{
		const auto& data = storage.require<rnd::frame_context>().data;
		const auto& frame = data.require<rnd::text_frame>();
		out.texts = frame.runs.size();
		out.glyphs = frame.glyphs.size();
		out.most_lines = 0;
		for (const rnd::text_run& run : frame.runs) out.most_lines = std::max(out.most_lines, run.lines);
		out.draws = 0;
		for (const rnd::render_packet_t& packet : data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			out.draws += static_cast<std::size_t>(std::ranges::count(packet.transparent_draws, rnd::frame_stream_geometry, &rnd::draw_call_t::geometry));
		}
	}

	scn::world_context* world = nullptr;
};

struct text_report
{
	text_times rest;
	text_times changed;
	text_times cards;
};

text_report measure(int warm_up, int measured_frames)
{
	text_report out;
	{
		text_bench_fixture bench;
		std::vector<entt::entity> texts;
		for (int i = 0; i < k_texts; ++i) {
			texts.push_back(bench.spawn(letters(static_cast<std::uint64_t>(i), k_glyphs_per_text),
				{ static_cast<float>(i % 7) * 260.f, static_cast<float>(i / 7) * 20.f }));
		}
		out.rest = bench.run(warm_up, measured_frames, [](int) {});
		std::uint64_t made = k_texts;
		out.changed = bench.run(warm_up, measured_frames, [&](int frame) {
			auto& reg = bench.world->state();
			for (int i = 0; i < k_changed_a_frame; ++i) {
				const auto index = static_cast<std::size_t>((frame * k_changed_a_frame + i) % k_texts);
				reg.get<scn::text_component>(texts[index]).text = letters(made++, k_glyphs_per_text);
			}
		});
	}
	{
		text_bench_fixture bench;
		for (int i = 0; i < k_cards; ++i) {
			const glm::vec2 at{ static_cast<float>(i % 40) * 48.f, static_cast<float>(i / 40) * 43.f };
			const auto number = static_cast<std::uint64_t>(i);
			bench.spawn(letters(number, k_name_glyphs), at);
			std::string text;
			for (int word = 0; word < k_card_words; ++word) {
				if (word != 0) text += ' ';
				text += letters(number * k_card_words + static_cast<std::uint64_t>(word), k_word_glyphs);
			}
			bench.spawn(std::move(text), at + glm::vec2{ 0.f, 12.f }, { 150.f, 0.f });
		}
		out.cards = bench.run(warm_up, measured_frames, [](int) {});
	}
	return out;
}

void check_scenes(const text_report& report)
{
	for (const text_times* times : { &report.rest, &report.changed }) {
		BOOST_TEST(times->texts == static_cast<std::size_t>(k_texts));
		BOOST_TEST(times->glyphs == k_glyphs);
		BOOST_TEST(times->draws == static_cast<std::size_t>(k_texts));
	}
	// A text is one draw, whatever its lines, while its glyphs are on one page of the atlas.
	BOOST_TEST(report.cards.texts == 2u * k_cards);
	BOOST_TEST(report.cards.glyphs == k_card_glyphs);
	BOOST_TEST(report.cards.most_lines == k_card_lines);
	BOOST_TEST(report.cards.draws == 2u * k_cards);
}

json::object json_of(const text_times& times)
{
	return json::object{
		{ "frames", times.extract.size() },
		{ "texts", times.texts },
		{ "glyphs", times.glyphs },
		{ "draws", times.draws },
		{ "extract_ms_p50", percentile(times.extract, 0.5) },
		{ "extract_ms_p95", percentile(times.extract, 0.95) },
		{ "extract_ms_max", percentile(times.extract, 1.0) },
		{ "render_ms_p50", percentile(times.render, 0.5) },
		{ "render_ms_p95", percentile(times.render, 0.95) },
	};
}

}

BOOST_AUTO_TEST_SUITE(TextBench)

// In every run, a few frames: the scenes of the benchmark draw what it says.
BOOST_AUTO_TEST_CASE(TheScenesOfTheBenchmark)
{
	check_scenes(measure(20, 2));
}

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(TenThousandGlyphs_AndAThousandCards, * tt::disabled())
{
	const text_report report = measure(k_warm_up_frames, k_measured_frames);
	check_scenes(report);

	const auto say = [](std::string_view name, const text_times& times) {
		egLOG_INFO("bench", "text, {}: {} glyphs, {} draws, extract ms p50 {:.4f}, p95 {:.4f}, render ms p50 {:.4f}", name, times.glyphs,
			times.draws, percentile(times.extract, 0.5), percentile(times.extract, 0.95), percentile(times.render, 0.5));
	};
	say("at rest", report.rest);
	say("a tenth new a frame", report.changed);
	say("cards", report.cards);

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_text.json" } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(json::object{
		{ "benchmark", "text" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "changed_a_frame", k_changed_a_frame },
		{ "card_count", k_cards },
		{ "card_lines", 1 + k_card_lines },
		{ "rest", json_of(report.rest) },
		{ "changed", json_of(report.changed) },
		{ "cards", json_of(report.cards) },
	}) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
}

BOOST_AUTO_TEST_SUITE_END()
