#include <boost/test/unit_test.hpp>
#include "edt_asset_database.h"
#include "edt_asset_usages.h"
#include "edt_data_document_view.h"
#include "edt_document_toolbar_model.h"
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The top toolbar of an editor window (EPIC-82 section 7, #1404): its buttons per context, why one is off, the
// question before "Save to asset", and the usage count that feeds it without blocking the window.
namespace {

edt::toolbar_button button_of(const edt::toolbar_state& state, edt::toolbar_button_id id)
{
	const edt::toolbar_button* found = edt::find_button(state, id);
	BOOST_REQUIRE(found != nullptr);
	return *found;
}

std::vector<edt::toolbar_button_id> ids_of(const edt::toolbar_state& state)
{
	std::vector<edt::toolbar_button_id> out;
	for (const edt::toolbar_button& button : state.buttons) out.push_back(button.id);
	return out;
}

edt::toolbar_inputs dirty_inputs(edt::toolbar_context context)
{
	edt::toolbar_inputs inputs;
	inputs.context = context;
	inputs.dirty = true;
	return inputs;
}

edt::asset_record record(std::string_view path, std::optional<std::string_view> guid,
	std::vector<edt::raw_reference> refs)
{
	edt::asset_record out;
	out.path = res::tag{ std::string(path) };
	if (guid) out.id = res::asset_id_from_text(*guid);
	out.references = std::make_shared<const std::vector<edt::raw_reference>>(std::move(refs));
	return out;
}

edt::raw_reference reference_to(std::string_view path, std::optional<std::string_view> guid = std::nullopt)
{
	edt::raw_reference out;
	out.json_pointer = "/material";
	out.path = std::string(path);
	if (guid) out.guid = res::asset_id_from_text(*guid);
	return out;
}

constexpr std::string_view k_face_guid = "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f";
constexpr std::string_view k_other_guid = "5b1d2e3f-4a5b-4c6d-8e7f-0a1b2c3d4e5f";

}

BOOST_AUTO_TEST_SUITE(EdtDocumentToolbar)

BOOST_AUTO_TEST_CASE(TheDefaultButton_IsSave_SaveToInstance_SaveAsNew_PerContext)
{
	using enum edt::toolbar_button_id;
	const edt::toolbar_state asset_state = edt::toolbar_state_of(dirty_inputs(edt::toolbar_context::asset));
	const edt::toolbar_state instance_state = edt::toolbar_state_of(dirty_inputs(edt::toolbar_context::instance));
	const edt::toolbar_state orphan_state = edt::toolbar_state_of(dirty_inputs(edt::toolbar_context::orphan));
	const edt::toolbar_button* asset = edt::default_button(asset_state);
	const edt::toolbar_button* instance = edt::default_button(instance_state);
	const edt::toolbar_button* orphan = edt::default_button(orphan_state);
	BOOST_REQUIRE(asset != nullptr);
	BOOST_REQUIRE(instance != nullptr);
	BOOST_REQUIRE(orphan != nullptr);
	BOOST_TEST((asset->id == save));
	BOOST_TEST((instance->id == save_to_instance));
	BOOST_TEST((orphan->id == save_as_new));
	BOOST_TEST(asset->enabled);
}

BOOST_AUTO_TEST_CASE(TheAssetContext_HasOnlySaveAndRevert)
{
	using enum edt::toolbar_button_id;
	const edt::toolbar_state state = edt::toolbar_state_of(dirty_inputs(edt::toolbar_context::asset));
	BOOST_TEST((ids_of(state) == std::vector<edt::toolbar_button_id>{ save, revert }));
	BOOST_TEST(button_of(state, save).label == "Save");
	BOOST_TEST(button_of(state, revert).enabled);
}

BOOST_AUTO_TEST_CASE(TheInstanceContext_HasItsFourButtons)
{
	using enum edt::toolbar_button_id;
	const edt::toolbar_state state = edt::toolbar_state_of(dirty_inputs(edt::toolbar_context::instance));
	const std::vector<edt::toolbar_button_id> expected{ save_to_instance, save_to_asset, save_as_new, revert };
	BOOST_TEST((ids_of(state) == expected));
	BOOST_TEST(button_of(state, save_as_new).label == "Save as new...");
}

BOOST_AUTO_TEST_CASE(AnOrphan_HasOnlySaveAsNewAndDiscard)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs inputs = dirty_inputs(edt::toolbar_context::orphan);
	inputs.source_write_blocker = "a lower layer";
	inputs.parent_write_blocker = "the parent is gone";
	const edt::toolbar_state state = edt::toolbar_state_of(inputs);
	BOOST_TEST((ids_of(state) == std::vector<edt::toolbar_button_id>{ save_as_new, discard }));
	BOOST_TEST(button_of(state, save_as_new).enabled);
	BOOST_TEST(button_of(state, discard).enabled);
}

