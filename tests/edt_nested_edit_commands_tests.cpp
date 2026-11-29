#include <boost/test/unit_test.hpp>
#include "edt_link_follower.h"
#include "edt_nested_edit_commands.h"
#include "edt_scene_document.h"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <memory>
#include <string>
#include <vector>

// editor.open and editor.chain of the agent (#1405, EPIC-82 14) and the link that follows the generation of its parent.

namespace json = boost::json;

namespace {

struct stub_document final : edt::document
{
	stub_document(std::string name, res::tag source) : m_title(std::move(name)), m_source(std::move(source)) {}

	std::string_view kind() const override { return "stub"; }
	const std::string& title() const override { return m_title; }
	const res::tag& source() const override { return m_source; }
	bool is_dirty() const override { return m_dirty; }
	std::uint64_t generation() const override { return m_generation; }
	bool has_agent_changes() const override { return m_agent; }

	std::string m_title;
	res::tag m_source;
	bool m_dirty = false;
	bool m_agent = false;
	std::uint64_t m_generation = 0;
};

struct nested_fixture
{
	nested_fixture()
	{
		edt::nested_edit_ports ports{ documents,
			[this](const res::tag& source) {
				++opened_by_asset;
				if (refuse_asset) return false;
				edt::document& opened = documents.adopt(std::make_unique<stub_document>("Asset", source));
				documents.link_asset(opened.id());
				return true;
			},
			{} };
		if (with_instances) {
			ports.open_instance = [this](edt::document_id parent, const std::string& anchor, const res::tag& source, std::string& why) -> std::optional<edt::document_id> {
				if (refuse_instance) {
					why = "no such field";
					return std::nullopt;
				}
				return documents.open_instance(std::make_unique<stub_document>("Instance", source), parent, anchor);
			};
		}
		edt::register_nested_edit_commands(registry, std::move(ports), registrations);
	}

	cmd::result call(std::string_view id, std::string_view args)
	{
		return registry.invoke(id, json::parse(args), cmd::origin::ui());
	}

	edt::document_id level() { return documents.scene().id(); }

	bool with_instances = true;
	bool refuse_asset = false;
	bool refuse_instance = false;
	int opened_by_asset = 0;
	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	cmd::command_registry registry;
	std::vector<edt::registration> registrations;
};

struct follower_fixture
{
	follower_fixture()
	{
		parent = documents.adopt(std::make_unique<stub_document>("Parent", res::tag::make("p.desc"))).id();
		link = documents.open_instance(std::make_unique<stub_document>("Link", res::tag::null), parent, "a");
		follower.follow(link, [this](edt::document_id id) { told.push_back(id); });
	}

