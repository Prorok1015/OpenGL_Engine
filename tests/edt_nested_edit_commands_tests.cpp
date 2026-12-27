#include <boost/test/unit_test.hpp>
#include "edt_agent_access.h"
#include "edt_agent_job_result.h"
#include "edt_link_follower.h"
#include "edt_nested_edit_commands.h"
#include "edt_scene_document.h"
#include "test_agent_confirmations.hpp"
#include "test_manual_tasks.hpp"
#include "test_temp_dir.hpp"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <optional>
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
	bool can_save() const override { return true; }
	edt::save_result save() override
	{
		if (!m_save_error.empty()) return edt::save_result::failure(m_save_error);
		++m_saves;
		m_dirty = false;
		return edt::save_result::ok();
	}

	std::string m_save_error;
	int m_saves = 0;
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
		scn::world_desc world;
		world.get_root().node_id = 1;
		scn::prefab_desc::prefab_node node;
		node.node_id = 20;
		node.name = "b";
		world.get_root().children.push_back(node);
		scene.world_descs.push_back(std::move(world));
		scene.reset_history();
		scene.mark_clean();
		edt::nested_edit_ports ports{ .documents = documents,
			.open_asset = [this](const res::tag& source) -> edt::open_outcome {
				++opened_by_asset;
				if (outcome.result != edt::open_outcome::code::opened) return outcome;
				edt::document& opened = documents.adopt(std::make_unique<stub_document>("Asset", source));
				documents.link_asset(opened.id());
				return outcome;
			},
			.lock_reason = [this] { return lock; } };
		if (with_instances) {
			ports.open_instance = [this](edt::document_id parent, const std::string& anchor, const res::tag& source, std::string& why) -> std::optional<edt::document_id> {
				if (refuse_instance) {
					why = "no such field";
					return std::nullopt;
				}
				return documents.open_instance(std::make_unique<stub_document>("Instance", source), parent, anchor);
			};
		}
		ports.instance_save_refusal = [this](edt::document_id) { return refusal; };
		if (with_asset_saves) {
			ports.save_to_asset_blocker = [this](edt::document_id) { return asset_blocker; };
			ports.save_as_new_blocker = [this](edt::document_id) { return new_blocker; };
			ports.save_to_asset = [this](edt::document_id) -> edt::save_outcome {
				if (!asset_error.empty()) return { asset_error, asset_file_written, asset_node_changed };
				++asset_saves;
				return { {}, true, true };
			};
			ports.save_as_new = [this](edt::document_id, const std::string& folder, const std::string& name, res::tag& created) -> edt::save_outcome {
				if (new_partial) created = res::tag::make((folder.empty() ? std::string{} : folder + "/") + name + ".mat.desc");
				if (!new_error.empty()) return { new_error, new_partial, false };
				++new_saves;
				created = res::tag::make((folder.empty() ? std::string{} : folder + "/") + name + ".mat.desc");
				return { {}, true, true };
			};
			ports.new_name_problem = [this](const std::string&, const std::string&) { return name_problem; };
			ports.new_file_of = [](const std::string& folder, const std::string& name) { return (folder.empty() ? std::string{} : folder + "/") + name + ".mat.desc"; };
			ports.instance_fields = [](edt::document_id) { return std::vector<std::string>{ "queue", "defines" }; };
			ports.instance_asset = [this](edt::document_id) { return asset; };
			ports.asset_users = [this](const res::tag&) { return users; };
		}
		edt::register_nested_edit_commands(registry, std::move(ports), registrations);
	}

	edt::document_id dirty_link(std::string anchor = "a")
	{
		const edt::document_id link = documents.open_instance(std::make_unique<stub_document>("Face", res::tag::make("m.mat.desc")), level(), anchor);
		static_cast<stub_document&>(*documents.find(link)).m_dirty = true;
		return link;
	}

	std::string save_args(edt::document_id link) { return R"({"target":"instance","document":)" + std::to_string(link) + "}"; }

	cmd::result call(std::string_view id, std::string_view args)
	{
		return registry.invoke(id, json::parse(args), cmd::origin::ui());
	}

	edt::document_id level() { return documents.scene().id(); }

	bool with_instances = true;
	edt::open_outcome outcome{ edt::open_outcome::code::opened, {} };
	std::string lock;
	bool refuse_instance = false;
	std::optional<edt::save_refusal> refusal;
	bool with_asset_saves = true;
	std::optional<std::string> asset_blocker;
	std::optional<std::string> new_blocker;
	std::string asset_error;
	std::string new_error;
	bool new_partial = false;
	bool asset_file_written = false;
	bool asset_node_changed = false;
	std::string name_problem;
	int asset_saves = 0;
	int new_saves = 0;
	std::optional<std::size_t> users;
	std::optional<res::tag> asset = res::tag::make("materials/face.mat.desc");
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

	outcome = { edt::open_outcome::code::failed, "the file did not open" };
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
	BOOST_TEST(link.at("parent").to_number<std::int64_t>() == static_cast<std::int64_t>(level()));
	BOOST_TEST(link.at("anchor").as_string() == "node:3/material");

	const cmd::result same = call("editor.open",
		R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + parent + R"(,"anchor":"node:3/material"}})");
	BOOST_REQUIRE(same.ok);
	BOOST_TEST(!same.value.at("opened").as_bool());
	BOOST_TEST(same.value.at("document") == opened.value.at("document"));

	const cmd::result chain = call("editor.chain", "{\"document\":" + std::to_string(opened.value.at("document").to_number<std::int64_t>()) + "}");
	BOOST_REQUIRE(chain.ok);
	const auto& links = chain.value.at("links").as_array();
	BOOST_REQUIRE(links.size() == 2);
	BOOST_TEST(links[0].at("document").to_number<std::int64_t>() == static_cast<std::int64_t>(level()));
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