BOOST_AUTO_TEST_CASE(ButtonsNotOffered_AreNotShown_AndAnOrphanWithoutSaveAsNew_HasDiscardAndNoDefault)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs instance = dirty_inputs(edt::toolbar_context::instance);
	instance.offers_save_to_asset = false;
	instance.offers_save_as_new = false;
	const edt::toolbar_state instance_state = edt::toolbar_state_of(instance);
	BOOST_TEST((ids_of(instance_state) == std::vector<edt::toolbar_button_id>{ save_to_instance, revert }));
	const edt::toolbar_button* instance_default = edt::default_button(instance_state);
	BOOST_REQUIRE(instance_default != nullptr);
	BOOST_TEST((instance_default->id == save_to_instance));

	edt::toolbar_inputs orphan = dirty_inputs(edt::toolbar_context::orphan);
	orphan.offers_save_as_new = false;
	const edt::toolbar_state orphan_state = edt::toolbar_state_of(orphan);
	BOOST_TEST((ids_of(orphan_state) == std::vector<edt::toolbar_button_id>{ discard }));
	BOOST_TEST(edt::default_button(orphan_state) == nullptr);
}

BOOST_AUTO_TEST_CASE(EachReason_ShowsInTheHint_OfAButtonThatIsOff)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs clean;
	const edt::toolbar_state nothing = edt::toolbar_state_of(clean);
	BOOST_TEST(!button_of(nothing, save).enabled);
	BOOST_TEST(button_of(nothing, save).hint == "no unsaved changes");
	BOOST_TEST(!button_of(nothing, revert).enabled);

	edt::toolbar_inputs locked = dirty_inputs(edt::toolbar_context::asset);
	locked.edits_locked = "Play is running";
	const edt::toolbar_state in_play = edt::toolbar_state_of(locked);
	BOOST_TEST(button_of(in_play, save).hint == "Play is running");
	BOOST_TEST(button_of(in_play, revert).hint == "Play is running");

	edt::toolbar_inputs blocked = dirty_inputs(edt::toolbar_context::asset);
	blocked.source_write_blocker = "the file belongs to a lower layer";
	const edt::toolbar_state lower = edt::toolbar_state_of(blocked);
	BOOST_TEST(!button_of(lower, save).enabled);
	BOOST_TEST(button_of(lower, save).hint == "the file belongs to a lower layer");
	BOOST_TEST(button_of(lower, revert).enabled);

	edt::toolbar_inputs parent = dirty_inputs(edt::toolbar_context::instance);
	parent.parent_write_blocker = "the level is loading";
	parent.project_write_blocker = "a migration runs";
	const edt::toolbar_state instance = edt::toolbar_state_of(parent);
	BOOST_TEST(button_of(instance, save_to_instance).hint == "the level is loading");
	BOOST_TEST(button_of(instance, save_to_asset).enabled);
	BOOST_TEST(button_of(instance, save_as_new).hint == "a migration runs");
}

BOOST_AUTO_TEST_CASE(Play_GoesBeforeTheWriteBlocker_AndTheBlockerBeforeNoChanges)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs inputs;
	inputs.edits_locked = "Play is running";
	inputs.source_write_blocker = "the file changed on disk";
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save).hint == "Play is running");
	inputs.edits_locked.reset();
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save).hint == "the file changed on disk");
	inputs.source_write_blocker.reset();
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save).hint == "no unsaved changes");
}

