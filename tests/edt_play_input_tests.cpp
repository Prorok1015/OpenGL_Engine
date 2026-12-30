#include <boost/test/unit_test.hpp>
#include "edt_play_input.h"
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_input_stack.h>
#include <boost/json/parse.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// #2252: the steps of play.input as frames of input, played into the set "play" alone and let go when anything takes over.

namespace {

constexpr auto k_left = static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT);

struct input_fixture
{
	std::vector<edt::play_input_frame> frames_of(std::string_view steps, std::string* why = nullptr)
	{
		std::vector<edt::play_input_frame> out;
		const std::string refusal = edt::parse_play_input(boost::json::parse(steps).as_array(), { 100.f, 50.f }, out);
		if (why) *why = refusal;
		else BOOST_REQUIRE_EQUAL(refusal, "");
		return out;
	}

	std::shared_ptr<edt::play_input::outcome> start(std::string_view steps)
	{
		return input.start(frames_of(steps), { 100.f, 50.f }, "agent");
	}

	inp::input_router router{ std::make_shared<inp::ecs_input_manager>() };
	std::optional<std::string> world = "main";
	bool person = false;
	std::chrono::steady_clock::time_point now{};
	edt::play_input input{ { .router = router,
		.target = [this] { return world; },
		.picture = [] { return std::optional{ glm::ivec2{ 200, 100 } }; },
		.person_acted = [this] { return std::exchange(person, false); },
		.now = [this] { return now; } } };
};

}

BOOST_FIXTURE_TEST_SUITE(EdtPlayInput, input_fixture)

BOOST_AUTO_TEST_CASE(AClickIsThePointerThereThenDownThenUp)
{
	const auto frames = frames_of(R"([{"type":"click","x":10,"y":20}])");

	BOOST_REQUIRE_EQUAL(frames.size(), 3u);
	BOOST_TEST(!frames[0].mouse[k_left]);
	BOOST_TEST(frames[1].mouse[k_left]);
	BOOST_TEST(!frames[2].mouse[k_left]);
	BOOST_TEST(frames[1].at.x == 10.f);
}

BOOST_AUTO_TEST_CASE(ADragHoldsTheButtonAllTheWay)
{
	const auto frames = frames_of(R"([{"type":"drag","x":0,"y":0,"to_x":80,"to_y":40}])");

	BOOST_TEST(frames[frames.size() - 2].mouse[k_left]);
	BOOST_TEST(frames[frames.size() - 2].at.x == 80.f);
	BOOST_TEST(!frames.back().mouse[k_left]);
}

BOOST_AUTO_TEST_CASE(BadStepsAreRefusedByTheirNumber)
{
	for (const char* steps : { R"([{"type":"move","x":100,"y":0}])", R"([{"type":"key","key":"no such key"}])", R"([{"type":"wait","ms":10000}])" }) {
		std::string why;
		frames_of(steps, &why);
		BOOST_TEST(!why.empty(), steps);
	}
}

BOOST_AUTO_TEST_CASE(TheFramesDriveThePlaySetAlone_InPixelsOfItsPicture)
{
	const auto outcome = start(R"([{"type":"down","x":10,"y":20}])");

	BOOST_TEST(input.tick());
	BOOST_TEST(router.driven("play"));
	BOOST_TEST(!router.driven("level"));
	BOOST_TEST(router.raw_state("play").mouse_pos.x == 20.f);
	BOOST_TEST(router.route("play", "main").state.mouse_pos.y == 40.f);
	BOOST_TEST(router.raw_state().mouse_pos.x == 0.f);

	BOOST_TEST(input.tick());
	BOOST_TEST(router.raw_state("play").mouse[k_left]);
	BOOST_TEST(!input.tick());
	BOOST_TEST(!router.driven("play"));
	BOOST_TEST(outcome->finished.load());
	BOOST_TEST(outcome->stopped_by.empty());
}

BOOST_AUTO_TEST_CASE(ThePersonOrTheEndOfPlayLetsGoAtOnce)
{
	for (const bool by_person : { true, false }) {
		world = "main";
		const auto outcome = start(R"([{"type":"down","x":1,"y":1},{"type":"wait","ms":1000}])");
		input.tick();
		if (by_person) person = true;
		else world.reset();

		BOOST_TEST(!input.tick());
		BOOST_TEST(!router.driven("play"));
		BOOST_TEST(!outcome->stopped_by.empty());
	}
}

BOOST_AUTO_TEST_SUITE_END()