BOOST_AUTO_TEST_CASE(EditorSave_WritesTheLinkIntoItsParent_AndSaysItIsClean)
{
	const edt::document_id link = dirty_link();
	const cmd::result saved = call("editor.save", save_args(link));
	BOOST_REQUIRE(saved.ok);
	BOOST_TEST(saved.value.at("saved").as_bool());
	BOOST_TEST(!saved.value.at("dirty").as_bool());
	BOOST_TEST(static_cast<stub_document&>(*documents.find(link)).m_saves == 1);
}

BOOST_AUTO_TEST_CASE(EditorSave_OfACleanLink_SavesNothing)
{
	const edt::document_id link = dirty_link();
	static_cast<stub_document&>(*documents.find(link)).m_dirty = false;
	const cmd::result saved = call("editor.save", save_args(link));
	BOOST_REQUIRE(saved.ok);
	BOOST_TEST(!saved.value.at("saved").as_bool());
	BOOST_TEST(static_cast<stub_document&>(*documents.find(link)).m_saves == 0);
}

BOOST_AUTO_TEST_CASE(EditorSave_RefusesWhatIsNoInstanceLink_AndWhatIsNotThere)
{
	BOOST_TEST(call("editor.save", R"({"target":"instance"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.save", R"({"target":"instance","document":0})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.save", R"({"target":"instance","document":987654})").code == cmd::codes::not_found);
	edt::document& asset = documents.adopt(std::make_unique<stub_document>("Asset", res::tag::make("a.desc")));
	documents.link_asset(asset.id());
	static_cast<stub_document&>(asset).m_dirty = true;
	const cmd::result refused = call("editor.save", save_args(asset.id()));
	BOOST_TEST(refused.code == cmd::codes::invalid_args);
	BOOST_TEST(static_cast<stub_document&>(asset).m_saves == 0);
}