BOOST_AUTO_TEST_CASE(AnOutdatedFile_CanBeSaved_WithoutAnEdit_ButNotReverted)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs inputs;
	inputs.outdated = true;
	const edt::toolbar_state state = edt::toolbar_state_of(inputs);
	BOOST_TEST(button_of(state, save).enabled);
	BOOST_TEST(!button_of(state, revert).enabled);
}

BOOST_AUTO_TEST_CASE(WhileTheUsersAreCounted_SaveToAsset_SaysDots_AndStaysOn)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs inputs = dirty_inputs(edt::toolbar_context::instance);
	inputs.usages.state = edt::usages_state::counting;
	const edt::toolbar_button counting = button_of(edt::toolbar_state_of(inputs), save_to_asset);
	BOOST_TEST(counting.label == "Save to asset (...)");
	BOOST_TEST(counting.enabled);

	inputs.usages = edt::toolbar_usages{ edt::usages_state::ready, 3, {} };
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_to_asset).label == "Save to asset (3 users)");
	inputs.usages.count = 1;
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_to_asset).label == "Save to asset (1 user)");
	inputs.usages.state = edt::usages_state::unknown;
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_to_asset).label == "Save to asset");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfOneUser_AsksNothing)
{
	const std::vector<std::string> files{ "res://levels/a.level.desc" };
	BOOST_TEST(!edt::save_to_asset_question("res://face.mat.desc", 1, files).has_value());
	BOOST_TEST(!edt::save_to_asset_question("res://face.mat.desc", 0, {}).has_value());
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfSevenUsers_NamesFive_AndTwoMore)
{
	const std::vector<std::string> files{ "res://f1.desc", "res://f2.desc", "res://f3.desc", "res://f4.desc",
		"res://f5.desc", "res://f6.desc", "res://f7.desc" };
	const std::optional<std::string> question = edt::save_to_asset_question("res://face.mat.desc", 7, files);
	BOOST_REQUIRE(question.has_value());
	for (int i = 1; i <= 5; ++i) {
		BOOST_TEST(question->find("res://f" + std::to_string(i) + ".desc") != std::string::npos);
	}
	BOOST_TEST(question->find("res://f6.desc") == std::string::npos);
	BOOST_TEST(question->find("and 2 more") != std::string::npos);
	BOOST_TEST(question->find("all 7 files") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheDataWindow_SavesThroughTheModel_AsItDidBefore)
{
	using enum edt::toolbar_button_id;
	edt::data_document_status status;
	status.can_save = true;
	BOOST_TEST(!button_of(edt::toolbar_state_of(edt::data_document_toolbar_inputs(status)), save).enabled);

	status.dirty = true;
	const edt::toolbar_state dirty = edt::toolbar_state_of(edt::data_document_toolbar_inputs(status));
	BOOST_TEST((ids_of(dirty) == std::vector<edt::toolbar_button_id>{ save, revert }));
	BOOST_TEST(edt::default_button(dirty)->enabled);

	// A file changed on disk keeps Save on: Save is what asks Reload / Overwrite.
	status.changed_on_disk = true;
	BOOST_TEST(button_of(edt::toolbar_state_of(edt::data_document_toolbar_inputs(status)), save).enabled);

	const edt::toolbar_state migrating =
		edt::toolbar_state_of(edt::data_document_toolbar_inputs(status, std::string("a migration runs")));
	BOOST_TEST(!button_of(migrating, save).enabled);
	BOOST_TEST(button_of(migrating, save).hint == "a migration runs");

	status.can_save = false;
	BOOST_TEST(!button_of(edt::toolbar_state_of(edt::data_document_toolbar_inputs(status)), save).enabled);
}

BOOST_AUTO_TEST_CASE(UsageFiles_FollowFindUsagesRule_GuidFirst_ThenPath)
{
	std::map<std::string, edt::asset_record> records;
	const auto add = [&records](edt::asset_record made) {
		const std::string key = made.path.string();
		records.emplace(key, std::move(made));
	};
	add(record("res://face.mat.desc", k_face_guid, {}));
	add(record("res://other.mat.desc", k_other_guid, {}));
	add(record("res://by_path.desc", std::nullopt, { reference_to("res://face.mat.desc") }));
	add(record("res://by_guid.desc", std::nullopt, { reference_to("res://old_name.mat.desc", k_face_guid) }));
	// A guid another file holds names that file, whatever its path says.
	add(record("res://foreign.desc", std::nullopt, { reference_to("res://face.mat.desc", k_other_guid) }));
	add(record("res://twice.desc", std::nullopt,
		{ reference_to("res://face.mat.desc"), reference_to("res://face.mat.desc") }));
	add(record("res://web.desc", std::nullopt, { reference_to("https://face.mat.desc") }));

	const std::vector<std::string> files = edt::usage_files_in(records, false, res::tag{ "res://face.mat.desc" });
	BOOST_TEST((files == std::vector<std::string>{ "res://by_guid.desc", "res://by_path.desc", "res://twice.desc" }));
}

struct answers_rig
{
	using done_fn = std::function<void(std::optional<edt::usage_answer>)>;
	edt::usage_answers answers{ [this](const res::tag& asset, done_fn done) {
		asked.push_back(std::string(asset.view()));
		pending.push_back(std::move(done));
	} };
	std::vector<std::string> asked;
	std::vector<done_fn> pending;
};

edt::usage_answer counted(std::size_t count)
{
	edt::usage_answer out;
	out.count = count;
	return out;
}

BOOST_AUTO_TEST_CASE(UsageAnswers_AreNotReady_WhileCounting_ThenReady_AndCountedAgainForANewRevision)
{
	answers_rig rig;
	const res::tag face{ "res://face.mat.desc" };

	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(rig.answers.started() == 1u);

	rig.pending.front()(counted(7));
	const edt::usage_answer ready = rig.answers.get(face, 1, true);
	BOOST_TEST(ready.ready);
	BOOST_TEST(ready.count == 7u);
	BOOST_TEST(rig.answers.started() == 1u);

	// The database moved: the old count is not given, a new one starts.
	BOOST_TEST(!rig.answers.get(face, 2, true).ready);
	BOOST_TEST(rig.answers.started() == 2u);
	rig.pending.back()(counted(2));
	BOOST_TEST(rig.answers.get(face, 2, true).count == 2u);
}

BOOST_AUTO_TEST_CASE(UsageAnswers_StartNoSecondCount_WhileOneRuns_AndCountOnceMoreForTheNewestRevision)
{
	answers_rig rig;
	const res::tag face{ "res://face.mat.desc" };
	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(!rig.answers.get(face, 2, true).ready);
	BOOST_TEST(!rig.answers.get(face, 3, true).ready);
	BOOST_TEST(rig.answers.started() == 1u);

	// The count of revision 1 ends: it is not the answer of 3, and 3 is counted once.
	rig.pending.front()(counted(4));
	BOOST_TEST(rig.answers.started() == 2u);
	BOOST_TEST(!rig.answers.get(face, 3, true).ready);
	BOOST_TEST(rig.answers.started() == 2u);
	rig.pending.back()(counted(5));
	const edt::usage_answer now = rig.answers.get(face, 3, true);
	BOOST_TEST(now.ready);
	BOOST_TEST(now.count == 5u);
}

BOOST_AUTO_TEST_CASE(UsageAnswers_OfADatabaseStillReading_AreCountedAgainOnceItIsComplete)
{
	answers_rig rig;
	const res::tag face{ "res://face.mat.desc" };
	BOOST_TEST(!rig.answers.get(face, 1, false).ready);
	rig.pending.front()(counted(1));
	BOOST_TEST(rig.answers.get(face, 1, false).ready);
	BOOST_TEST(rig.answers.started() == 1u);

	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(rig.answers.started() == 2u);
	rig.pending.back()(counted(3));
	BOOST_TEST(rig.answers.get(face, 1, true).count == 3u);
}

BOOST_AUTO_TEST_CASE(AFailedCount_IsNotStartedAgainForTheSameRevision_ButIsForTheNextOne)
{
	answers_rig rig;
	const res::tag face{ "res://face.mat.desc" };
	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	rig.pending.front()(std::nullopt);
	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(rig.answers.started() == 1u);

	BOOST_TEST(!rig.answers.get(face, 2, true).ready);
	BOOST_TEST(rig.answers.started() == 2u);
	rig.pending.back()(counted(6));
	BOOST_TEST(rig.answers.get(face, 2, true).count == 6u);
}

BOOST_AUTO_TEST_CASE(ACountThatFailsWhileTheRevisionMoves_IsStartedAgainForTheNewest)
{
	answers_rig rig;
	const res::tag face{ "res://face.mat.desc" };
	BOOST_TEST(!rig.answers.get(face, 1, true).ready);
	BOOST_TEST(!rig.answers.get(face, 2, true).ready);
	rig.pending.front()(std::nullopt);
	BOOST_TEST(rig.answers.started() == 2u);
	rig.pending.back()(counted(1));
	BOOST_TEST(rig.answers.get(face, 2, true).ready);
}

BOOST_AUTO_TEST_CASE(UsageAnswers_KeepTheNewestAssetsOnly)
{
	answers_rig rig;
	for (std::size_t i = 0; i < edt::usage_answers::k_max_entries + 10; ++i) {
		static_cast<void>(rig.answers.get(res::tag{ "res://m" + std::to_string(i) + ".desc" }, 1, true));
	}
	BOOST_TEST(rig.answers.size() == edt::usage_answers::k_max_entries);
	// The first asset was dropped: asking it again starts a new count.
	const std::size_t before = rig.answers.started();
	static_cast<void>(rig.answers.get(res::tag{ "res://m0.desc" }, 1, true));
	BOOST_TEST(rig.answers.started() == before + 1);
	BOOST_TEST(rig.answers.size() == edt::usage_answers::k_max_entries);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_IsOffByPlayThenItsOwnReason_AndOnWithoutAnEdit_SayingWhatUndoDoes)
{
	using enum edt::toolbar_button_id;
	edt::toolbar_inputs inputs;
	inputs.context = edt::toolbar_context::instance;
	const edt::toolbar_button clean = button_of(edt::toolbar_state_of(inputs), save_to_asset);
	BOOST_TEST(clean.enabled);
	BOOST_TEST(clean.hint == edt::k_save_to_asset_note);

	inputs.asset_write_blocker = "res://face.mat.desc belongs to a lower layer: use Save as new";
	inputs.source_write_blocker = "not this one";
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_to_asset).hint == *inputs.asset_write_blocker);
	inputs.edits_locked = "Play is running";
	BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_to_asset).hint == "Play is running");
}

BOOST_AUTO_TEST_CASE(SaveAsNew_IsOffByPlayThenItsOwnReasonThenTheProject_AndNeedsNoEdit)
{
	using enum edt::toolbar_button_id;
	for (const edt::toolbar_context context : { edt::toolbar_context::instance, edt::toolbar_context::orphan }) {
		edt::toolbar_inputs inputs;
		inputs.context = context;
		BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_as_new).enabled);
		inputs.project_write_blocker = "a migration runs";
		BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_as_new).hint == "a migration runs");
		inputs.new_file_blocker = "the value does not validate";
		BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_as_new).hint == "the value does not validate");
		inputs.edits_locked = "Play is running";
		BOOST_TEST(button_of(edt::toolbar_state_of(inputs), save_as_new).hint == "Play is running");
	}
}

BOOST_AUTO_TEST_CASE(TheSaveToAssetQuestion_SaysWhatUndoDoes)
{
	const std::vector<std::string> files{ "res://a.desc", "res://b.desc" };
	const std::optional<std::string> question = edt::save_to_asset_question("res://face.mat.desc", 2, files);
	BOOST_REQUIRE(question.has_value());
	BOOST_TEST(question->find(edt::k_save_to_asset_note) != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
