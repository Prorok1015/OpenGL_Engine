#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_panel_base.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/editor/edt_search_index.h>
#include <snk/editor/edt_search_sources.h>
#include <boost/json.hpp>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// The editor's search index (#1510): the ranking, the lazy sources, the first two sources (commands, windows).

BOOST_TEST_DONT_PRINT_LOG_VALUE(edt::search_kind)

namespace {

struct fake_source
{
	std::vector<edt::search_result> results;
	std::uint64_t revision = 1;
	int collects = 0;
	std::string off;

	edt::search_source_desc desc(std::string name)
	{
		edt::search_source_desc made;
		made.name = std::move(name);
		made.revision = [this] { return revision; };
		made.collect = [this](const edt::search_emit& emit) {
			++collects;
			for (const edt::search_result& result : results) emit(edt::search_result{ result });
		};
		made.unavailable = [this] { return off; };
		return made;
	}
};

edt::search_result result_of(std::string id, std::string title, std::vector<std::string> keywords = {}, std::vector<std::string> path = {})
{
	edt::search_result made;
	made.id = std::move(id);
	made.title = std::move(title);
	made.keywords = std::move(keywords);
	made.path = std::move(path);
	return made;
}

std::vector<std::string> ids_of(const std::vector<edt::search_hit>& hits)
{
	std::vector<std::string> ids;
	for (const edt::search_hit& hit : hits) ids.push_back(hit.result.id);
	return ids;
}

using ids = std::vector<std::string>;

struct plain_panel final : edt::panel_base
{
	plain_panel(std::string_view id, std::string_view title) : panel_base(id, title) {}

protected:
	void on_render() override {}
};

edt::action_desc action_of(std::string id, std::string label, std::string menu, std::string shortcut = {})
{
	edt::action_desc desc;
	desc.id = std::move(id);
	desc.label = std::move(label);
	desc.menu_path = std::move(menu);
	desc.shortcut = std::move(shortcut);
	desc.execute = edt::no_args([] {});
	return desc;
}

}

BOOST_AUTO_TEST_SUITE(EdtSearchIndexTests)

BOOST_AUTO_TEST_CASE(FoldLowersLatinAndCyrillic_AndTakesYoForYe)
{
	BOOST_TEST(edt::search_index::fold("Save As") == "save as");
	BOOST_TEST(edt::search_index::fold("\xD0\xA4\xD0\xB0\xD0\xB9\xD0\xBB") == "\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB");
	BOOST_TEST(edt::search_index::fold("\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0") == edt::search_index::fold("\xD0\x95\xD0\xBB\xD0\xBA\xD0\xB0"));
}

BOOST_AUTO_TEST_CASE(TheExactTitleComesFirst_ThenTheStartOfAWord_ThenAPart_ThenTheKeywords)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("a", "Autosave"), result_of("b", "Save"), result_of("c", "Save As"),
		result_of("d", "Resave Project"), result_of("e", "Reload", { "save" }), result_of("f", "Unrelated") };
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST((ids_of(index.query("save")) == ids{ "b", "c", "a", "d", "e" }));
}

BOOST_AUTO_TEST_CASE(TheWordPrefixInTheMiddleOfATitle_BeatsAPartOfAWord)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("part", "Subsurface"), result_of("word", "Open Surface") };
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST((ids_of(index.query("surf")) == ids{ "word", "part" }));
}

BOOST_AUTO_TEST_CASE(TheCaseDoesNotMatter_InLatinOrInRussian)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("save", "Save File", { "\xD1\x81\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB8\xD1\x82\xD1\x8C" }),
		result_of("elka", "\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0") };
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST((ids_of(index.query("SAVE FILE")) == ids{ "save" }));
	BOOST_TEST((ids_of(index.query("\xD0\xA1\xD0\x9E\xD0\xA5\xD0\xA0")) == ids{ "save" }));
	BOOST_TEST((ids_of(index.query("\xD0\xB5\xD0\xBB\xD0\xBA\xD0\xB0")) == ids{ "elka" }));
}

BOOST_AUTO_TEST_CASE(SeveralWordsMatchInAnyOrder_AndTheWholePathCounts)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("save", "Save File", {}, { "File" }), result_of("field", "Gravity", {}, { "Inspector", "Physics" }),
		result_of("other", "Open File") };
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST((ids_of(index.query("file save")) == ids{ "save" }));
	BOOST_TEST((ids_of(index.query("physics grav")) == ids{ "field" }));
	BOOST_TEST(index.query("file zzz").empty());
}