BOOST_AUTO_TEST_CASE(EditorSave_TargetsOtherThanInstance_AreNotSavedYet)
{
	const edt::document_id link = dirty_link();
	for (const char* target : { "asset", "new", "" }) {
		const cmd::result refused = call("editor.save", std::string(R"({"target":")") + target + R"(","document":)" + std::to_string(link) + "}");
		BOOST_TEST(!refused.ok, target);
	}
	BOOST_TEST(call("editor.save", R"({"document":1})").code == cmd::codes::invalid_args);
	BOOST_TEST(static_cast<stub_document&>(*documents.find(link)).m_saves == 0);
}

BOOST_AUTO_TEST_CASE(EditorSave_ARefusalOfThePort_IsItsCode_AndNothingIsWritten)
{
	const edt::document_id link = dirty_link();
	refusal = edt::save_refusal{ cmd::codes::stale, "the record changed" };
	const cmd::result stale = call("editor.save", save_args(link));
	BOOST_TEST(stale.code == cmd::codes::stale);
	refusal = edt::save_refusal{ "disabled", "the parent cannot be read" };
	BOOST_TEST(call("editor.save", save_args(link)).code == "disabled");
	BOOST_TEST(static_cast<stub_document&>(*documents.find(link)).m_saves == 0);
}

BOOST_AUTO_TEST_CASE(EditorSave_AFailedSaveOfTheLink_IsFailedWithItsMessage)
{
	const edt::document_id link = dirty_link();
	static_cast<stub_document&>(*documents.find(link)).m_save_error = "the node is gone";
	const cmd::result failed = call("editor.save", save_args(link));
	BOOST_TEST(failed.code == cmd::codes::failed);
	BOOST_TEST(failed.error == "the node is gone");
}

BOOST_AUTO_TEST_CASE(EditorSave_WhilePlayRuns_IsDisabledBeforeThePolicy)
{
	const edt::document_id link = dirty_link();
	lock = "Play is running";
	const cmd::command_desc* save = registry.find("editor.save");
	BOOST_REQUIRE(save && save->enabled && save->disabled_reason);
	BOOST_TEST(!save->enabled());
	BOOST_TEST(save->disabled_reason().starts_with("Play is running"));
	BOOST_TEST(save->disabled_reason().find("open documents") == std::string::npos);
	BOOST_TEST(call("editor.save", save_args(link)).code == "disabled");
	lock.clear();
	BOOST_TEST(save->enabled());
}

// The policy rests on these: the save writes the open level's record, never a file, and is an undoable edit of the scene.
BOOST_AUTO_TEST_CASE(EditorSave_IsAMutatingSceneEdit_WithoutAFileTarget)
{
	const cmd::command_desc* save = registry.find("editor.save");
	BOOST_REQUIRE(save);
	BOOST_TEST(save->mutates);
	BOOST_TEST((save->category == cmd::agent_category::scene_edit));
	BOOST_TEST((save->risk == cmd::danger::none));
	BOOST_TEST(save->summary.find("Nothing is written to a file") != std::string::npos);
	const json::object& target = save->args_schema.at("properties").at("target").as_object();
	BOOST_TEST(target.at("enum").as_array().size() == 1u);
}

std::string asset_args(edt::document_id link) { return R"({"document":)" + std::to_string(link) + "}"; }

std::string new_args(edt::document_id link, std::string_view name = "face2")
{
	return R"({"document":)" + std::to_string(link) + R"(,"folder":"materials","name":")" + std::string(name) + R"("})";
}

// What the policy rests on: both write a material file (one other objects may use), so a person is asked, and no session grant lets an
// agent skip it.
BOOST_AUTO_TEST_CASE(SaveToAsset_AndSaveAsNew_AreConfirmedSceneEdits)
{
	for (const char* id : { "editor.save_to_asset", "editor.save_as_new" }) {
		const cmd::command_desc* command = registry.find(id);
		BOOST_REQUIRE_MESSAGE(command, id);
		BOOST_TEST((command->risk == cmd::danger::confirm), id);
		BOOST_TEST(command->mutates, id);
		BOOST_TEST((command->category == cmd::agent_category::scene_edit), id);
		BOOST_TEST(static_cast<bool>(command->describe), id);
		BOOST_TEST(command->describe_before_allowed_invoke, id);
		BOOST_TEST(static_cast<bool>(command->enabled), id);
	}
	BOOST_TEST(registry.find("editor.save_to_asset")->destructive);
	BOOST_TEST((registry.find("editor.save")->risk == cmd::danger::none));
}

cmd::call agent_call(std::string_view args, std::string ticket = "t1")
{
	cmd::call call;
	call.args = json::parse(args);
	call.from = cmd::origin::agent("s1");
	call.confirmation = std::move(ticket);
	return call;
}

BOOST_AUTO_TEST_CASE(TheQuestionOfSaveToAsset_NamesTheFile_TheUsers_AndTheFieldsWritten)
{
	const edt::document_id link = dirty_link();
	const cmd::command_desc* command = registry.find("editor.save_to_asset");
	BOOST_REQUIRE(command && command->describe);
	const std::optional<std::string> unknown = command->describe(agent_call(asset_args(link)));
	BOOST_REQUIRE(unknown.has_value());
	BOOST_TEST(unknown->find("materials/face.mat.desc") != std::string::npos);
	BOOST_TEST(unknown->find("users: unknown") != std::string::npos);
	BOOST_TEST(unknown->find("queue, defines") != std::string::npos);
	users = 3;
	const std::optional<std::string> counted = command->describe(agent_call(asset_args(link), "t2"));
	BOOST_REQUIRE(counted.has_value());
	BOOST_TEST(counted->find("users: 3") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheQuestionOfSaveAsNew_NamesTheFileAsItWillBeMade)
{
	const edt::document_id link = dirty_link();
	const std::optional<std::string> question = registry.find("editor.save_as_new")->describe(agent_call(new_args(link)));
	BOOST_REQUIRE(question.has_value());
	BOOST_TEST(question->find("res://materials/face2.mat.desc") != std::string::npos);
	BOOST_TEST(question->find("based on") != std::string::npos);
}

// A call that cannot be carried out is no question: describe throws and the registry refuses it, so nobody answers a blank or a doomed one.
BOOST_AUTO_TEST_CASE(NoQuestionIsAsked_ForACallThatCannotBeCarriedOut)
{
	const cmd::command_desc* to_asset = registry.find("editor.save_to_asset");
	const cmd::command_desc* as_new = registry.find("editor.save_as_new");
	const edt::document_id link = dirty_link();
	BOOST_CHECK_THROW(to_asset->describe(agent_call(R"({"document":987654})")), std::runtime_error);
	BOOST_CHECK_THROW(to_asset->describe(agent_call(R"({})")), std::runtime_error);
	edt::document& asset_doc = documents.adopt(std::make_unique<stub_document>("Asset", res::tag::make("a.desc")));
	documents.link_asset(asset_doc.id());
	BOOST_CHECK_THROW(to_asset->describe(agent_call(asset_args(asset_doc.id()))), std::runtime_error);
	asset_blocker = "the file is of a lower layer";
	BOOST_CHECK_THROW(to_asset->describe(agent_call(asset_args(link))), std::runtime_error);
	asset_blocker.reset();
	asset.reset();
	BOOST_CHECK_THROW(to_asset->describe(agent_call(asset_args(link))), std::runtime_error);
	name_problem = "taken";
	BOOST_CHECK_THROW(as_new->describe(agent_call(new_args(link))), std::runtime_error);
	name_problem.clear();
	new_blocker = "a migration runs";
	BOOST_CHECK_THROW(as_new->describe(agent_call(new_args(link))), std::runtime_error);
}

// #1592: the refusal of describe carries the code of the plan, so an agent that is asked about a bad call sees why and not a generic denied.
BOOST_AUTO_TEST_CASE(TheRefusalOfDescribe_CarriesTheCodeOfTheReason)
{
	const cmd::command_desc* to_asset = registry.find("editor.save_to_asset");
	const cmd::command_desc* as_new = registry.find("editor.save_as_new");
	const edt::document_id link = dirty_link();
	BOOST_CHECK_EXCEPTION(to_asset->describe(agent_call(R"({})")), cmd::describe_refused,
		[](const cmd::describe_refused& refusal) { return refusal.code() == cmd::codes::invalid_args && !refusal.text().empty(); });
	name_problem = "taken";
	BOOST_CHECK_EXCEPTION(as_new->describe(agent_call(new_args(link))), cmd::describe_refused,
		[](const cmd::describe_refused& refusal) { return refusal.code() == cmd::codes::invalid_args && refusal.text() == "taken"; });
}

// What the refusal says goes through the same redaction as any other answer to an agent (#935): a path in it is hidden.
BOOST_AUTO_TEST_CASE(TheRefusalOfDescribe_IsRedactedForTheAgent)
{
	cmd::log_read_filter filter;
	filter.visible = [](std::string_view, const cmd::origin&) { return true; };
	filter.redact = [](std::string_view text, const cmd::origin& from) {
		return from.kind == cmd::origin_kind::ui ? std::string(text) : std::string("<path>");
	};
	cmd::command_registry filtered;
	std::vector<edt::registration> kept;
	edt::nested_edit_ports ports{ .documents = documents, .log_filter = &filter };
	ports.save_as_new_blocker = [](edt::document_id) { return std::optional<std::string>{}; };
	ports.save_as_new = [](edt::document_id, const std::string&, const std::string&, res::tag&) -> edt::save_outcome { return { {}, true, true }; };
	ports.new_name_problem = [](const std::string&, const std::string&) { return std::string("C:\\Users\\me\\secret.desc is taken"); };
	ports.new_file_of = [](const std::string& folder, const std::string& name) { return folder + "/" + name + ".mat.desc"; };
	edt::register_nested_edit_commands(filtered, std::move(ports), kept);
	const edt::document_id link = dirty_link();
	BOOST_CHECK_EXCEPTION(filtered.find("editor.save_as_new")->describe(agent_call(new_args(link))), cmd::describe_refused,
		[](const cmd::describe_refused& refusal) { return refusal.code() == cmd::codes::invalid_args && refusal.text() == "<path>"; });
}

BOOST_AUTO_TEST_CASE(SaveAsNew_OfALinkWithoutAFile_IsAskedAboutAndMade)
{
	const edt::document_id link = dirty_link();
	asset.reset();
	const std::optional<std::string> question = registry.find("editor.save_as_new")->describe(agent_call(new_args(link)));
	BOOST_REQUIRE(question.has_value());
	BOOST_TEST(question->find("based on no file") != std::string::npos);
}

// The run is the one the person was asked about: the same link, the same file, the same values (asset.rename's rule).
BOOST_AUTO_TEST_CASE(AnAgentsSave_RunsOnlyWhatWasShown_OnceAndAsItWas)
{
	const edt::document_id link = dirty_link();
	const cmd::command_desc* to_asset = registry.find("editor.save_to_asset");
	const cmd::origin agent = cmd::origin::agent("s1");

	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link))).code == cmd::codes::denied);
	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(link))).has_value());
	const cmd::result saved = to_asset->invoke(agent_call(asset_args(link)));
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(asset_saves == 1);
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link))).code == cmd::codes::denied);
	BOOST_TEST(asset_saves == 1);

	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(link), "t2")).has_value());
	static_cast<stub_document&>(*documents.find(link)).m_generation += 1;
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link), "t2")).code == cmd::codes::stale);

	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(link), "t3")).has_value());
	asset = res::tag::make("materials/other.mat.desc");
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link), "t3")).code == cmd::codes::stale);
	BOOST_TEST(asset_saves == 1);
}

