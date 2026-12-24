#include <boost/test/unit_test.hpp>
#include "edt_metrics_model.h"
#include <boost/json/object.hpp>
#include <string>
#include <string_view>

BOOST_AUTO_TEST_SUITE(MetricsModelTests)

BOOST_AUTO_TEST_CASE(TheModel_AsksTheCommandTwiceASecond_NoMatterHowOftenItIsDrawn)
{
	int asked = 0;
	edt::metrics_model model([&](std::string_view id, boost::json::value) {
		BOOST_TEST(id == "metrics.get");
		return cmd::result::success(boost::json::object{ { "state", "ready" }, { "number", ++asked } });
	});
	for (int frame = 0; frame < 60; ++frame) model.refresh(10.0 + frame / 60.0);
	BOOST_TEST(asked == 2);
	BOOST_TEST(model.answer().at("number").to_number<int>() == 2);
	BOOST_TEST(model.error().empty());
	// The clock of a new ImGui context starts over.
	model.refresh(0.0);
	BOOST_TEST(asked == 3);
}

BOOST_AUTO_TEST_CASE(ARefusal_IsShown_AndTheNextAnswerClearsIt)
{
	bool refuse = true;
	edt::metrics_model model([&](std::string_view, boost::json::value) {
		return refuse ? cmd::result::failure(std::string(cmd::codes::failed), "no metrics") : cmd::result::success(boost::json::object{ { "state", "ready" } });
	});
	model.refresh(1.0);
	BOOST_TEST(model.error() == "no metrics");
	BOOST_TEST(model.answer().empty());
	refuse = false;
	model.refresh(2.0);
	BOOST_TEST(model.error().empty());
	BOOST_TEST(model.answer().contains("state"));
}

BOOST_AUTO_TEST_SUITE_END()