BOOST_AUTO_TEST_CASE(AnEmptyQuery_FindsNothing_AndTheLimitCutsTheList)
{
	edt::search_index index;
	fake_source source;
	for (int i = 0; i < 10; ++i) source.results.push_back(result_of("r" + std::to_string(i), "Item " + std::to_string(i)));
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST(index.query("").empty());
	BOOST_TEST(index.query("   ").empty());
	BOOST_TEST(index.query("item").size() == 10u);
	BOOST_TEST(index.query("item", 3).size() == 3u);
}

BOOST_AUTO_TEST_CASE(ASourceIsAskedOnlyWhenItsRevisionMoved_NotOnEveryLetter)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("a", "Alpha") };
	auto registration = index.add_source(source.desc("Test"));
	BOOST_TEST(source.collects == 0);

	index.query("a");
	index.query("al");
	index.query("alp");
	BOOST_TEST(source.collects == 1);

	source.results.push_back(result_of("b", "Alpine"));
	index.query("alp");
	BOOST_TEST(source.collects == 1);
	source.revision = 2;
	BOOST_TEST((ids_of(index.query("alp")) == ids{ "a", "b" }));
	BOOST_TEST(source.collects == 2);
}

BOOST_AUTO_TEST_CASE(ASourceThatIsOff_SaysWhy_AfterTheResults_AndIsNotAsked)
{
	edt::search_index index;
	fake_source on;
	on.results = { result_of("a", "Scene") };
	fake_source off;
	off.results = { result_of("o", "Scene object") };
	off.off = "scene search is off during Play";
	auto first = index.add_source(on.desc("Windows"));
	auto second = index.add_source(off.desc("Scene"));

	const auto hits = index.query("scene");
	BOOST_TEST_REQUIRE(hits.size() == 2u);
	BOOST_TEST(hits[0].result.id == "a");
	BOOST_TEST(hits[1].result.kind == edt::search_kind::notice);
	BOOST_TEST(hits[1].result.title == "scene search is off during Play");
	BOOST_TEST(hits[1].source == "Scene");
	BOOST_TEST(off.collects == 0);

	off.off.clear();
	BOOST_TEST((ids_of(index.query("scene")) == ids{ "a", "o" }));
}

BOOST_AUTO_TEST_CASE(DroppingTheRegistration_RemovesTheSource_AndATakenNameIsRefused)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("a", "Alpha") };
	{
		auto registration = index.add_source(source.desc("Test"));
		BOOST_TEST(registration.active());
		BOOST_TEST(index.source_count() == 1u);
		auto again = index.add_source(source.desc("Test"));
		BOOST_TEST(!again.active());
		BOOST_TEST(index.source_count() == 1u);
		BOOST_TEST(index.query("alpha").size() == 1u);
	}
	BOOST_TEST(index.source_count() == 0u);
	BOOST_TEST(index.query("alpha").empty());

	edt::search_source_desc broken;
	broken.name = "Broken";
	BOOST_TEST(!index.add_source(std::move(broken)).active());
}

BOOST_AUTO_TEST_CASE(ARegistrationOutlivingTheIndex_IsHarmless)
{
	fake_source source;
	edt::registration kept;
	{
		edt::search_index index;
		kept = index.add_source(source.desc("Test"));
	}
	kept.reset();
}

BOOST_AUTO_TEST_CASE(TheCommandSourceFindsMenuItemsByLabelShortcutAndId_AndOthersBySummary)
{
	edt::search_index index;
	edt::action_registry actions;
	auto save = actions.add(action_of("file.save", "Save Level", "File", "Ctrl+S"));
	auto plain = actions.add(action_of("t.noshortcut", "Rename Node", "Edit"));
	cmd::command_desc bare;
	bare.id = "engine.ping";
	bare.summary = "Reports that the engine answers";
	bare.invoke = [](const cmd::call&) { return cmd::result::success(); };
	auto bare_reg = actions.add(std::move(bare), std::nullopt);
	auto source = edt::add_command_search_source(index, actions);

	auto by_label = index.query("save level");
	BOOST_TEST_REQUIRE(by_label.size() == 1u);
	BOOST_TEST(by_label[0].result.command == "file.save");
	BOOST_TEST(by_label[0].result.kind == edt::search_kind::command);
	BOOST_TEST((by_label[0].result.path == std::vector<std::string>{ "File" }));
	BOOST_TEST(!by_label[0].result.reveal);

	BOOST_TEST((ids_of(index.query("file.save")) == ids{ "file.save" }));
	BOOST_TEST(index.query("ctrl+s").size() == 1u);
	BOOST_TEST((ids_of(index.query("answers")) == ids{ "engine.ping" }));
	BOOST_TEST(index.query("answers")[0].result.title == "Reports that the engine answers");
}

