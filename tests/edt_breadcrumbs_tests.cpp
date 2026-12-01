#include <boost/test/unit_test.hpp>
#include "edt_breadcrumbs.h"
#include "edt_link_close.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The crumbs of a window and the question of closing a chain (#1402, EPIC-82 5.4, 6, 10): no ImGui.

namespace {

struct crumb_document final : edt::document
{
	explicit crumb_document(std::string name) : m_title(std::move(name)) {}

	std::string_view kind() const override { return "stub"; }
	const std::string& title() const override { return m_title; }
	const res::tag& source() const override { return res::tag::null; }
	bool is_dirty() const override { return m_dirty; }
	std::uint64_t generation() const override { return 0; }
	bool can_save() const override { return true; }
	edt::save_result save() override
	{
		if (m_refuse) return edt::save_result::failure("disk full");
		m_dirty = false;
		++m_saves;
		return edt::save_result::ok();
	}

	std::string m_title;
	bool m_dirty = false;
	bool m_refuse = false;
	int m_saves = 0;
};

struct crumbs_fixture
{
	edt::document_id link(std::string name, edt::document_id parent, std::string anchor)
	{
		return documents.open_instance(std::make_unique<crumb_document>(std::move(name)), parent, anchor);
	}

	crumb_document& doc(edt::document_id id) { return *static_cast<crumb_document*>(documents.find(id)); }
	edt::document_id level() { return documents.scene().id(); }

	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
};

BOOST_FIXTURE_TEST_SUITE(EdtBreadcrumbs, crumbs_fixture)

BOOST_AUTO_TEST_CASE(AnAssetWindow_NamesTheAssetThenItself)
{
	edt::document& opened = documents.adopt(std::make_unique<crumb_document>("Face"));
	documents.link_asset(opened.id());
	const std::vector<edt::breadcrumb> rows = edt::breadcrumbs_of(documents, opened.id());
	BOOST_REQUIRE(rows.size() == 2);
	BOOST_TEST(rows[0].label == edt::k_asset_origin_label);
	BOOST_TEST(std::string(edt::k_asset_origin_label) == "Asset");
	BOOST_TEST(rows[0].id == 0);
	BOOST_TEST(!rows[0].draggable);
	BOOST_TEST(rows[1].label == "Face");
	BOOST_TEST(rows[1].current);
	BOOST_TEST(rows[1].draggable);
}

BOOST_AUTO_TEST_CASE(AnInstanceWindow_ShowsTheChainFromTheLevel_TheLastIsCurrent)
{
	const edt::document_id card3 = link("Card#3", level(), "node:3");
	const edt::document_id material = link("Face", card3, "field:material");
	doc(card3).m_dirty = true;

	const std::vector<edt::breadcrumb> rows = edt::breadcrumbs_of(documents, material);

	BOOST_REQUIRE(rows.size() == 3);
	BOOST_TEST(rows[0].id == level());
	BOOST_TEST(!rows[0].draggable);
	BOOST_TEST(rows[1].label == "Card#3");
	BOOST_TEST(rows[1].dirty);
	BOOST_TEST(!rows[1].current);
	BOOST_TEST(rows[2].id == material);
	BOOST_TEST(rows[2].current);
	BOOST_TEST(!rows[2].dirty);
}

BOOST_AUTO_TEST_CASE(TwoLinksWithOneTitleUnderOneParent_SayTheirAnchor)
{
	const edt::document_id first = link("Card", level(), "node:3");
	link("Card", level(), "node:4");
	const std::vector<edt::breadcrumb> rows = edt::breadcrumbs_of(documents, first);
	BOOST_REQUIRE(rows.size() == 2);
	BOOST_TEST(rows[1].label == "Card (node:3)");
}

// #1580: what a window title, a tab and a row of Unsaved call a link.
BOOST_AUTO_TEST_CASE(TheTitleOfALink_SaysWhereItWasOpenedFrom)
{
	edt::document& asset = documents.adopt(std::make_unique<crumb_document>("Face"));
	documents.link_asset(asset.id());
	const edt::document_id card3 = link("Card#3", level(), "node:3");
	const edt::document_id material = link("Face", card3, "field:material");
	const edt::document_id orphan = link("Back", card3, "field:back");
	BOOST_REQUIRE(documents.make_orphan(orphan, edt::orphan_reason::parent_closed));

	BOOST_TEST(edt::link_title(documents, level()) == documents.scene().title());
	BOOST_TEST(edt::link_title(documents, asset.id()) == "Face");
	BOOST_TEST(edt::link_title(documents, card3) == "Card#3 - " + documents.scene().title());
	BOOST_TEST(edt::link_title(documents, material) == "Face - Card#3");
	BOOST_TEST(edt::link_title(documents, orphan) == "Back - orphan (parent closed)");
	BOOST_TEST(edt::link_title(documents, 0).empty());
}

BOOST_AUTO_TEST_CASE(TwoLinksOfOneTitleUnderOneParent_HaveTitlesThatDiffer_AsTheirCrumbsDo)
{
	const edt::document_id first = link("Face", level(), "node:3");
	const edt::document_id second = link("Face", level(), "node:4");
	BOOST_TEST(edt::link_title(documents, first) != edt::link_title(documents, second));
	BOOST_TEST(edt::link_title(documents, first).starts_with(edt::breadcrumbs_of(documents, first).back().label));
}

// A sibling that takes the title of a link makes the link say its anchor: its revision moves with it, so its window is named
// again (the tab is made every frame anyway).
BOOST_AUTO_TEST_CASE(TheTitleRevision_MovesWhenASiblingTakesTheSameTitle)
{
	const edt::document_id first = link("Face", level(), "node:3");
	const edt::document_id second = link("Back", level(), "node:4");
	const std::uint64_t before = edt::link_title_revision(documents, first);
	BOOST_TEST(edt::link_title_revision(documents, first) == before);
	BOOST_TEST(edt::link_title(documents, first) == "Face - " + documents.scene().title());

	doc(second).m_title = "Face";

	BOOST_TEST(edt::link_title_revision(documents, first) != before);
	BOOST_TEST(edt::link_title(documents, first) == "Face (node:3) - " + documents.scene().title());
}

BOOST_AUTO_TEST_CASE(TheTitleRevision_MovesWithTheParentsTitleAndWhenTheLinkBecomesAnOrphan)
{
	const edt::document_id card = link("Card", level(), "node:3");
	const edt::document_id face = link("Face", card, "field:material");
	const std::uint64_t at_open = edt::link_title_revision(documents, face);

	doc(card).m_title = "Card#3";
	const std::uint64_t renamed = edt::link_title_revision(documents, face);
	BOOST_TEST(renamed != at_open);

	BOOST_REQUIRE(documents.make_orphan(face, edt::orphan_reason::anchor_gone));
	BOOST_TEST(edt::link_title_revision(documents, face) != renamed);
}

// #1580 PR 2: a namer gives the node an instance link edits; the title names it instead of the parent, and the crumbs tell two
// links of one title apart by it. The anchor is left for two links of one title on one node.
BOOST_AUTO_TEST_CASE(WithANamer_TheTitleNamesTheNode_AndTheAnchorIsKeptForTwoLinksOfOneNode)
{
	const edt::document_id face = link("Face", level(), "world:w0/node:c5/e1/mesh/material");
	const edt::document_id back = link("Face", level(), "world:w0/node:c6/e1/mesh/material");
	const edt::document_id twin = link("Face", level(), "world:w0/node:c6/e2/mesh/material");
	const edt::document_id gone = link("Face", level(), "world:w0/node:c7/e1/mesh/material");
	const edt::link_namer namer = [&](edt::document_id id) -> std::optional<std::string> {
		if (id == face) return "Card#3";
		if (id == back || id == twin) return "Card#4";
		return std::nullopt;
	};

	BOOST_TEST(edt::link_title(documents, face, namer) == "Face - Card#3");
	BOOST_TEST(edt::link_title(documents, back, namer) == "Face (world:w0/node:c6/e1/mesh/material) - Card#4");
	BOOST_TEST(edt::link_title(documents, twin, namer) == "Face (world:w0/node:c6/e2/mesh/material) - Card#4");
	BOOST_TEST(edt::link_title(documents, gone, namer)
		== "Face (world:w0/node:c7/e1/mesh/material) - " + documents.scene().title());

	// The node is a crumb of its own (a label) between the level and the link.
	const std::vector<edt::breadcrumb> rows = edt::breadcrumbs_of(documents, face, namer);
	BOOST_REQUIRE(rows.size() == 3u);
	BOOST_TEST(rows[0].id == level());
	BOOST_TEST(rows[1].id == 0u);
	BOOST_TEST(rows[1].label == "Card#3");
	BOOST_TEST(!rows[1].draggable);
	BOOST_TEST(!rows[1].current);
	BOOST_TEST(rows[2].id == face);
	BOOST_TEST(rows[2].label == "Face");
	BOOST_TEST(rows[2].current);
	const std::vector<edt::breadcrumb> on_one_node = edt::breadcrumbs_of(documents, back, namer);
	BOOST_REQUIRE(on_one_node.size() == 3u);
	BOOST_TEST(on_one_node[1].label == "Card#4");
	BOOST_TEST(on_one_node[2].label == "Face (world:w0/node:c6/e1/mesh/material)");
	BOOST_TEST(edt::breadcrumbs_of(documents, gone, namer).size() == 2u);
	BOOST_TEST(edt::breadcrumbs_of(documents, face).back().label == "Face (world:w0/node:c5/e1/mesh/material)");
}

BOOST_AUTO_TEST_CASE(AnEmptyName_IsNoName)
{
	const edt::document_id face = link("Face", level(), "node:3");
	const edt::link_namer namer = [](edt::document_id) -> std::optional<std::string> { return std::string{}; };
	BOOST_TEST(edt::link_title(documents, face, namer) == "Face - " + documents.scene().title());
}

BOOST_AUTO_TEST_CASE(LettingGoOnEmptySpace_MakesANewHost)
{
	const edt::document_id card3 = link("Card#3", level(), "node:3");
	const edt::host_id first = documents.open_host(card3);
	const edt::host_id torn = edt::apply_crumb_drop(documents, card3, { edt::drop_kind::empty_space, 0 });
	BOOST_TEST(torn != 0);
	BOOST_TEST(torn != first);
	BOOST_TEST(documents.host_of(card3).value() == torn);
}

BOOST_AUTO_TEST_CASE(LettingGoOnAnotherHostsBar_DocksBack_OnItsOwnBarNothingHappens)
{
	const edt::document_id card3 = link("Card#3", level(), "node:3");
	const edt::document_id material = link("Face", card3, "field:material");
	const edt::host_id target = documents.open_host(card3);
	const edt::host_id source = documents.open_host(material);

	BOOST_TEST(edt::apply_crumb_drop(documents, material, { edt::drop_kind::breadcrumb_bar, source }) == 0);
	BOOST_TEST(documents.host_link(source).value() == material);

	BOOST_TEST(edt::apply_crumb_drop(documents, material, { edt::drop_kind::breadcrumb_bar, target }) == target);
	BOOST_TEST(documents.host_link(target).value() == material);
	BOOST_TEST(!documents.host_link(source).has_value());
}

BOOST_AUTO_TEST_CASE(ADropOfARootDocumentOrNothing_DoesNothing)
{
	BOOST_TEST(edt::apply_crumb_drop(documents, level(), { edt::drop_kind::empty_space, 0 }) == 0);
	const edt::document_id card3 = link("Card#3", level(), "node:3");
	BOOST_TEST(edt::apply_crumb_drop(documents, card3, { edt::drop_kind::none, 0 }) == 0);
	BOOST_TEST(documents.hosts().empty());
}

struct close_fixture : crumbs_fixture
{
	close_fixture()
	{
		card3 = link("Card#3", level(), "node:3");
		material = link("Face", card3, "field:material");
		ports.ask = [this](const std::vector<std::string>& titles, std::function<void(edt::chain_answer)> answer) {
			++questions;
			asked = titles;
			if (reply) answer(*reply);
		};
		ports.close = [this](edt::document_id id) {
			closed.push_back(id);
			documents.close(id);
		};
	}