	stub_document& parent_doc() { return static_cast<stub_document&>(*documents.find(parent)); }

	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	edt::link_follower follower{ documents };
	edt::document_id parent = 0;
	edt::document_id link = 0;
	std::vector<edt::document_id> told;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtNestedEditCommands, nested_fixture)

BOOST_AUTO_TEST_CASE(AnInstanceWithoutAParentOrAnAnchor_IsInvalidArgs)
{
	BOOST_TEST(call("editor.open", R"({"source":"res://m.mat.desc","context":{"kind":"instance","anchor":"a"}})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", std::string(R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)") + std::to_string(level()) + "}}").code
		== cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":0,"anchor":"a"}})").code == cmd::codes::invalid_args);
	BOOST_TEST(opened_by_asset == 0);
}

BOOST_AUTO_TEST_CASE(OtherBadArguments_AreInvalidArgs_AndAMissingParentIsNotFound)
{
	BOOST_TEST(call("editor.open", R"({"source":"engine://m.mat.desc"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://a\\b.desc"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.desc","context":{"kind":"asset","anchor":"a"}})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.desc","context":{"kind":"neighbour"}})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.desc","context":{"kind":"instance","parent":99999,"anchor":"a"}})").code == cmd::codes::not_found);
}

BOOST_AUTO_TEST_CASE(OpeningAnAsset_IsAsTheBrowserDoes_AndAnOpenFileIsNotOpenedTwice)
{
	const cmd::result first = call("editor.open", R"({"source":"res://m.mat.desc"})");
	BOOST_REQUIRE(first.ok);
	BOOST_TEST(first.value.at("opened").as_bool());
	BOOST_TEST(first.value.at("link").at("kind").as_string() == "asset");
	BOOST_TEST(opened_by_asset == 1);

	const cmd::result again = call("editor.open", R"({"source":"res://m.mat.desc","context":{"kind":"asset"}})");
	BOOST_REQUIRE(again.ok);
	BOOST_TEST(!again.value.at("opened").as_bool());
	BOOST_TEST(again.value.at("document") == first.value.at("document"));
	BOOST_TEST(opened_by_asset == 1);

	refuse_asset = true;
	BOOST_TEST(call("editor.open", R"({"source":"res://other.png"})").code == cmd::codes::failed);
}

BOOST_AUTO_TEST_CASE(AnInstance_IsLinkedToItsParentAtItsAnchor_AndTheChainReadsFromTheRootDown)
{
	const std::string parent = std::to_string(level());
	const cmd::result opened = call("editor.open",
		R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + parent + R"(,"anchor":"node:3/material"}})");
	BOOST_REQUIRE(opened.ok);
	const auto& link = opened.value.at("link").as_object();
	BOOST_TEST(link.at("kind").as_string() == "instance");
	BOOST_TEST(link.at("parent").as_int64() == static_cast<std::int64_t>(level()));
	BOOST_TEST(link.at("anchor").as_string() == "node:3/material");

	const cmd::result same = call("editor.open",
		R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + parent + R"(,"anchor":"node:3/material"}})");
	BOOST_REQUIRE(same.ok);
	BOOST_TEST(!same.value.at("opened").as_bool());
	BOOST_TEST(same.value.at("document") == opened.value.at("document"));

	const cmd::result chain = call("editor.chain", "{\"document\":" + std::to_string(opened.value.at("document").as_int64()) + "}");
	BOOST_REQUIRE(chain.ok);
	const auto& links = chain.value.at("links").as_array();
	BOOST_REQUIRE(links.size() == 2);
	BOOST_TEST(links[0].at("document").as_int64() == static_cast<std::int64_t>(level()));
	BOOST_TEST(links[1].at("link").at("kind").as_string() == "instance");
	BOOST_TEST(call("editor.chain", "{}").ok);
	BOOST_TEST(call("editor.chain", R"({"document":99999})").code == cmd::codes::not_found);
	BOOST_TEST(call("editor.chain", R"({"document":"x"})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(AnInstanceNothingOpens_IsRefusedWithACode)
{
	const std::string args = R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + std::to_string(level()) + R"(,"anchor":"a"}})";
	refuse_instance = true;
	const cmd::result refused = call("editor.open", args);
	BOOST_TEST(refused.code == cmd::codes::failed);
	BOOST_TEST(refused.error == "no such field");
}

BOOST_AUTO_TEST_CASE(TheChainSaysWhatAnAgentChanged_AndWhatIsDirty)
{
	const edt::document_id parent = level();
	const edt::document_id link = documents.open_instance(std::make_unique<stub_document>("Face", res::tag::make("m.mat.desc")), parent, "a");
	auto& changed = static_cast<stub_document&>(*documents.find(link));
	changed.m_agent = true;
	changed.m_dirty = true;
	const cmd::result chain = call("editor.chain", "{\"document\":" + std::to_string(link) + "}");
	BOOST_REQUIRE(chain.ok);
	const auto& last = chain.value.at("links").as_array().back().as_object();
	BOOST_TEST(last.at("changed_by_agent").as_bool());
	BOOST_TEST(last.at("dirty").as_bool());
}

BOOST_AUTO_TEST_CASE(WithoutADocumentKindThatOpensAsAnInstance_TheCallIsDisabled)
{
	cmd::command_registry bare;
	std::vector<edt::registration> kept;
	edt::register_nested_edit_commands(bare, edt::nested_edit_ports{ documents, {}, {} }, kept);
	const cmd::result result = bare.invoke("editor.open",
		json::parse(R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + std::to_string(level()) + R"(,"anchor":"a"}})"), cmd::origin::ui());
	BOOST_TEST(result.code == cmd::codes::disabled);
	BOOST_TEST(bare.invoke("editor.open", json::parse(R"({"source":"res://m.mat.desc"})"), cmd::origin::ui()).code == cmd::codes::failed);
}

// The policy rests on these: opening writes nothing and is a `read`, said where an agent reads the description.
BOOST_AUTO_TEST_CASE(TheDescriptions_SayEditorOpenWritesNothing_AndBothAreReads)
{
	const cmd::command_desc* open = registry.find("editor.open");
	const cmd::command_desc* chain = registry.find("editor.chain");
	BOOST_REQUIRE(open && chain);
	BOOST_TEST((open->category == cmd::agent_category::read));
	BOOST_TEST((chain->category == cmd::agent_category::read));
	BOOST_TEST((open->risk == cmd::danger::none));
	BOOST_TEST(open->summary.find("nothing is written to disk") != std::string::npos);
	BOOST_TEST(!chain->mutates);
}

BOOST_AUTO_TEST_SUITE_END()

// A link reads again when its parent changed by any route: every edit moves generation().
BOOST_AUTO_TEST_SUITE(EdtLinkFollower)

BOOST_FIXTURE_TEST_CASE(AParentEdit_IsSeenOnce_ByTheLinkBelowIt, follower_fixture)
{
	BOOST_TEST(follower.tick() == 0u);
	parent_doc().m_generation = 7;
	BOOST_TEST(follower.tick() == 1u);
	BOOST_REQUIRE(told.size() == 1);
	BOOST_TEST(told[0] == link);
	BOOST_TEST(follower.tick() == 0u);
}

BOOST_FIXTURE_TEST_CASE(TheLevelsCommit_ThatComponentSetAndDescEditsEndIn_IsSeenByALinkOfTheLevel, follower_fixture)
{
	const edt::document_id from_level = documents.open_instance(std::make_unique<stub_document>("Card", res::tag::null), documents.scene().id(), "node:1");
	std::vector<edt::document_id> seen;
	follower.follow(from_level, [&seen](edt::document_id id) { seen.push_back(id); });
	scene.commit("Edit node");
	BOOST_TEST(follower.tick() == 1u);
	BOOST_TEST((seen == std::vector<edt::document_id>{ from_level }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(AClosedLink_IsForgotten_AndAClosedParentToo, follower_fixture)
{
	documents.close(link);
	parent_doc().m_generation = 3;
	BOOST_TEST(follower.tick() == 0u);
	BOOST_TEST(follower.size() == 0u);
	BOOST_TEST(told.empty());
}

BOOST_FIXTURE_TEST_CASE(ALinkThatClosesAnotherInItsCallback_DoesNotBreakTheRound, follower_fixture)
{
	const edt::document_id second = documents.open_instance(std::make_unique<stub_document>("Second", res::tag::null), parent, "b");
	follower.follow(second, [this](edt::document_id id) { told.push_back(id); });
	follower.follow(link, [this, second](edt::document_id id) {
		told.push_back(id);
		documents.close(second);
	});
	parent_doc().m_generation = 1;
	BOOST_TEST(follower.tick() >= 1u);
	BOOST_TEST(follower.tick() == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