BOOST_AUTO_TEST_CASE(TheCommandSourceFollowsTheRegistry_AddedAndRemovedCommands)
{
	edt::search_index index;
	edt::action_registry actions;
	auto source = edt::add_command_search_source(index, actions);
	BOOST_TEST(index.query("rename").empty());

	{
		auto rename = actions.add(action_of("edit.rename", "Rename Node", "Edit"));
		BOOST_TEST((ids_of(index.query("rename")) == ids{ "edit.rename" }));
	}
	BOOST_TEST(index.query("rename").empty());
}

BOOST_AUTO_TEST_CASE(TheWindowSourceFindsPanelsByTitle_AndRevealOpensThem)
{
	edt::search_index index;
	edt::panel_registry panels;
	edt::panel_desc desc;
	desc.id = "assets";
	desc.title = "Asset Browser";
	desc.open_by_default = false;
	desc.panel = std::make_shared<plain_panel>("assets", "Asset Browser");
	auto panel_reg = panels.add(desc);
	auto source = edt::add_panel_search_source(index, panels);

	auto hits = index.query("browser");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST(hits[0].result.kind == edt::search_kind::panel);
	BOOST_TEST(hits[0].source == "Windows");
	BOOST_TEST(!panels.is_open("assets"));
	BOOST_TEST_REQUIRE(static_cast<bool>(hits[0].result.reveal));
	BOOST_TEST(hits[0].result.reveal());
	BOOST_TEST(panels.is_open("assets"));

	panel_reg.reset();
	BOOST_TEST(index.query("browser").empty());
}

BOOST_AUTO_TEST_CASE(AWordPrefixInRussian_BeatsAPartOfAWord)
{
	edt::search_index index;
	fake_source source;
	source.results = { result_of("part", "\xD0\x9F\xD1\x80\xD0\xBE\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB"),
		result_of("word", "Open \xD0\xA4\xD0\xB0\xD0\xB9\xD0\xBB") };
	auto registration = index.add_source(source.desc("Test"));

	BOOST_TEST((ids_of(index.query("\xD1\x84\xD0\xB0\xD0\xB9")) == ids{ "word", "part" }));
}

BOOST_AUTO_TEST_CASE(TheNoticesOfSourcesThatAreOff_ComeAfterTheLimit)
{
	edt::search_index index;
	fake_source on;
	for (int i = 0; i < 5; ++i) on.results.push_back(result_of("r" + std::to_string(i), "Scene " + std::to_string(i)));
	fake_source off;
	off.off = "the scene is not searchable now";
	auto first = index.add_source(on.desc("Windows"));
	auto second = index.add_source(off.desc("Scene"));

	const auto hits = index.query("scene", 2);
	BOOST_TEST_REQUIRE(hits.size() == 3u);
	BOOST_TEST(hits[0].result.kind != edt::search_kind::notice);
	BOOST_TEST(hits[1].result.kind != edt::search_kind::notice);
	BOOST_TEST(hits[2].result.kind == edt::search_kind::notice);
}

BOOST_AUTO_TEST_CASE(TheSameTitleInTwoSources_IsOrderedBySourceName)
{
	edt::search_index index;
	fake_source later;
	later.results = { result_of("x", "Settings") };
	fake_source earlier;
	earlier.results = { result_of("y", "Settings") };
	auto first = index.add_source(later.desc("Windows"));
	auto second = index.add_source(earlier.desc("Commands"));

	const auto hits = index.query("settings");
	BOOST_TEST_REQUIRE(hits.size() == 2u);
	BOOST_TEST(hits[0].source == "Commands");
	BOOST_TEST(hits[1].source == "Windows");
}

BOOST_AUTO_TEST_CASE(ASourceThatThrows_CountsAsEmpty_AndIsNotAskedAgainUntilItsRevisionMoves)
{
	edt::search_index index;
	int collects = 0;
	bool broken = true;
	std::uint64_t revision = 1;
	edt::search_source_desc desc;
	desc.name = "Throwing";
	desc.revision = [&] { return revision; };
	desc.collect = [&](const edt::search_emit& emit) {
		++collects;
		if (broken) throw std::runtime_error("boom");
		emit(result_of("a", "Alpha"));
	};
	auto registration = index.add_source(std::move(desc));

	BOOST_TEST(index.query("alpha").empty());
	BOOST_TEST(index.query("alpha").empty());
	BOOST_TEST(collects == 1);
	broken = false;
	revision = 2;
	BOOST_TEST(index.query("alpha").size() == 1u);
}