	edt::document_id card3 = 0;
	edt::document_id material = 0;
	edt::chain_close_ports ports;
	int questions = 0;
	std::vector<std::string> asked;
	std::optional<edt::chain_answer> reply;
	std::vector<edt::document_id> closed;
};

BOOST_FIXTURE_TEST_CASE(CloseChain_OfCleanDocuments_AsksNothingAndClosesTheDeepestFirst, close_fixture)
{
	BOOST_TEST(edt::request_close_link(documents, card3, ports));
	BOOST_TEST(questions == 0);
	BOOST_TEST((closed == std::vector<edt::document_id>{ material, card3 }), boost::test_tools::per_element());
	BOOST_TEST(documents.find(card3) == nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_WithUnsavedChanges_AsksOnceForTheWholeChain_AndNamesThem, close_fixture)
{
	doc(card3).m_dirty = true;
	doc(material).m_dirty = true;
	reply = edt::chain_answer::cancel;

	BOOST_TEST(!edt::request_close_link(documents, card3, ports));

	BOOST_TEST(questions == 1);
	BOOST_TEST((asked == std::vector<std::string>{ "Face", "Card#3" }), boost::test_tools::per_element());
	BOOST_TEST(documents.find(card3) != nullptr);
	BOOST_TEST(documents.find(material) != nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_Discard_ClosesEverything, close_fixture)
{
	doc(material).m_dirty = true;
	reply = edt::chain_answer::discard;
	BOOST_TEST(edt::request_close_link(documents, card3, ports));
	BOOST_TEST(documents.find(card3) == nullptr);
	BOOST_TEST(documents.find(material) == nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_Save_WritesTheDirtyOnesThenCloses, close_fixture)
{
	doc(card3).m_dirty = true;
	doc(material).m_dirty = true;
	reply = edt::chain_answer::save;
	int saved_before_close = 0;
	ports.close = [&](edt::document_id id) {
		if (id == material) saved_before_close = doc(card3).m_saves + doc(material).m_saves;
		documents.close(id);
	};
	BOOST_TEST(edt::request_close_link(documents, card3, ports));
	BOOST_TEST(saved_before_close == 2);
	BOOST_TEST(documents.find(card3) == nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_ASaveThatFails_ClosesNothing_AndSaysWhy, close_fixture)
{
	doc(material).m_dirty = true;
	doc(material).m_refuse = true;
	reply = edt::chain_answer::save;
	std::string said;
	BOOST_TEST(!edt::request_close_link(documents, card3, ports, [&said](const std::string& why) { said = why; }));
	BOOST_TEST(said.find("disk full") != std::string::npos);
	BOOST_TEST(said.find("Face") != std::string::npos);
	BOOST_TEST(documents.find(card3) != nullptr);
	BOOST_TEST(documents.find(material) != nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_AFailureAfterTheFirstSave_ClosesNothing_ButKeepsWhatWasSaved, close_fixture)
{
	doc(card3).m_dirty = true;
	doc(material).m_dirty = true;
	doc(card3).m_refuse = true;
	reply = edt::chain_answer::save;
	std::string said;
	BOOST_TEST(!edt::request_close_link(documents, card3, ports, [&said](const std::string& why) { said = why; }));
	BOOST_TEST(doc(material).m_saves == 1);
	BOOST_TEST(!doc(material).m_dirty);
	BOOST_TEST(doc(card3).m_dirty);
	BOOST_TEST(said.find("Card#3") != std::string::npos);
	BOOST_TEST(documents.find(material) != nullptr);
	BOOST_TEST(documents.find(card3) != nullptr);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_ThePlanIsTheOneOfTheAnswer_SaveWritesWhatWasEditedMeanwhile, close_fixture)
{
	doc(card3).m_dirty = true;
	std::function<void(edt::chain_answer)> later;
	ports.ask = [&](const std::vector<std::string>&, std::function<void(edt::chain_answer)> answer) { ++questions; later = std::move(answer); };
	// The documents are gone after the answer closed them: what was saved is recorded on the way.
	std::vector<edt::document_id> saved_ids;
	ports.save = [&](edt::document_id id) {
		saved_ids.push_back(id);
		doc(id).m_dirty = false;
		return std::string{};
	};
	BOOST_TEST(!edt::request_close_link(documents, card3, ports));
	doc(material).m_dirty = true;

	later(edt::chain_answer::save);

	BOOST_TEST((saved_ids == std::vector<edt::document_id>{ material, card3 }), boost::test_tools::per_element());
	BOOST_TEST(documents.find(card3) == nullptr);
	BOOST_TEST(documents.find(material) == nullptr);
	BOOST_TEST(questions == 1);
}

BOOST_FIXTURE_TEST_CASE(CloseChain_DiscardAsksAgainWhenMoreIsUnsavedThanWasAskedAbout, close_fixture)
{
	doc(card3).m_dirty = true;
	std::function<void(edt::chain_answer)> later;
	std::vector<std::vector<std::string>> asked_titles;
	ports.ask = [&](const std::vector<std::string>& titles, std::function<void(edt::chain_answer)> answer) { ++questions; asked_titles.push_back(titles); later = std::move(answer); };
	edt::request_close_link(documents, card3, ports);
	doc(material).m_dirty = true;

	later(edt::chain_answer::discard);

	BOOST_TEST(questions == 2);
	BOOST_TEST(documents.find(card3) != nullptr);
	BOOST_REQUIRE(asked_titles.size() == 2);
	BOOST_TEST(asked_titles[1].size() == 2);

	later(edt::chain_answer::discard);
	BOOST_TEST(documents.find(card3) == nullptr);
	BOOST_TEST(documents.find(material) == nullptr);
}

BOOST_FIXTURE_TEST_CASE(ClosingAHost_AsksNothing_AndKeepsTheUnsavedChange, close_fixture)
{
	doc(card3).m_dirty = true;
	const edt::host_id host = documents.open_host(card3);
	documents.close_host(host);
	BOOST_TEST(questions == 0);
	BOOST_TEST(doc(card3).m_dirty);
}

BOOST_AUTO_TEST_SUITE_END()

}