BOOST_AUTO_TEST_CASE(AnAgentsSave_CannotBeMovedToAnotherLink_ByTheTicketOfAnother)
{
	const edt::document_id first = dirty_link("a");
	const edt::document_id second = dirty_link("b");
	const cmd::command_desc* to_asset = registry.find("editor.save_to_asset");
	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(first))).has_value());
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(second))).code == cmd::codes::stale);
	BOOST_TEST(asset_saves == 0);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_OfAnAgent_IsHeldToTheShownFile)
{
	const edt::document_id link = dirty_link();
	const cmd::command_desc* as_new = registry.find("editor.save_as_new");
	BOOST_REQUIRE(as_new->describe(agent_call(new_args(link, "face2"))).has_value());
	BOOST_TEST(as_new->invoke(agent_call(new_args(link, "face3"))).code == cmd::codes::stale);
	BOOST_TEST(new_saves == 0);
	BOOST_REQUIRE(as_new->describe(agent_call(new_args(link, "face2"))).has_value());
	BOOST_TEST(as_new->invoke(agent_call(new_args(link, "face2"))).ok);
	BOOST_TEST(new_saves == 1);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WritesTheFile_AndAnswersWhichOne)
{
	const edt::document_id link = dirty_link();
	const cmd::result saved = call("editor.save_to_asset", asset_args(link));
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(saved.value.at("saved").as_bool());
	BOOST_TEST(saved.value.at("asset").as_string() == "res://materials/face.mat.desc");
	BOOST_TEST(asset_saves == 1);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_Refusals_AreCoded_AndWriteNothing)
{
	const edt::document_id link = dirty_link();
	asset_blocker = "the file is of a lower layer";
	const cmd::result blocked = call("editor.save_to_asset", asset_args(link));
	BOOST_TEST(blocked.code == "disabled");
	BOOST_TEST(blocked.error == "the file is of a lower layer");
	asset_blocker.reset();
	lock = "Play is running";
	BOOST_TEST(call("editor.save_to_asset", asset_args(link)).code == "disabled");
	lock.clear();
	asset_error = "the file changed on disk";
	const cmd::result failed = call("editor.save_to_asset", asset_args(link));
	BOOST_TEST(failed.code == cmd::codes::failed);
	BOOST_TEST(failed.error == "the file changed on disk");
	edt::document& asset_doc = documents.adopt(std::make_unique<stub_document>("Asset", res::tag::make("a.desc")));
	documents.link_asset(asset_doc.id());
	BOOST_TEST(call("editor.save_to_asset", asset_args(asset_doc.id())).code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.save_to_asset", R"({"document":987654})").code == cmd::codes::not_found);
	BOOST_TEST(asset_saves == 0);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_MakesTheFile_AndAnswersWhichOne)
{
	const edt::document_id link = dirty_link();
	const cmd::result saved = call("editor.save_as_new", new_args(link));
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(saved.value.at("created").as_string() == "res://materials/face2.mat.desc");
	BOOST_TEST(new_saves == 1);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_BadNames_BlockersAndFailures_AreCoded)
{
	const edt::document_id link = dirty_link();
	BOOST_TEST(call("editor.save_as_new", R"({"document":)" + std::to_string(link) + R"(,"folder":"materials"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.save_as_new", new_args(link, "a\\\\b")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.save_as_new", new_args(link, "")).code == cmd::codes::invalid_args);
	new_blocker = "a project migration runs";
	BOOST_TEST(call("editor.save_as_new", new_args(link)).code == "disabled");
	new_blocker.reset();
	new_error = "there is a file of that name";
	const cmd::result failed = call("editor.save_as_new", new_args(link));
	BOOST_TEST(failed.code == cmd::codes::failed);
	BOOST_TEST(failed.error == "there is a file of that name");
	BOOST_TEST(new_saves == 0);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_ANameThatCannotBe_IsInvalidArgs_NotAFailedWrite_AndNothingIsWritten)
{
	const edt::document_id link = dirty_link();
	name_problem = "there is a file of that name in the engine's layer";
	const cmd::result refused = call("editor.save_as_new", new_args(link));
	BOOST_TEST(refused.code == cmd::codes::invalid_args);
	BOOST_TEST(refused.error == name_problem);
	BOOST_TEST(new_saves == 0);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_APlaceOutsideRes_OrANameWithAFolder_IsInvalidArgs)
{
	const edt::document_id link = dirty_link();
	for (const char* folder : { "..", "a/../b", "/abs", "C:/x", "a//b", "a/", "." }) {
		const std::string args = R"({"document":)" + std::to_string(link) + R"(,"folder":")" + folder + R"(","name":"x"})";
		BOOST_TEST(call("editor.save_as_new", args).code == cmd::codes::invalid_args, folder);
	}
	for (const char* name : { "a/b", "..", "." }) {
		BOOST_TEST(call("editor.save_as_new", new_args(link, name)).code == cmd::codes::invalid_args, name);
	}
	BOOST_TEST(call("editor.save_as_new", R"({"document":)" + std::to_string(link) + R"(,"folder":"","name":"x"})").ok);
	BOOST_TEST(new_saves == 1);
}

// A half-done save says what was done: the file is there, or the node still has its old record, and the agent is told which file.
BOOST_AUTO_TEST_CASE(APartialSave_AnswersWhatWasDone_NotABareFailure)
{
	const edt::document_id link = dirty_link();
	new_partial = true;
	new_error = "res://materials/face2.mat.desc was made, but the node was not changed: Play runs";
	const cmd::result as_new = call("editor.save_as_new", new_args(link));
	BOOST_TEST(as_new.code == cmd::codes::failed);
	BOOST_REQUIRE(as_new.value.is_object());
	BOOST_TEST(as_new.value.at("partial").as_bool());
	BOOST_TEST(!as_new.value.at("saved").as_bool());
	BOOST_TEST(as_new.value.at("created").as_string() == "res://materials/face2.mat.desc");

	asset_error = "res://materials/face.mat.desc was written, but the node was not changed: Play runs";
	asset_file_written = true;
	const cmd::result to_asset = call("editor.save_to_asset", asset_args(link));
	BOOST_TEST(to_asset.code == cmd::codes::failed);
	BOOST_REQUIRE(to_asset.value.is_object());
	BOOST_TEST(to_asset.value.at("partial").as_bool());
	BOOST_TEST(!to_asset.value.at("saved").as_bool());
	BOOST_TEST(to_asset.value.at("asset").as_string() == "res://materials/face.mat.desc");
}

// The save went through and only the window could not read the record again: the node is changed, so `saved` is true.
BOOST_AUTO_TEST_CASE(AWindowThatCouldNotReadAgain_IsPartialButSaved)
{
	const edt::document_id link = dirty_link();
	asset_error = "saved, but the window could not read the record again: the record is gone";
	asset_file_written = true;
	asset_node_changed = true;
	const cmd::result to_asset = call("editor.save_to_asset", asset_args(link));
	BOOST_TEST(to_asset.code == cmd::codes::failed);
	BOOST_REQUIRE(to_asset.value.is_object());
	BOOST_TEST(to_asset.value.at("partial").as_bool());
	BOOST_TEST(to_asset.value.at("saved").as_bool());
}

BOOST_AUTO_TEST_CASE(AFailureBeforeAnyFile_IsABareFailure)
{
	const edt::document_id link = dirty_link();
	asset_error = "the file cannot be opened";
	const cmd::result to_asset = call("editor.save_to_asset", asset_args(link));
	BOOST_TEST(to_asset.code == cmd::codes::failed);
	BOOST_TEST((!to_asset.value.is_object() || !to_asset.value.as_object().contains("partial")));
}

// The number of users is part of what the person was shown: a count that changed since is another question.
BOOST_AUTO_TEST_CASE(TheUsersCount_IsPartOfWhatWasShown)
{
	const edt::document_id link = dirty_link();
	const cmd::command_desc* to_asset = registry.find("editor.save_to_asset");
	users = 2;
	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(link))).has_value());
	users = 9;
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link))).code == cmd::codes::stale);
	users.reset();
	BOOST_REQUIRE(to_asset->describe(agent_call(asset_args(link), "t2")).has_value());
	BOOST_TEST(to_asset->invoke(agent_call(asset_args(link), "t2")).ok);
}