BOOST_AUTO_TEST_CASE(ARevisionThatThrows_DoesNotStopTheOtherSources)
{
	edt::search_index index;
	edt::search_source_desc bad;
	bad.name = "Bad";
	bad.revision = []() -> std::uint64_t { throw 7; };
	bad.collect = [](const edt::search_emit&) {};
	fake_source good;
	good.results = { result_of("a", "Alpha") };
	auto first = index.add_source(std::move(bad));
	auto second = index.add_source(good.desc("Good"));

	BOOST_TEST((ids_of(index.query("alpha")) == ids{ "a" }));
}

BOOST_AUTO_TEST_CASE(ASourceRemovedFromInsideItsOwnCollect_GoesWhenTheQueryEnds)
{
	edt::search_index index;
	edt::registration registration;
	edt::search_source_desc desc;
	desc.name = "Self";
	desc.revision = [] { return std::uint64_t{ 1 }; };
	desc.collect = [&](const edt::search_emit& emit) {
		emit(result_of("a", "Alpha"));
		registration.reset();
	};
	registration = index.add_source(std::move(desc));

	BOOST_TEST(index.query("alpha").empty());
	BOOST_TEST(index.source_count() == 0u);
	BOOST_TEST(index.query("alpha").empty());
}

BOOST_AUTO_TEST_CASE(ACallFromInsideASource_IsRefused_WithoutTheAssert)
{
	edt::search_index index;
	edt::registration added;
	std::vector<edt::search_hit> nested;
	bool nested_add_active = true;
	edt::search_source_desc desc;
	desc.name = "Outer";
	desc.revision = [] { return std::uint64_t{ 1 }; };
	desc.collect = [&](const edt::search_emit& emit) {
		fake_source other;
		added = index.add_source(other.desc("Inner"));
		nested_add_active = added.active();
		nested = index.query("alpha");
		emit(result_of("a", "Alpha"));
	};
	auto registration = index.add_source(std::move(desc));

	BOOST_TEST((ids_of(index.query("alpha")) == ids{ "a" }));
	BOOST_TEST(!nested_add_active);
	BOOST_TEST(nested.empty());
	BOOST_TEST(index.source_count() == 1u);
	BOOST_TEST((ids_of(index.query("alpha")) == ids{ "a" }));
}

BOOST_AUTO_TEST_CASE(FoldKeepsTheBytesThatAreNotUtf8_WithoutFailing)
{
	std::string folded;
	BOOST_CHECK_NO_THROW(folded = edt::search_index::fold("AB\xFF\xC3 \xE2\x82"));
	BOOST_TEST(folded.starts_with("ab"));
}

BOOST_AUTO_TEST_CASE(TheCommandSourceFindsAnActionWithOnlyAShortcut_AndAMenuThatWasAddedLater)
{
	edt::search_index index;
	edt::action_registry actions;
	auto source = edt::add_command_search_source(index, actions);
	BOOST_TEST(index.query("hot").empty());

	auto hot = actions.add(action_of("t.hot", "Hot Action", "", "Ctrl+H"));
	BOOST_TEST(!index.query("t.hot").empty());

	auto menu = actions.add_menu("Tools");
	auto tool = actions.add(action_of("t.tool", "Run Tool", "Tools"));
	const auto hits = index.query("run tool");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST((hits[0].result.path == std::vector<std::string>{ "Tools" }));
}

BOOST_AUTO_TEST_CASE(ACommandThatNeedsArguments_IsFoundButNotOfferedToRun)
{
	edt::search_index index;
	edt::action_registry actions;
	auto source = edt::add_command_search_source(index, actions);
	auto plain = actions.add(action_of("t.plain", "Plain Action", "Edit"));
	edt::action_desc with_args = action_of("t.args", "Action With Args", "Edit");
	with_args.args_schema = boost::json::parse(R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"]})");
	with_args.activate = [] {};
	auto needs = actions.add(std::move(with_args));

	const auto plain_hits = index.query("plain action");
	BOOST_TEST_REQUIRE(plain_hits.size() == 1u);
	BOOST_TEST(plain_hits[0].result.command == "t.plain");
	const auto hits = index.query("action with args");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST(hits[0].result.command.empty());
}

BOOST_AUTO_TEST_CASE(APanelWithoutAViewMenuEntry_IsNotUnderView)
{
	edt::search_index index;
	edt::panel_registry panels;
	edt::panel_desc desc;
	desc.id = "hidden_panel";
	desc.title = "Hidden Panel";
	desc.show_in_view_menu = false;
	desc.panel = std::make_shared<plain_panel>("hidden_panel", "Hidden Panel");
	auto panel_reg = panels.add(desc);
	auto source = edt::add_panel_search_source(index, panels);

	const auto hits = index.query("hidden panel");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST((hits[0].result.path == std::vector<std::string>{ "Windows" }));
}

BOOST_AUTO_TEST_SUITE_END()