BOOST_AUTO_TEST_CASE(WithoutThePortsOfTheSaves_TheyAreNotOpenable)
{
	cmd::command_registry bare;
	std::vector<edt::registration> kept;
	edt::register_nested_edit_commands(bare, edt::nested_edit_ports{ .documents = documents }, kept);
	const edt::document_id link = dirty_link();
	BOOST_TEST(bare.invoke("editor.save_to_asset", json::parse(asset_args(link)), cmd::origin::ui()).code == "not_openable");
	BOOST_TEST(bare.invoke("editor.save_as_new", json::parse(new_args(link)), cmd::origin::ui()).code == "not_openable");
}

BOOST_AUTO_TEST_CASE(WithoutADocumentKindThatOpensAsAnInstance_TheCallIsNotOpenable)
{
	cmd::command_registry bare;
	std::vector<edt::registration> kept;
	edt::register_nested_edit_commands(bare, edt::nested_edit_ports{ documents, {}, {} }, kept);
	const cmd::result result = bare.invoke("editor.open",
		json::parse(R"({"source":"res://m.mat.desc","context":{"kind":"instance","parent":)" + std::to_string(level()) + R"(,"anchor":"a"}})"), cmd::origin::ui());
	BOOST_TEST(result.code == "not_openable");
	BOOST_TEST(bare.invoke("editor.open", json::parse(R"({"source":"res://m.mat.desc"})"), cmd::origin::ui()).code == "not_openable");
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
	BOOST_TEST(!open->mutates, "the registry refuses a mutating command in the category read");
}

// The contract of the decision about windows: an agent's open adds a document and leaves the person's focus where it was.
BOOST_AUTO_TEST_CASE(OpeningAFile_DoesNotChangeTheActiveDocument)
{
	const edt::document_id active_before = documents.active()->id();
	const cmd::result opened = call("editor.open", R"({"source":"res://m.mat.desc"})");
	BOOST_REQUIRE(opened.ok);
	BOOST_TEST(documents.active()->id() == active_before);
	BOOST_TEST(opened.value.at("document").to_number<std::int64_t>() != static_cast<std::int64_t>(active_before));

	const cmd::result instance = call("editor.open",
		R"({"source":"res://n.mat.desc","context":{"kind":"instance","parent":)" + std::to_string(level()) + R"(,"anchor":"a"}})");
	BOOST_REQUIRE(instance.ok);
	BOOST_TEST(documents.active()->id() == active_before);
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotThere_ABrokenOne_AndAnOpenerThatRefuses_AreCoded)
{
	outcome = { edt::open_outcome::code::not_found, "there is no such file in the project" };
	BOOST_TEST(call("editor.open", R"({"source":"res://gone.mat.desc"})").code == cmd::codes::not_found);
	outcome = { edt::open_outcome::code::failed, "the file did not open as a data document (see the log)" };
	const cmd::result broken = call("editor.open", R"({"source":"res://broken.mat.desc"})");
	BOOST_TEST(broken.code == cmd::codes::failed);
	BOOST_TEST(!broken.error.empty());
	outcome = { edt::open_outcome::code::not_openable, "a window of its own" };
	BOOST_TEST(call("editor.open", R"({"source":"res://a.prefab.desc"})").code == "not_openable");
	outcome = { edt::open_outcome::code::opened, {} };
}

BOOST_AUTO_TEST_CASE(WhilePlayRuns_NothingNewIsOpened_AnOpenFileIsStillReturned)
{
	const cmd::result first = call("editor.open", R"({"source":"res://m.mat.desc"})");
	BOOST_REQUIRE(first.ok);
	lock = "Play is running";
	BOOST_TEST(call("editor.open", R"({"source":"res://other.mat.desc"})").code == "locked");
	BOOST_TEST(call("editor.open", std::string(R"({"source":"res://x.mat.desc","context":{"kind":"instance","parent":)") + std::to_string(level()) + R"(,"anchor":"a"}})").code == "locked");
	BOOST_TEST(call("editor.open", R"({"source":"res://m.mat.desc"})").ok);
}

BOOST_AUTO_TEST_CASE(PathsThatLeaveRes_AreInvalidArgs)
{
	for (const char* source : { "res://../x.desc", "res://a/../x.desc", "res://./x.desc", "res://", "res://a//b.desc", "res://a\\b.desc" }) {
		BOOST_TEST_CONTEXT(source) {
			json::object args{ { "source", source } };
			BOOST_TEST(registry.invoke("editor.open", args, cmd::origin::ui()).code == cmd::codes::invalid_args);
		}
	}
	BOOST_TEST(call("editor.open", std::string(R"({"source":"res://)") + std::string(600, 'a') + R"(.desc"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", "{\"source\":\"res://a\\u0001.desc\"}").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.desc","context":"asset"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":"res://m.desc","context":[]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.open", R"({"source":5})").code == cmd::codes::invalid_args);
	BOOST_TEST(opened_by_asset == 0);
}

BOOST_AUTO_TEST_CASE(TheChainOfADocumentThatIsNotThere_OrClosed_IsNotFound_AndZeroIsInvalid)
{
	BOOST_TEST(call("editor.chain", R"({"document":0})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("editor.chain", R"({"document":-3})").code == cmd::codes::invalid_args);
	const edt::document_id gone = documents.open_instance(std::make_unique<stub_document>("Gone", res::tag::null), level(), "x");
	documents.close(gone);
	BOOST_TEST(call("editor.chain", "{\"document\":" + std::to_string(gone) + "}").code == cmd::codes::not_found);
}

BOOST_AUTO_TEST_CASE(AnOrphanLink_IsInTheChainAsAnOrphan_AndTheAnswerPassesItsSchema)
{
	const edt::document_id link = documents.open_instance(std::make_unique<stub_document>("Face", res::tag::null), level(), "a");
	BOOST_REQUIRE(documents.make_orphan(link, edt::orphan_reason::anchor_gone));
	const cmd::result chain = call("editor.chain", "{\"document\":" + std::to_string(link) + "}");
	BOOST_REQUIRE_MESSAGE(chain.ok, chain.error);
	BOOST_TEST(chain.value.at("links").as_array().back().at("link").at("kind").as_string() == "orphan");
}

BOOST_AUTO_TEST_CASE(TheChainHasAsManyLinksAsThereAreLevels_RootFirst)
{
	const edt::document_id a = documents.open_instance(std::make_unique<stub_document>("A", res::tag::null), level(), "a");
	const edt::document_id b = documents.open_instance(std::make_unique<stub_document>("B", res::tag::null), a, "b");
	const edt::document_id c = documents.open_instance(std::make_unique<stub_document>("C", res::tag::null), b, "c");
	const cmd::result chain = call("editor.chain", "{\"document\":" + std::to_string(c) + "}");
	BOOST_REQUIRE(chain.ok);
	const auto& links = chain.value.at("links").as_array();
	BOOST_REQUIRE(links.size() == 4);
	const std::vector<edt::document_id> expected{ level(), a, b, c };
	for (std::size_t i = 0; i < links.size(); ++i) {
		BOOST_TEST(links[i].at("document").to_number<std::int64_t>() == static_cast<std::int64_t>(expected[i]));
	}
	BOOST_TEST(links[3].at("link").at("anchor").as_string() == "c");
}

// The agent's edit of the level, made as the commands make it: a group of the agent's origin, then read back by editor.chain.
BOOST_AUTO_TEST_CASE(AnEditMadeByTheAgent_IsMarkedChangedByAgent_InTheChain)
{
	const auto agent = cmd::origin::agent("s1");
	const auto group = scene.history().begin_group("Agent session", agent);
	{
		edt::edit_origin_scope scope(scene, agent);
		scene.world_descs[0].get_root().children[0].name = "renamed by the agent";
		scene.commit("rename");
	}
	scene.history().end_group(group);
	const cmd::result chain = registry.invoke("editor.chain", json::object{}, agent);
	BOOST_REQUIRE(chain.ok);
	BOOST_TEST(chain.value.at("links").as_array().back().at("changed_by_agent").as_bool());
}

// Absolute paths in what an agent reads are hidden (#935); the person reads the text as it is.
BOOST_AUTO_TEST_CASE(ATitleWithAnAbsolutePath_IsHiddenForTheAgent_NotForThePerson)
{
	cmd::log_read_filter filter;
	filter.visible = [](std::string_view, const cmd::origin&) { return true; };
	filter.redact = [](std::string_view text, const cmd::origin& from) {
		return from.kind == cmd::origin_kind::ui ? std::string(text) : std::string("<path>");
	};
	cmd::command_registry filtered;
	std::vector<edt::registration> kept;
	edt::register_nested_edit_commands(filtered, edt::nested_edit_ports{ .documents = documents, .log_filter = &filter }, kept);
	const edt::document_id link = documents.open_instance(std::make_unique<stub_document>("C:\\Users\\me\\secret.desc", res::tag::null), level(), "p");
	const std::string args = "{\"document\":" + std::to_string(link) + "}";
	const cmd::result agent_answer = filtered.invoke("editor.chain", json::parse(args), cmd::origin::agent("s1"));
	BOOST_REQUIRE(agent_answer.ok);
	BOOST_TEST(agent_answer.value.at("links").as_array().back().at("title").as_string() == "<path>");
	const cmd::result person_answer = filtered.invoke("editor.chain", json::parse(args), cmd::origin::ui());
	BOOST_TEST(person_answer.value.at("links").as_array().back().at("title").as_string() == "C:\\Users\\me\\secret.desc");
}

BOOST_AUTO_TEST_CASE(EachKindOpensForAnAgentByItsQuietWay_ViewersAndModuleKindsDoNot)
{
	const auto decide = [](std::string_view path, std::string_view kind, bool exists = true,
		const std::string& lock = {}, bool lower_layer = false) {
		return edt::decide_agent_open(res::tag::make(path), kind, exists, lock, lower_layer);
	};
	const auto opens_by = [&decide](std::string_view path, std::string_view kind, edt::agent_open_route route) {
		const edt::open_decision decision = decide(path, kind);
		return decision.status == edt::open_status::open_it && decision.route == route;
	};
	BOOST_TEST(opens_by("a.mat.desc", "material_desc", edt::agent_open_route::data));
	BOOST_TEST(opens_by("a.shader.desc", "shader_desc", edt::agent_open_route::data));
	BOOST_TEST(opens_by("a.thing.desc", "", edt::agent_open_route::data));
	BOOST_TEST(opens_by("a.txm.desc", "texture_2d_desc", edt::agent_open_route::data));
	BOOST_TEST(opens_by("a.sound.desc", "sound_desc", edt::agent_open_route::data));
	BOOST_TEST(opens_by("a.prefab.desc", "prefab", edt::agent_open_route::prefab));
	BOOST_TEST(opens_by("a.poly.desc", "poly", edt::agent_open_route::mesh));
	BOOST_TEST(opens_by("a.geom.desc", "mesh", edt::agent_open_route::mesh));
	BOOST_TEST(opens_by("a.frag", "shader_source.frag", edt::agent_open_route::shader_source));

	const edt::open_decision lower_texture = decide("a.txm.desc", "texture_2d_desc", true, {}, true);
	BOOST_TEST((lower_texture.status == edt::open_status::not_openable));
	BOOST_TEST(lower_texture.why.find("viewer") != std::string::npos);
	const edt::open_decision picture = decide("a.png", "picture.png");
	BOOST_TEST((picture.status == edt::open_status::not_openable));
	BOOST_TEST(picture.why.find("viewer") != std::string::npos);
	const edt::open_decision sound_file = decide("a.wav", "sound.wav");
	BOOST_TEST((sound_file.status == edt::open_status::not_openable));
	BOOST_TEST(sound_file.why.find("viewer") != std::string::npos);
	const edt::open_decision module_kind = decide("a.custom.desc", "a_module_kind");
	BOOST_TEST((module_kind.status == edt::open_status::not_openable));
	BOOST_TEST(module_kind.why.find("module") != std::string::npos);
	BOOST_TEST((decide("a.glsl", "").status == edt::open_status::not_openable));
	BOOST_TEST((decide("a.prefab.desc", "prefab", false).status == edt::open_status::not_found));
	BOOST_TEST((decide("a.prefab.desc", "prefab", true, "Play is running").status == edt::open_status::locked));
}

BOOST_AUTO_TEST_CASE(APrefabStillLoading_AnswersLoading_WithTheSource)
{
	outcome = edt::open_outcome{ edt::open_outcome::code::loading, {} };
	const cmd::result answer = call("editor.open", R"({"source":"res://props/crate.prefab.desc"})");
	BOOST_REQUIRE(answer.ok);
	BOOST_TEST(answer.value.at("loading").as_bool());
	BOOST_TEST(!answer.value.at("opened").as_bool());
	BOOST_TEST(answer.value.at("source").as_string() == "res://props/crate.prefab.desc");
	BOOST_TEST(!answer.value.as_object().contains("document"));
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

BOOST_FIXTURE_TEST_CASE(AParentGenerationThatWentBackOrChangedByAReopen_IsSeenToo, follower_fixture)
{
	parent_doc().m_generation = 9;
	BOOST_TEST(follower.tick() == 1u);
	parent_doc().m_generation = 2;
	BOOST_TEST(follower.tick() == 1u);
	BOOST_TEST(follower.tick() == 0u);

	documents.close(parent);
	BOOST_TEST(follower.tick() == 0u);
	BOOST_TEST(follower.size() == 0u);
	const edt::document_id reopened = documents.adopt(std::make_unique<stub_document>("Parent", res::tag::make("p.desc"))).id();
	BOOST_TEST(reopened != parent);
	BOOST_TEST(follower.tick() == 0u);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct gated_nested_fixture : nested_fixture
{
	test_util::temp_dir dir{ "edt_nested_edit_commands" };
	ds::task_system tasks{ test_util::manual_tasks() };
	std::chrono::steady_clock::time_point current{};
	std::unique_ptr<edt::agent_access> access;
	std::vector<cmd::result> finished;

	gated_nested_fixture()
	{
		access = std::make_unique<edt::agent_access>(registry, dir.path() / ".snk" / "agent_policy.json", dir.path() / "personal.json",
			[this] { return current; });
		access->set_questions_routed(true);
		access->set_person_present(true);
	}

	~gated_nested_fixture() { access->confirmations().cancel_all("the test ends"); }

	void ask(std::string_view id, std::string args)
	{
		cmd::call request;
		request.args = json::parse(args);
		request.from = cmd::origin::agent("s1");
		access->confirmations().invoke(id, std::move(request), [this](cmd::result outcome) { finished.push_back(std::move(outcome)); });
	}
};

}

BOOST_AUTO_TEST_SUITE(EdtNestedEditSavesPolicy)

BOOST_FIXTURE_TEST_CASE(ASaveIntoTheAsset_AsksThePerson_AndAllowForTheSessionIsNotOffered, gated_nested_fixture)
{
	const edt::document_id link = dirty_link();
	ask("editor.save_to_asset", R"({"document":)" + std::to_string(link) + "}");
	BOOST_TEST(finished.empty());
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	BOOST_TEST(!access->confirmations().pending().front().can_grant_session);
	BOOST_TEST(asset_saves == 0);

	test_util::show_confirmations_and_wait(access->confirmations(), current);
	access->confirmations().answer(access->confirmations().pending().front().id, edt::confirmation_answer::allow_once);
	access->confirmations().tick();
	tasks.drain_main(std::chrono::hours(1));
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().ok);
	BOOST_TEST(asset_saves == 1);
}

BOOST_FIXTURE_TEST_CASE(ASaveAsNew_AsksThePerson_AndAllowForTheSessionIsNotOffered, gated_nested_fixture)
{
	const edt::document_id link = dirty_link();
	ask("editor.save_as_new", R"({"document":)" + std::to_string(link) + R"(,"folder":"materials","name":"face2"})");
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	BOOST_TEST(!access->confirmations().pending().front().can_grant_session);
	BOOST_TEST(new_saves == 0);
}

BOOST_FIXTURE_TEST_CASE(AQuestionAboutALinkThatIsNotThere_IsNeverAsked, gated_nested_fixture)
{
	ask("editor.save_to_asset", R"({"document":987654})");
	BOOST_TEST(access->confirmations().pending().empty());
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(!finished.front().ok);
	BOOST_TEST(asset_saves == 0);
}

BOOST_AUTO_TEST_SUITE_END()
