#include <boost/test/unit_test.hpp>
#include "edt_document_tabs.h"
#include <snk/command/cmd_registry.h>
#include "null_engine_fixture.hpp"
#include "test_temp_dir.hpp"
#include "edt_timeline_window_panel.h"
#include "edt_data_document.h"
#include "edt_data_document_host.h"
#include "edt_document_creator.h"
#include "edt_instance_material.h"
#include "edt_data_document_panel.h"
#include "edt_material_window_panel.h"
#include "edt_texture_window_panel.h"
#include "edt_save_all.h"
#include "edt_data_document_view.h"
#include "edt_scene_document.h"
#include "assets/edt_asset_ops.h"
#include "localization/edt_strings_autosave.h"
#include "localization/edt_strings_component.h"
#include "localization/edt_strings_document.h"
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_panel_base.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/ecs/ecs_system.h>
#include <snk/gui/gui_system.h>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// data_document_host (#818): opening what is open moves the focus, a file that is no data document makes none, and
// closing a document with unsaved changes asks first.

namespace {

struct child_document final : edt::document
{
	std::string_view kind() const override { return "child"; }
	const std::string& title() const override { return m_title; }
	const res::tag& source() const override { return res::tag::null; }
	bool is_dirty() const override { return m_dirty; }
	std::uint64_t generation() const override { return 0; }
	std::string m_title = "Child";
	bool m_dirty = false;
};

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr const char* k_config_schema = R"({
	"name": "test.config", "kind": "desc", "is_document": true,
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 } ]
})";

constexpr const char* k_plain_schema = R"({
	"name": "test.plain", "kind": "desc",
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 } ]
})";

struct host_fixture : test_util::null_engine_fixture
{
	host_fixture()
		: null_engine_fixture(false)
		, gui(nullptr, nullptr)
		, services{ .ctx_manager = storage.require_shared<scn::context_manager>(),
			.base_descs = &storage.require<desc::desc_system>(), .base_resources = &storage.require<res::resource_system>(),
			.base_assembler = &storage.require<scn::ecs_assembler>(), .base_sfactory = &storage.require<ecs::system_factory>() }
		, context(std::make_unique<edt::editor_context>(
			storage.require<res::resource_system>(), storage.require<rnd::render_system>(),
			gui, services, tasks, commands, scene))
	{
		fs::create_directories(res_root);
		auto& resources = storage.require<res::resource_system>();
		resources.unregistrate_resolver(res::tag::default_protocol());
		resources.registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		auto& descs = storage.require<desc::desc_system>();
		descs.register_schema(desc::parse_type_schema(json::parse(k_config_schema).as_object()));
		descs.register_schema(desc::parse_type_schema(json::parse(k_plain_schema).as_object()));
		context->dialogs().set_registrar([](std::string_view, std::function<bool()>) {});

		edt::desc_file_layout layout;
		layout.top_layer = [this] { return res_root; };
		layout.layers = [this] { return std::vector<fs::path>{ res_root }; };
		layout.open_level_files = [] { return std::vector<std::string>{}; };
		host = std::make_unique<edt::data_document_host>(*context, services, [layout] { return layout; },
			[this](edt::document& open) { ++focused_elsewhere; context->documents().set_active(open.id()); });
	}

	~host_fixture()
	{
		host.reset();
		context->documents().shutdown();
		storage.require<res::resource_system>().unregistrate_resolver(res::tag::default_protocol());
	}

	res::tag put(std::string_view name, std::string_view content) const
	{
		std::ofstream out(res_root / std::string(name), std::ios::binary);
		out << content;
		return res::tag{ "res://" + std::string(name) };
	}

	std::function<edt::desc_file_layout()> layout()
	{
		return [this] {
			edt::desc_file_layout made;
			made.top_layer = [this] { return res_root; };
			made.layers = [this] { return std::vector<fs::path>{ res_root }; };
			made.open_level_files = [] { return std::vector<std::string>{}; };
			return made;
		};
	}

	res::tag put_strings()
	{
		fs::create_directories(res_root / "locale");
		put("locale/ui.en.strings.desc", R"({"__type":"string_table_desc","language":"en","strings":{"play":"Play"}})");
		return put("locale/localization.desc", R"({"__type":"localization_desc","base":"en","languages":[
			{"code":"en","name":"English","tables":["res://locale/ui.en.strings.desc"]}]})");
	}

	edt::document& open_config(std::string_view name = "config.desc")
	{
		const res::tag tag = put(name, R"({"__type":"test.config","speed":2.0})");
		host->open(tag, false);
		edt::document* found = context->documents().find_by_source(tag);
		BOOST_REQUIRE(found != nullptr);
		return *found;
	}

	void make_dirty(edt::document& document)
	{
		auto& data = static_cast<edt::data_document&>(document);
		BOOST_REQUIRE(data.edit([](json::value& shown) {
			shown.as_object()["speed"] = 5.0;
			return true;
		}));
		BOOST_REQUIRE(document.is_dirty());
	}

	void answer_unsaved(std::string_view choice)
	{
		const auto pending = context->dialogs().list();
		BOOST_REQUIRE(pending.size() == 1u);
		BOOST_REQUIRE(pending.front().kind == "unsaved");
		BOOST_REQUIRE(context->dialogs().answer(pending.front().id, json::object{ { "choice", std::string(choice) } }).ok);
	}

	std::string read_text(std::string_view name) const
	{
		std::ifstream in(res_root / std::string(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	std::size_t open_documents()
	{
		std::size_t count = 0;
		context->documents().for_each([&count](edt::document&) { ++count; });
		return count;
	}

	test_util::temp_dir dir{ "edt_data_document_host" };
	const fs::path res_root = dir.path() / "res";
	gui::gui_system gui;
	cmd::command_registry commands;
	edt::editor_services services;
	edt::scene_document scene;
	std::unique_ptr<edt::editor_context> context;
	std::unique_ptr<edt::data_document_host> host;
	int focused_elsewhere = 0;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtDataDocumentHostTests, host_fixture)

BOOST_AUTO_TEST_CASE(Open_OfTheManifestTheStringsWindowNames_OpensItAsItsOwnDocument)
{
	const res::tag manifest = put_strings();
	auto strings = std::make_unique<edt::strings_document>(edt::strings_document::ports{
		.resources = storage.require<res::resource_system>(), .descs = storage.require<desc::desc_system>(), .layout = layout() });
	BOOST_REQUIRE_EQUAL(strings->reload(), "");
	edt::document& window = context->documents().adopt(std::move(strings));

	BOOST_TEST(host->open(manifest, false, edt::data_window_kind::generic));

	edt::document* opened = context->documents().find_by_source(manifest);
	BOOST_REQUIRE(opened != nullptr);
	BOOST_TEST(opened != &window);
	BOOST_TEST(host->owns(opened->id()));
	BOOST_TEST(!edt::is_open_with_unsaved_changes(context->documents(), manifest, false));
	BOOST_REQUIRE(static_cast<edt::data_document&>(*opened).edit([](json::value& shown) {
		shown.as_object()["base"] = "ru";
		return true;
	}));
	BOOST_TEST(edt::is_open_with_unsaved_changes(context->documents(), manifest, false));
}

BOOST_AUTO_TEST_CASE(RestoringStringsTheTableChangedUnder_NamesTheFileWithTheTextsFirst)
{
	put_strings();
	edt::strings_component strings({ .context = *context, .descs = storage.require<desc::desc_system>(),
		.resources = storage.require<res::resource_system>(), .layout = layout(),
		.edited_elsewhere = [](const res::tag&) { return false; }, .show_manifest = [](const res::tag&) {},
		.project_root = [this] { return dir.path(); } });
	const auto entry = [](const char* text) {
		loc::string_entry made;
		made.forms[static_cast<std::size_t>(loc::plural_form::other)] = text;
		return made;
	};
	const std::vector<std::byte> record = edt::write_strings_autosave(
		{ { res::tag{ "res://locale/ui.en.strings.desc" }, "play", entry("Was other"), entry("Mine") } });

	const edt::strings_component::restore_result refused = strings.restore(record);

	BOOST_TEST(refused.error.find("see ") == 0u);
	BOOST_TEST(refused.error.find("strings-not-restored-") != std::string::npos);

	const std::vector<std::byte> fitting = edt::write_strings_autosave(
		{ { res::tag{ "res://locale/ui.en.strings.desc" }, "play", entry("Play"), entry("Mine") } });
	const edt::strings_component::restore_result restored = strings.restore(fitting);
	BOOST_TEST(restored.error == "");
	BOOST_TEST(strings.has_unsaved(res::tag{ "res://locale/ui.en.strings.desc" }));
	strings.drop_dirty();
}

BOOST_AUTO_TEST_CASE(ClosingAndExitingUnderAStringsConflict_KeepTheWindowAndTheEdits)
{
	put_strings();
	edt::strings_component strings({ .context = *context, .descs = storage.require<desc::desc_system>(),
		.resources = storage.require<res::resource_system>(), .layout = layout(),
		.edited_elsewhere = [](const res::tag&) { return false; }, .show_manifest = [](const res::tag&) {},
		.project_root = [this] { return dir.path(); } });
	BOOST_REQUIRE_EQUAL(strings.open(), "");
	auto& table = static_cast<edt::strings_document&>(*context->documents().find(strings.shown_id()));
	BOOST_REQUIRE_EQUAL(table.set("en", "play", static_cast<std::size_t>(loc::plural_form::other), "Mine"), "");
	put("locale/ui.en.strings.desc", R"({"__type":"string_table_desc","language":"en","strings":{"play":"Theirs"}})");

	strings.request_close();
	answer_unsaved("save");
	BOOST_TEST(strings.dirty());
	BOOST_TEST((strings.shown_id() != edt::document_id{}));
	BOOST_TEST(!strings.save_dirty());
	BOOST_TEST(read_text("locale/ui.en.strings.desc").find("Theirs") != std::string::npos);
	strings.drop_dirty();
}

BOOST_AUTO_TEST_CASE(Open_OfAFileThatIsOpen_FocusesItAndMakesNoSecondDocument)
{
	edt::document& first = open_config();
	const edt::document_id id = first.id();
	BOOST_REQUIRE(host->owns(id));
	BOOST_TEST(open_documents() == 2u);

	context->documents().set_active(context->documents().scene().id());
	host->open(res::tag{ "res://./config.desc" }, false);

	BOOST_TEST(open_documents() == 2u);
	BOOST_TEST(context->documents().active() == &first);
}

// #1807: a file the editor does not edit is said to the person, not only to the log.
BOOST_AUTO_TEST_CASE(Open_OfAFileThatIsNoDataDocument_TellsThePerson_AndAQuietOpenSaysNo)
{
	const res::tag plain = put("plain.desc", R"({"__type":"test.plain","speed":1.0})");

	BOOST_TEST(!host->open(plain, true));
	BOOST_TEST(context->dialogs().list().empty());

	BOOST_TEST(host->open(plain, false));
	const auto pending = context->dialogs().list();
	BOOST_REQUIRE(pending.size() == 1u);
	BOOST_TEST(pending.front().text.find("plain.desc") != std::string::npos);
	BOOST_TEST(open_documents() == 1u);
}

BOOST_AUTO_TEST_CASE(Open_OfAFreshlyCreatedDocument_MakesItTheActiveOneWithAnEmptyHistory)
{
	auto& descs = storage.require<desc::desc_system>();
	auto& resources = storage.require<res::resource_system>();
	const edt::document_creator creator{ { [&descs] { return &descs; }, [&resources] { return &resources; },
		[this] { return std::vector<fs::path>{ res_root }; } } };
	const edt::document_creation made = creator.create("", "test.config", "fresh");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);

	host->open(made.tag, false);

	edt::document* active = context->documents().active();
	BOOST_REQUIRE(active != nullptr);
	BOOST_TEST(active == context->documents().find_by_source(made.tag));
	BOOST_TEST(host->owns(active->id()));
	const auto& data = static_cast<const edt::data_document&>(*active);
	BOOST_TEST(!data.history().can_undo());
	BOOST_TEST(!data.history().can_redo());
	BOOST_TEST(!active->is_dirty());
}

BOOST_AUTO_TEST_CASE(Open_OfADocumentThatIsBroken_ShowsAMessageUnlessQuiet)
{
	const res::tag broken = put("broken.desc", R"({"__type":"test.config","__parent":"res://missing.desc"})");

	host->open(broken, true);
	BOOST_TEST(context->dialogs().pending() == 0u);

	host->open(broken, false);
	BOOST_TEST(open_documents() == 1u);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().kind == "message");
}

BOOST_AUTO_TEST_CASE(Close_OfACleanDocument_ClosesAtOnce)
{
	edt::document& open = open_config();
	host->request_close(open.id());
	BOOST_TEST(open_documents() == 1u);
	BOOST_TEST(context->dialogs().pending() == 0u);
}

BOOST_AUTO_TEST_CASE(Close_OfADirtyDocument_AsksFirst_CancelKeepsIt_DiscardClosesIt)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	make_dirty(open);

	host->request_close(id);
	BOOST_TEST(open_documents() == 2u);
	answer_unsaved("cancel");
	BOOST_TEST(open_documents() == 2u);
	BOOST_TEST(host->owns(id));

	host->request_close(id);
	answer_unsaved("discard");
	BOOST_TEST(open_documents() == 1u);
	BOOST_TEST(!host->owns(id));
}

BOOST_AUTO_TEST_CASE(Close_OfADirtyDocument_Save_WritesItThenCloses_AChangedFileIsAskedAbout)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	make_dirty(open);

	{
		std::ofstream out(res_root / "config.desc", std::ios::binary | std::ios::trunc);
		out << R"({"__type":"test.config","speed":9.0,"extra":1})";
	}
	host->request_close(id);
	answer_unsaved("save");
	// the file changed on disk: the refused save is a question now, and Cancel keeps the window and the edits
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().kind == "choice");
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);
	BOOST_TEST(open_documents() == 2u);
	BOOST_TEST(host->owns(id));
	BOOST_TEST(open.is_dirty());
}

BOOST_AUTO_TEST_CASE(CloseChain_OfADocumentWithADirtyChild_AsksOnce_ASecondClickAsksNothingMore_CancelKeepsBoth_DiscardClosesBoth)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	auto child = std::make_unique<child_document>();
	child->m_dirty = true;
	const edt::document_id child_id = context->documents().open_instance(std::move(child), id, "field:a");
	BOOST_REQUIRE(child_id != 0);

	host->request_close(id);
	host->request_close(id);
	BOOST_TEST(context->dialogs().pending() == 1u);
	answer_unsaved("cancel");
	BOOST_TEST(context->documents().find(id) != nullptr);
	BOOST_TEST(context->documents().find(child_id) != nullptr);

	host->request_close(id);
	BOOST_TEST(context->dialogs().pending() == 1u);
	answer_unsaved("discard");
	BOOST_TEST(context->documents().find(id) == nullptr);
	BOOST_TEST(context->documents().find(child_id) == nullptr);
}

BOOST_AUTO_TEST_CASE(ShowLink_BringsTheWindowOfTheDocumentForward_AndHandsOtherDocumentsToTheOwner)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	auto child = std::make_unique<child_document>();
	const edt::document_id child_id = context->documents().open_instance(std::move(child), id, "field:a");
	context->documents().set_active(context->documents().scene().id());

	host->show_link(id);
	BOOST_TEST(context->documents().active()->id() == id);
	BOOST_TEST(focused_elsewhere == 0);

	host->show_link(child_id);
	BOOST_TEST(focused_elsewhere == 1);
	BOOST_TEST(context->documents().active()->id() == child_id);
}

BOOST_AUTO_TEST_CASE(DirtyAndSaveAll_CoverEveryOpenDataDocument)
{
	edt::document& first = open_config("a.desc");
	edt::document& second = open_config("b.desc");
	BOOST_TEST(host->dirty().empty());
	make_dirty(second);
	BOOST_TEST((host->dirty() == std::vector<edt::document_id>{ second.id() }));

	BOOST_TEST(host->save_all());
	BOOST_TEST(host->dirty().empty());
	BOOST_TEST(!first.is_dirty());
}

BOOST_AUTO_TEST_CASE(Save_OfAFileThatChangedOnDisk_AsksAndOverwriteWritesTheDocument)
{
	edt::document& open = open_config();
	make_dirty(open);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	host->request_save(open.id());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().list().front().kind == "choice");
	BOOST_TEST(open.is_dirty());

	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(!open.is_dirty());
	BOOST_TEST(read_text("config.desc").find("5.0") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Save_OfAFileThatChangedOnDisk_ReloadTakesTheFile_CancelChangesNothing)
{
	edt::document& open = open_config();
	make_dirty(open);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	host->request_save(open.id());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);
	BOOST_TEST(open.is_dirty());

	host->request_save(open.id());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(!open.is_dirty());
	BOOST_TEST(read_text("config.desc").find("4.0") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheBannersReload_OfACleanDocument_IsSilent_OfADirtyOne_AsksFirst)
{
	edt::document& open = open_config();
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	host->request_reload(open.id());
	BOOST_TEST(context->dialogs().pending() == 0u);

	make_dirty(open);
	host->request_reload(open.id());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(open.is_dirty());

	host->request_reload(open.id());
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(!open.is_dirty());
}

BOOST_AUTO_TEST_CASE(TheBannersOverwrite_AlwaysAsks_AndCancelWritesNothing)
{
	edt::document& open = open_config();
	make_dirty(open);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	const std::string on_disk = read_text("config.desc");

	host->request_overwrite(open.id());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(read_text("config.desc") == on_disk);
	BOOST_TEST(open.is_dirty());
}

BOOST_AUTO_TEST_CASE(ClosePrompt_Save_OfAFileThatChangedOnDisk_AsksAgain_OverwriteClosesCancelKeepsTheWindow)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	make_dirty(open);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	host->request_close(id);
	answer_unsaved("save");
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().list().front().kind == "choice");
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);
	BOOST_TEST(open_documents() == 2u);
	BOOST_TEST(host->owns(id));

	host->request_close(id);
	answer_unsaved("save");
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(open_documents() == 1u);
	BOOST_TEST(read_text("config.desc").find("5.0") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_OfAFileThatChangedOnDisk_AsksAndDoesNotLetTheExitGoOn)
{
	edt::document& open = open_config();
	make_dirty(open);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	BOOST_TEST(!host->save_all());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().list().front().kind == "choice");
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);
	BOOST_TEST(open.is_dirty());
	BOOST_TEST(read_text("config.desc").find("4.0") != std::string::npos);
}

namespace {

constexpr const char* k_old_config = R"({"__type":"test.config","velocity":4.0})";

void register_rename(desc::desc_system& descs)
{
	descs.register_migration("test.config", 1, "velocity is now speed", [](json::object& object, desc::migration_context&) {
		if (const auto found = object.find("velocity"); found != object.end()) {
			json::value moved = found->value(); // the insert below may reallocate: the iterator and its value go first
			object.erase(found);
			object["speed"] = std::move(moved);
		}
	});
}

}

BOOST_AUTO_TEST_CASE(ASaveOfAnOutdatedFile_AsksFirst_EvenWhenClean_AndWritesTheNewVersionOnYes)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* open = context->documents().find_by_source(tag);
	BOOST_REQUIRE(open != nullptr);
	const edt::document_id id = open->id();
	BOOST_TEST(!open->is_dirty());

	host->request_save(id);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().list().front().kind == "choice");
	BOOST_TEST(context->dialogs().list().front().text.find("version 2") != std::string::npos);
	BOOST_TEST(read_text("old.desc") == k_old_config);

	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(read_text("old.desc") == k_old_config); // Cancel writes nothing

	host->request_save(id);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);

	host->request_save(id);
	BOOST_TEST(context->dialogs().list().empty()); // written: nothing to ask any more
}

BOOST_AUTO_TEST_CASE(ASaveOfAnOutdatedFileThatChangedOnDisk_AsksAboutTheConflictFirst_ThenAboutTheVersion)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* open = context->documents().find_by_source(tag);
	BOOST_REQUIRE(open != nullptr);
	const edt::document_id id = open->id();
	put("old.desc", R"({"__type":"test.config","velocity":5.0})");

	host->request_save(id);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("changed on disk") != std::string::npos);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok); // Overwrite

	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("version 2") != std::string::npos);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);
}

BOOST_AUTO_TEST_CASE(ClosingADirtyOutdatedFile_Save_AsksTheVersion_AndClosesOnYes)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* open = context->documents().find_by_source(tag);
	BOOST_REQUIRE(open != nullptr);
	make_dirty(*open);
	const std::size_t before = open_documents();

	host->request_close(open->id());
	answer_unsaved("save");
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("version 2") != std::string::npos);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);
	BOOST_TEST(open_documents() == before - 1u);
}

BOOST_AUTO_TEST_CASE(ClosingADirtyOutdatedFileChangedOnDisk_Overwrite_ThenTheVersion_ClosesTheWindow)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* open = context->documents().find_by_source(tag);
	BOOST_REQUIRE(open != nullptr);
	make_dirty(*open);
	const std::size_t before = open_documents();
	put("old.desc", R"({"__type":"test.config","velocity":9.0})");

	host->request_close(open->id());
	answer_unsaved("save");
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("changed on disk") != std::string::npos);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok); // Overwrite
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("version 2") != std::string::npos);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);
	BOOST_TEST(open_documents() == before - 1u);
}

BOOST_AUTO_TEST_CASE(SaveAll_WithADirtyOutdatedFile_AsksTheVersion_AndTheNextOneGoesThrough)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* open = context->documents().find_by_source(tag);
	BOOST_REQUIRE(open != nullptr);
	make_dirty(*open);

	BOOST_TEST(!host->save_all());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);
	BOOST_TEST(host->save_all());
}

BOOST_AUTO_TEST_CASE(OpeningANewerFile_IsAMessage_NoWindow)
{
	const res::tag tag = put("newer.desc", R"({"__type":"test.config","__version":9,"speed":1.0})");
	host->open(tag, false);
	BOOST_TEST(context->documents().find_by_source(tag) == nullptr);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("newer") != std::string::npos);
}

// The active document follows the focus of the data windows (S56-5): Edit > Undo acts on the window the person works in.
namespace {

struct imgui_context
{
	imgui_context() : handle(ImGui::CreateContext())
	{
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0;
		int height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}
	~imgui_context() { ImGui::DestroyContext(handle); }
	ImGuiContext* handle;
};

}

BOOST_AUTO_TEST_CASE(TheActiveDocumentFollowsTheFocusOfTwoDataWindows_InEitherRenderOrder)
{
	imgui_context imgui;
	edt::document& first = open_config("a.desc");
	edt::document& second = open_config("b.desc");
	edt::panel_base* a = context->panels().find(edt::data_document_panel_id(first.id()));
	edt::panel_base* b = context->panels().find(edt::data_document_panel_id(second.id()));
	BOOST_REQUIRE(a != nullptr);
	BOOST_REQUIRE(b != nullptr);
	edt::document_manager& documents = context->documents();

	const auto frame = [this](edt::panel_base* one, edt::panel_base* two) {
		ImGui::NewFrame();
		one->render();
		two->render();
		host->follow_focus();
		ImGui::EndFrame();
	};
	const auto focus = [](edt::panel_base* panel) { ImGui::SetWindowFocus(panel->get_title().c_str()); };
	frame(a, b);
	frame(a, b);

	focus(a);
	frame(a, b);
	BOOST_TEST(documents.active() == &first);

	// The window that loses the focus is drawn first, the one that gets it second: the second has the last word.
	focus(b);
	frame(a, b);
	BOOST_TEST(documents.active() == &second);

	// The window that gets the focus is drawn first: the one that loses it must not take the activity away again.
	focus(a);
	frame(a, b);
	BOOST_TEST(documents.active() == &first);
	focus(b);
	frame(b, a);
	BOOST_TEST(documents.active() == &second);
	focus(a);
	frame(a, b);
	BOOST_TEST(documents.active() == &first);
}

BOOST_AUTO_TEST_CASE(AnotherWindowTakingTheFocus_GivesTheSceneTheActivityBack)
{
	imgui_context imgui;
	edt::document& data = open_config();
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(data.id()));
	BOOST_REQUIRE(panel != nullptr);
	const auto frame = [&] {
		ImGui::NewFrame();
		panel->render();
		if (ImGui::Begin("viewport")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame();
	frame();
	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	BOOST_REQUIRE(context->documents().active() == &data);

	ImGui::SetWindowFocus("viewport");
	frame();
	BOOST_TEST(context->documents().active() == &context->documents().scene());
}

namespace {

// The main menu bar as the editor has it: a window of the dockspace host that takes no navigation focus, with Edit > Undo.
struct menu_bar_host
{
	explicit menu_bar_host(edt::document_manager& documents) : documents(documents) {}

	void draw()
	{
		ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
		ImGui::SetNextWindowSize(ImVec2(800.f, 600.f));
		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
			| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_MenuBar;
		ImGui::Begin("##dockspace_host", nullptr, flags);
		if (ImGui::BeginMenuBar()) {
			const bool open = ImGui::BeginMenu("Edit");
			edit_center = rect_center();
			if (open) {
				if (ImGui::MenuItem("Undo")) {
					++undo_clicks;
					if (edt::document* active = documents.active()) {
						if (active->undo()) ++undone;
					}
				}
				undo_center = rect_center();
				ImGui::EndMenu();
			}
			ImGui::EndMenuBar();
		}
		ImGui::End();
	}

	static ImVec2 rect_center()
	{
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		return ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
	}

	edt::document_manager& documents;
	ImVec2 edit_center{ 0.f, 0.f };
	ImVec2 undo_center{ 0.f, 0.f };
	int undo_clicks = 0;
	int undone = 0;
};

}

BOOST_AUTO_TEST_CASE(EditUndoClickedWithTheMouse_TwiceInARow_UndoesTheDataDocumentBothTimes)
{
	imgui_context imgui;
	edt::document& open = open_config();
	auto& data = static_cast<edt::data_document&>(open);
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(open.id()));
	BOOST_REQUIRE(panel != nullptr);
	edt::document_manager& documents = context->documents();
	menu_bar_host menu(documents);
	ImGuiIO& io = ImGui::GetIO();

	const auto frame = [&] {
		ImGui::NewFrame();
		menu.draw();
		panel->render();
		ImGui::SetNextWindowPos(ImVec2(620.f, 450.f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(150.f, 100.f), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Viewport")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	const auto frames = [&](int count) {
		for (int i = 0; i < count; ++i) frame();
	};
	const auto click = [&](ImVec2 at) {
		io.AddMousePosEvent(at.x, at.y);
		frames(2);
		io.AddMouseButtonEvent(0, true);
		frames(2);
		io.AddMouseButtonEvent(0, false);
		frames(2);
	};

	frames(3);
	ImGui::SetWindowFocus(panel->get_title().c_str());
	frames(3);
	BOOST_REQUIRE(documents.active() == &open);

	const double original = data.own().at("speed").to_number<double>();
	for (const double value : { 6.0, 7.0 }) {
		BOOST_REQUIRE(data.edit([value](json::value& shown) {
			shown.as_object()["speed"] = value;
			return true;
		}));
		data.commit_pending();
	}
	BOOST_REQUIRE(data.history().size() == 2u);

	for (int round = 1; round <= 2; ++round) {
		BOOST_TEST_CONTEXT("undo " << round) {
			click(menu.edit_center);
			BOOST_REQUIRE_MESSAGE(menu.undo_center.y > menu.edit_center.y, "the Edit menu did not open under the mouse click");
			click(menu.undo_center);
			frames(3);
			BOOST_TEST(menu.undo_clicks == round);
			BOOST_TEST(menu.undone == round);
			BOOST_TEST(documents.active() == &open);
		}
	}
	BOOST_TEST(data.own().at("speed").to_number<double>() == original);
	BOOST_TEST(documents.scene().next_undo_entry().has_value() == false);

	// The person goes on to the viewport: the next Undo is the scene's again, not the data window's.
	ImGui::SetWindowFocus("Viewport");
	frames(3);
	BOOST_TEST(documents.active() == &documents.scene());
}

namespace {

class fake_preview final : public edt::previewable_document
{
public:
	std::string_view kind() const override { return "prefab"; }
	const std::string& title() const override { return m_title; }
	const res::tag& source() const override { return m_source; }
	bool is_dirty() const override { return false; }
	std::uint64_t generation() const override { return 0; }
	void open(const res::tag& source) override { m_source = source; m_open = true; }
	void close() override { m_open = false; }
	bool is_open() const override { return m_open; }

private:
	std::string m_title = "preview";
	res::tag m_source;
	bool m_open = false;
};

class window_panel final : public edt::panel_base
{
public:
	window_panel(std::string_view id, std::string_view title) : panel_base(id, title) {}
	// The prefab editor registers under one title and shows another one (its document, a [*]) after that.
	void show_title(std::string title) { m_title = std::move(title); }

protected:
	void on_render() override {}
};

}

BOOST_AUTO_TEST_CASE(ThePrefabPreviewWindowGivesItsDocument_TheViewportGivesTheSceneBack)
{
	imgui_context imgui;
	edt::document& data = open_config();
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(data.id()));
	BOOST_REQUIRE(panel != nullptr);
	edt::document_manager& documents = context->documents();

	edt::asset_preview_desc kind;
	kind.id = "test.preview";
	kind.suffix = ".preview";
	kind.make_preview = [](edt::editor_services&) -> std::unique_ptr<edt::previewable_document> { return std::make_unique<fake_preview>(); };
	const edt::registration kind_registration = context->asset_kinds().add_preview(std::move(kind));
	edt::previewable_document* preview = documents.open_preview("test.preview", res::tag::make("a.preview"));
	BOOST_REQUIRE(preview != nullptr);
	auto prefab_window = std::make_shared<window_panel>("prefab_editor", "Prefab Editor");
	const edt::registration prefab_registration = context->panels().add({
		.id = "prefab_editor", .title = "Prefab Editor", .slot = edt::dock_slot::floating, .open_by_default = true,
		.show_in_view_menu = false, .panel = prefab_window });
	host->set_shown_prefab([preview] { return preview->id(); });

	const auto frame = [&] {
		ImGui::NewFrame();
		panel->render();
		prefab_window->render();
		if (ImGui::Begin("Viewport")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame();
	frame();
	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	frame();
	BOOST_REQUIRE(documents.active() == &data);

	ImGui::SetWindowFocus("Prefab Editor");
	frame();
	frame();
	BOOST_TEST(documents.active() == preview);

	ImGui::SetWindowFocus("Viewport");
	frame();
	frame();
	BOOST_TEST(documents.active() == &documents.scene());

	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	frame();
	BOOST_TEST(documents.active() == &data);
}

BOOST_AUTO_TEST_CASE(ThePrefabWindowWithItsDocumentAndMarkInTheTitle_StillGivesItsDocument)
{
	imgui_context imgui;
	edt::document& data = open_config();
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(data.id()));
	BOOST_REQUIRE(panel != nullptr);
	edt::document_manager& documents = context->documents();

	edt::asset_preview_desc kind;
	kind.id = "test.preview";
	kind.suffix = ".preview";
	kind.make_preview = [](edt::editor_services&) -> std::unique_ptr<edt::previewable_document> { return std::make_unique<fake_preview>(); };
	const edt::registration kind_registration = context->asset_kinds().add_preview(std::move(kind));
	edt::previewable_document* preview = documents.open_preview("test.preview", res::tag::make("a.preview"));
	BOOST_REQUIRE(preview != nullptr);
	auto prefab_window = std::make_shared<window_panel>("prefab_editor", "Prefab Editor");
	const edt::registration prefab_registration = context->panels().add({
		.id = "prefab_editor", .title = "Prefab Editor", .slot = edt::dock_slot::floating, .open_by_default = true,
		.show_in_view_menu = false, .panel = prefab_window });
	host->set_shown_prefab([preview] { return preview->id(); });
	prefab_window->show_title("Prefab: arm [*]###prefab_editor");

	const auto frame = [&] {
		ImGui::NewFrame();
		panel->render();
		prefab_window->render();
		if (ImGui::Begin("Viewport")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame();
	frame();
	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	frame();
	BOOST_REQUIRE(documents.active() == &data);

	ImGui::SetWindowFocus("###prefab_editor");
	frame();
	frame();
	BOOST_TEST(documents.active() == preview);

	ImGui::SetWindowFocus("Viewport");
	frame();
	frame();
	BOOST_TEST(documents.active() == &documents.scene());

	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	frame();
	BOOST_TEST(documents.active() == &data);
}

BOOST_AUTO_TEST_CASE(ThePrefabAndModellerWindows_GiveTheirOwnShownDocument_NotTheActivePreview)
{
	imgui_context imgui;
	edt::document_manager& documents = context->documents();
	edt::asset_preview_desc kind;
	kind.id = "test.preview";
	kind.suffix = ".preview";
	kind.multiple = true;
	kind.make_preview = [](edt::editor_services&) -> std::unique_ptr<edt::previewable_document> { return std::make_unique<fake_preview>(); };
	const edt::registration kind_registration = context->asset_kinds().add_preview(std::move(kind));
	edt::previewable_document* prefab_like = documents.open_preview("test.preview", res::tag::make("a.preview"));
	edt::previewable_document* mesh_like = documents.open_preview("test.preview", res::tag::make("b.preview"));
	BOOST_REQUIRE(prefab_like != nullptr && mesh_like != nullptr && prefab_like != mesh_like);
	BOOST_REQUIRE(documents.active() == mesh_like);
	host->set_shown_prefab([prefab_like] { return prefab_like->id(); });
	host->set_shown_mesh([mesh_like] { return mesh_like->id(); });
	auto prefab_window = std::make_shared<window_panel>("prefab_editor", "Prefab Editor");
	auto mesh_window = std::make_shared<window_panel>("mesh_editor", "Mesh Modeller");
	const edt::registration prefab_registration = context->panels().add({
		.id = "prefab_editor", .title = "Prefab Editor", .slot = edt::dock_slot::floating, .open_by_default = true,
		.show_in_view_menu = false, .panel = prefab_window });
	const edt::registration mesh_registration = context->panels().add({
		.id = "mesh_editor", .title = "Mesh Modeller", .slot = edt::dock_slot::floating, .open_by_default = true,
		.show_in_view_menu = false, .panel = mesh_window });

	const auto frame = [&] {
		ImGui::NewFrame();
		prefab_window->render();
		mesh_window->render();
		if (ImGui::Begin("Viewport")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame();
	frame();

	ImGui::SetWindowFocus("Prefab Editor");
	frame();
	frame();
	BOOST_TEST(documents.active() == prefab_like);

	ImGui::SetWindowFocus("Mesh Modeller");
	frame();
	frame();
	BOOST_TEST(documents.active() == mesh_like);

	ImGui::SetWindowFocus("Viewport");
	frame();
	frame();
	BOOST_TEST(documents.active() == &documents.scene());
}

BOOST_AUTO_TEST_CASE(AQuietlyOpenedWindow_TakesNeitherTheFocusNorTheActivity_InAnyNumberOfFrames)
{
	imgui_context imgui;
	const res::tag tag = put("quiet.desc", R"({"__type":"test.config","speed":2.0})");
	host->open(tag, true);
	edt::document* data = context->documents().find_by_source(tag);
	BOOST_REQUIRE(data != nullptr);
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(data->id()));
	BOOST_REQUIRE(panel != nullptr);

	for (int i = 0; i < 6; ++i) {
		ImGui::NewFrame();
		if (ImGui::Begin("Viewport")) {
		}
		ImGui::End();
		panel->render();
		host->follow_focus();
		ImGui::EndFrame();
		BOOST_TEST(context->documents().active() == &context->documents().scene());
	}
}

BOOST_AUTO_TEST_CASE(AWindowTheFocusGoesToThatIsNoPlaceToWork_LeavesTheActiveDocumentAlone)
{
	imgui_context imgui;
	edt::document& data = open_config();
	edt::panel_base* panel = context->panels().find(edt::data_document_panel_id(data.id()));
	BOOST_REQUIRE(panel != nullptr);
	const auto frame = [&] {
		ImGui::NewFrame();
		panel->render();
		if (ImGui::Begin("##service")) {
		}
		ImGui::End();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame();
	frame();
	ImGui::SetWindowFocus(panel->get_title().c_str());
	frame();
	BOOST_REQUIRE(context->documents().active() == &data);

	ImGui::SetWindowFocus("##service");
	frame();
	frame();
	BOOST_TEST(context->documents().active() == &data);
}

BOOST_AUTO_TEST_CASE(AQuietOpen_LeavesTheActiveDocumentAlone_ALoudOneMakesTheNewDocumentActive)
{
	edt::document_manager& documents = context->documents();
	const edt::document_id scene_id = documents.scene().id();
	const res::tag quiet = put("quiet.desc", R"({"__type":"test.config","speed":2.0})");
	host->open(quiet, true);
	BOOST_REQUIRE(documents.find_by_source(quiet) != nullptr);
	BOOST_TEST(documents.active()->id() == scene_id);

	edt::document& loud = open_config("loud.desc");
	BOOST_TEST(documents.active() == &loud);
}

BOOST_AUTO_TEST_CASE(AnEditInTheMiddleOfADrag_IsRecordedWhenAnotherWindowTakesTheFocus)
{
	imgui_context imgui;
	edt::document& first = open_config("a.desc");
	edt::document& second = open_config("b.desc");
	auto& data = static_cast<edt::data_document&>(first);
	edt::panel_base* a = context->panels().find(edt::data_document_panel_id(first.id()));
	edt::panel_base* b = context->panels().find(edt::data_document_panel_id(second.id()));
	BOOST_REQUIRE(a != nullptr);
	BOOST_REQUIRE(b != nullptr);

	// A widget is held (a drag): the windows draw as usual, none of them takes the pending edit.
	const auto frame = [&](bool held) {
		ImGui::NewFrame();
		if (held) {
			ImGuiContext& g = *ImGui::GetCurrentContext();
			ImGui::SetActiveID(42, g.CurrentWindow);
		}
		a->render();
		b->render();
		host->follow_focus();
		ImGui::EndFrame();
	};
	frame(false);
	frame(false);
	ImGui::SetWindowFocus(a->get_title().c_str());
	frame(false);
	BOOST_REQUIRE(context->documents().active() == &first);

	BOOST_REQUIRE(data.edit([](json::value& shown) {
		shown.as_object()["speed"] = 7.0;
		return true;
	}));
	frame(true);
	BOOST_TEST(data.has_pending_edit());
	BOOST_TEST(data.history().size() == 0u);

	ImGui::SetWindowFocus(b->get_title().c_str());
	frame(true);
	BOOST_TEST(!data.has_pending_edit());
	BOOST_TEST(data.history().size() == 1u);
	BOOST_TEST(context->documents().active() == &second);
	BOOST_TEST(static_cast<edt::data_document&>(second).history().size() == 0u);
}

BOOST_AUTO_TEST_CASE(SaveAll_ListsTheUnsavedDocumentsByKind)
{
	open_config("a.desc");
	edt::document& second = open_config("b.desc");
	scene.level_name = "my level";
	scene.commit("dirty", edt::commit_mode::state_only);
	make_dirty(second);

	const std::vector<edt::unsaved_item> items = edt::list_unsaved(context->documents());

	BOOST_REQUIRE(items.size() == 2u);
	BOOST_TEST(items[0].kind == "scene");
	BOOST_TEST(items[0].title == "my level");
	BOOST_TEST(items[1].kind == "data");
	BOOST_TEST(items[1].id == second.id());
	BOOST_TEST(edt::count_unsaved(context->documents()) == 2u);
	const std::string text = edt::unsaved_text(items);
	BOOST_TEST(text.find("Level") != std::string::npos);
	BOOST_TEST(text.find("my level") != std::string::npos);
	BOOST_TEST(text.find("Data") != std::string::npos);
	BOOST_TEST(text.find("a.desc") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_ARefusalOfOneDocumentKeepsTheOthersSaved)
{
	edt::document& first = open_config("a.desc");
	make_dirty(first);
	scene.commit("dirty", edt::commit_mode::state_only);
	edt::document& second = open_config("b.desc");
	make_dirty(second);
	edt::save_all_scene_ports ports;
	ports.level_path = [] { return std::string{ "levels/x.desc" }; };
	ports.quick_save = [] { return false; };

	const edt::save_all_report report = edt::save_all_write(context->documents(), ports);

	BOOST_REQUIRE(report.failed.size() == 1u);
	BOOST_TEST(report.failed[0].item.kind == "scene");
	BOOST_TEST(report.failed[0].text.find("could not be written") != std::string::npos);
	BOOST_TEST(report.saved.size() == 2u);
	BOOST_TEST(report.asked.empty());
	BOOST_TEST(!first.is_dirty());
	BOOST_TEST(!second.is_dirty());
	BOOST_TEST(scene.is_dirty());
	BOOST_TEST(edt::save_all_summary(report).find("not saved") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_AnUntitledLevelIsLeftOut_ABusyOneIsNamedWithItsReason)
{
	scene.commit("dirty", edt::commit_mode::state_only);
	edt::save_all_scene_ports ports;
	ports.level_path = [] { return std::string{}; };
	ports.quick_save = [] { return true; };

	const edt::save_all_report untitled = edt::save_all_write(context->documents(), ports);
	BOOST_REQUIRE(untitled.skipped.size() == 1u);
	BOOST_TEST(untitled.skipped[0].text == "untitled: use Save Level As");
	BOOST_TEST(untitled.failed.empty());

	ports.level_path = [] { return std::string{ "levels/x.desc" }; };
	ports.write_blocker = [] { return std::optional<std::string>{ "a level is loading" }; };
	const edt::save_all_report busy = edt::save_all_write(context->documents(), ports);
	BOOST_REQUIRE(busy.failed.size() == 1u);
	BOOST_TEST(busy.failed[0].text == "a level is loading");
	BOOST_TEST(busy.saved.empty());
}

BOOST_AUTO_TEST_CASE(SaveAll_AConflictedDocumentIsAskedAfterTheOthersAreWritten)
{
	edt::document& conflicted = open_config("a.desc");
	edt::document& other = open_config("b.desc");
	make_dirty(conflicted);
	make_dirty(other);
	put("a.desc", R"({"__type":"test.config","speed":4.0})");

	const edt::save_all_report written = edt::save_all_write(context->documents(), {});

	BOOST_REQUIRE(written.saved.size() == 1u);
	BOOST_TEST(written.saved[0].id == other.id());
	BOOST_REQUIRE(written.asked.size() == 1u);
	BOOST_TEST(written.asked[0].item.id == conflicted.id());
	BOOST_TEST((written.asked[0].question == edt::save_all_question::disk_changed));
	BOOST_TEST(!other.is_dirty());
	BOOST_TEST(conflicted.is_dirty());
	BOOST_TEST(context->dialogs().pending() == 0u);

	bool finished = false;
	edt::save_all_report after;
	edt::save_all_resolve(written,
		[this](const edt::save_all_ask& ask, std::function<void(bool)> resolved) { host->resolve_unsaved(ask.item.id, std::move(resolved)); },
		[&](edt::save_all_report report) {
			finished = true;
			after = std::move(report);
		});
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(!finished);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 1 } }).ok);

	BOOST_TEST(finished);
	BOOST_TEST(after.settled.size() == 1u);
	BOOST_TEST(after.asked.empty());
	BOOST_TEST(!conflicted.is_dirty());
	BOOST_TEST(read_text("a.desc").find("5.0") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_ACancelledQuestion_LeavesTheDocumentUnsavedAndTheFileAsItIs)
{
	edt::document& conflicted = open_config("a.desc");
	make_dirty(conflicted);
	put("a.desc", R"({"__type":"test.config","speed":4.0})");
	const edt::save_all_report written = edt::save_all_write(context->documents(), {});
	BOOST_REQUIRE(written.asked.size() == 1u);

	edt::save_all_report after;
	edt::save_all_resolve(written,
		[this](const edt::save_all_ask& ask, std::function<void(bool)> resolved) { host->resolve_unsaved(ask.item.id, std::move(resolved)); },
		[&](edt::save_all_report report) { after = std::move(report); });
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);

	BOOST_TEST(after.settled.empty());
	BOOST_TEST(after.asked.size() == 1u);
	BOOST_TEST(conflicted.is_dirty());
	BOOST_TEST(read_text("a.desc").find("4.0") != std::string::npos);
	const std::string summary = edt::save_all_summary(after);
	BOOST_TEST(summary.find("Still unsaved") != std::string::npos);
	BOOST_TEST(summary.find("changed on disk") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_AMigratedFile_AsksTheVersionAfterTheOthersAreWritten)
{
	register_rename(storage.require<desc::desc_system>());
	const res::tag tag = put("old.desc", k_old_config);
	host->open(tag, false);
	edt::document* old = context->documents().find_by_source(tag);
	BOOST_REQUIRE(old != nullptr);
	const res::tag current_tag = put("b.desc", R"({"__type":"test.config","__version":2,"speed":2.0})");
	host->open(current_tag, false);
	edt::document* current = context->documents().find_by_source(current_tag);
	BOOST_REQUIRE(current != nullptr);
	edt::document& plain = *current;
	make_dirty(*old);
	make_dirty(plain);

	const edt::save_all_report written = edt::save_all_write(context->documents(), {});

	BOOST_REQUIRE(written.asked.size() == 1u);
	BOOST_TEST((written.asked[0].question == edt::save_all_question::version));
	BOOST_TEST(written.saved.size() == 1u);
	BOOST_TEST(!plain.is_dirty());

	edt::save_all_resolve(written,
		[this](const edt::save_all_ask& ask, std::function<void(bool)> resolved) { host->resolve_unsaved(ask.item.id, std::move(resolved)); },
		[](edt::save_all_report) {});
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(json::parse(read_text("old.desc")).as_object().at("__version").to_number<int>() == 2);
}

BOOST_AUTO_TEST_CASE(ClosingADirtyDocumentThroughItsTab_AsksFirst_CancelKeepsItAndItsEdits_DiscardCloses)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	make_dirty(open);
	edt::document_tab_ports ports;
	ports.request_close_data = [this](edt::document_id closing) { host->request_close(closing); };
	edt::document_tabs tabs(context->documents(), ports);

	BOOST_TEST(tabs.close(id));
	BOOST_TEST(open_documents() == 2u);
	answer_unsaved("cancel");
	BOOST_TEST(host->owns(id));
	BOOST_TEST(open.is_dirty());

	BOOST_TEST(tabs.close(id));
	answer_unsaved("discard");
	BOOST_TEST(!host->owns(id));
	BOOST_TEST(open_documents() == 1u);
}

BOOST_AUTO_TEST_CASE(ClosingADirtyDocumentThroughItsTab_Save_WritesItThenCloses)
{
	edt::document& open = open_config();
	const edt::document_id id = open.id();
	make_dirty(open);
	edt::document_tab_ports ports;
	ports.request_close_data = [this](edt::document_id closing) { host->request_close(closing); };
	edt::document_tabs tabs(context->documents(), ports);

	BOOST_TEST(tabs.close(id));
	answer_unsaved("save");

	BOOST_TEST(!host->owns(id));
	BOOST_TEST(read_text("config.desc").find("5") != std::string::npos);
}

// #1196: a material opens in the material window, every other document in the generic one; "Open as data" of the asset
// browser takes a material to the generic window.
BOOST_AUTO_TEST_CASE(AMaterial_OpensInTheMaterialWindow_AnotherDocumentInTheGenericOne)
{
	const res::tag material = put("lit.desc", R"({"__type":"material_desc","__version":2,"defines":["USE_FOG"]})");
	host->open(material, false);
	edt::document* opened = context->documents().find_by_source(material);
	BOOST_REQUIRE(opened != nullptr);
	BOOST_REQUIRE(host->owns(opened->id()));
	edt::panel_base* window = context->panels().find(edt::data_document_panel_id(opened->id()));
	BOOST_REQUIRE(window != nullptr);
	auto* material_window = dynamic_cast<edt::material_window_panel*>(window);
	BOOST_REQUIRE(material_window != nullptr);
	BOOST_TEST(material_window->model().rows().size() == 1u);

	const edt::document& config = open_config();
	edt::panel_base* generic = context->panels().find(edt::data_document_panel_id(config.id()));
	BOOST_REQUIRE(generic != nullptr);
	BOOST_TEST(dynamic_cast<edt::data_document_panel*>(generic) != nullptr);
	BOOST_TEST(dynamic_cast<edt::material_window_panel*>(generic) == nullptr);
}

BOOST_AUTO_TEST_CASE(OpenAsData_IsOfferedForAMaterial_AndOpensItInTheGenericWindow)
{
	const res::tag material = put("lit.desc", R"({"__type":"material_desc","__version":2})");
	const res::tag config = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	BOOST_TEST(host->has_own_window(material));
	BOOST_TEST(!host->has_own_window(config));
	BOOST_TEST(!host->has_own_window(res::tag{ "res://nothing.desc" }));

	host->open(material, false, edt::data_window_kind::generic);
	edt::document* opened = context->documents().find_by_source(material);
	BOOST_REQUIRE(opened != nullptr);
	edt::panel_base* window = context->panels().find(edt::data_document_panel_id(opened->id()));
	BOOST_REQUIRE(window != nullptr);
	BOOST_TEST(dynamic_cast<edt::data_document_panel*>(window) != nullptr);
	BOOST_TEST(dynamic_cast<edt::material_window_panel*>(window) == nullptr);

	// Open again by type: the document is open, it keeps its window and gets the focus.
	host->open(material, false);
	BOOST_TEST(open_documents() == 2u);
	BOOST_TEST(dynamic_cast<edt::material_window_panel*>(context->panels().find(edt::data_document_panel_id(opened->id()))) == nullptr);
}

// #1989: a timeline opens in the timeline window, "Open as data" takes it to the generic one.
BOOST_AUTO_TEST_CASE(ATimeline_OpensInItsWindow_AndAsDataInTheGenericOne)
{
	const res::tag clip = put("clip.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[]})");
	const res::tag other = put("other.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[]})");
	BOOST_TEST(host->has_own_window(clip));
	host->open(clip, false);
	host->open(other, false, edt::data_window_kind::generic);
	const auto window_of = [this](const res::tag& tag) {
		edt::document* opened = context->documents().find_by_source(tag);
		BOOST_REQUIRE(opened != nullptr);
		return context->panels().find(edt::data_document_panel_id(opened->id()));
	};
	BOOST_TEST(dynamic_cast<edt::timeline_window_panel*>(window_of(clip)) != nullptr);
	BOOST_TEST(dynamic_cast<edt::timeline_window_panel*>(window_of(other)) == nullptr);
}

// #1205: a texture desc opens in the texture window, with "Open as data" to the generic one.
BOOST_AUTO_TEST_CASE(ATexture_OpensInTheTextureWindow)
{
	const res::tag texture = put("rock.txm.desc", R"json({"__type":"texture_2d_desc","__version":1,"header":{"wrap":"repeat"}})json");
	BOOST_TEST(host->has_own_window(texture));
	host->open(texture, false);
	edt::document* opened = context->documents().find_by_source(texture);
	BOOST_REQUIRE(opened != nullptr);
	BOOST_REQUIRE(host->owns(opened->id()));
	auto* window = dynamic_cast<edt::texture_window_panel*>(context->panels().find(edt::data_document_panel_id(opened->id())));
	BOOST_REQUIRE(window != nullptr);
	BOOST_TEST(window->model().wrap() == "repeat");
	BOOST_TEST(dynamic_cast<edt::material_window_panel*>(context->panels().find(edt::data_document_panel_id(opened->id()))) == nullptr);
	// The game layer goes and comes: the window's preview stage follows it.
	host->release_previews();
	host->rebuild_previews();
}

// An engine or package material (a lower layer) is refused as before: no window, and the reason is the document's (#1370 is
// its read-only view).
BOOST_AUTO_TEST_CASE(AMaterialOfALowerLayer_IsRefusedAsBefore)
{
	const fs::path lower = dir.path() / "lower";
	fs::create_directories(lower);
	{
		std::ofstream out(lower / "engine_material.desc", std::ios::binary);
		out << R"({"__type":"material_desc","__version":2})";
	}
	auto& resources = storage.require<res::resource_system>();
	resources.unregistrate_resolver(res::tag::default_protocol());
	resources.registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ lower, res_root },
		res::mount_access::read_write, res::write_policy::allow_all());
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return res_root; };
	layout.layers = [lower, top = res_root] { return std::vector<fs::path>{ lower, top }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	const res::tag engine_material{ "res://engine_material.desc" };

	edt::data_document probe(services, layout);
	const edt::open_result refused = probe.open(engine_material);
	BOOST_TEST(!refused.opened);
	BOOST_TEST(refused.error.find("lower layer") != std::string::npos);

	edt::data_document_host lowered(*context, services, [layout] { return layout; }, {});
	BOOST_TEST(lowered.has_own_window(engine_material));
	lowered.open(engine_material, false);
	lowered.open(engine_material, false, edt::data_window_kind::generic);
	BOOST_TEST(context->documents().find_by_source(engine_material) == nullptr);
	BOOST_TEST(open_documents() == 1u);
}

namespace {

edt::data_document::embedded_value embedded_speed(double speed = 3.0)
{
	return { json::object{ { "__type", "test.config" }, { "__version", 1 }, { "speed", speed } }, "Speed",
		[](const json::object&, const json::object&) { return edt::save_result::ok(); } };
}


edt::data_document_panel& window_of(edt::editor_context& context, const edt::document& document)
{
	edt::panel_base* found = context.panels().find(edt::data_document_panel_id(document.id()));
	auto* panel = dynamic_cast<edt::data_document_panel*>(found);
	BOOST_REQUIRE(panel != nullptr);
	return *panel;
}

void draw_frame(edt::panel_base& panel)
{
	ImGui::NewFrame();
	panel.render();
	ImGui::EndFrame();
}

void set_speed(edt::document& document, double speed)
{
	auto& data = static_cast<edt::data_document&>(document);
	BOOST_REQUIRE(data.edit([speed](json::value& shown) {
		shown.as_object()["speed"] = speed;
		return true;
	}));
}

}

BOOST_AUTO_TEST_CASE(OpenInstance_MakesAnInstanceLinkAndItsWindow_AnOpenOneIsFocusedNotOpenedAgain)
{
	edt::document_manager& documents = context->documents();
	const edt::document_id parent = documents.scene().id();
	std::string why;

	const std::optional<edt::document_id> first = host->open_instance(embedded_speed(), parent, "node:1/m", false, why);
	BOOST_REQUIRE_MESSAGE(first, why);
	BOOST_TEST((documents.link_kind_of(*first) == edt::link_kind::instance));
	BOOST_TEST(documents.link_parent(*first) == parent);
	BOOST_TEST(documents.link_anchor(*first) == "node:1/m");
	BOOST_TEST(host->owns(*first));
	BOOST_REQUIRE(documents.active() != nullptr);
	BOOST_TEST(documents.active()->id() == *first);

	documents.set_active(parent);
	const std::optional<edt::document_id> second = host->open_instance(embedded_speed(9.0), parent, "node:1/m", false, why);
	BOOST_REQUIRE(second.has_value());
	BOOST_TEST(*second == *first);
	BOOST_TEST(documents.active()->id() == *first);
	BOOST_TEST(documents.descendants_of(parent).size() == 1u);
}

BOOST_AUTO_TEST_CASE(OpenInstance_Quiet_LeavesTheActiveDocumentAlone)
{
	edt::document_manager& documents = context->documents();
	const edt::document_id parent = documents.scene().id();
	documents.set_active(parent);
	std::string why;

	const std::optional<edt::document_id> link = host->open_instance(embedded_speed(), parent, "node:2/m", true, why);

	BOOST_REQUIRE_MESSAGE(link, why);
	BOOST_TEST(host->owns(*link));
	BOOST_TEST(documents.active()->id() == parent);
}

BOOST_AUTO_TEST_CASE(OpenInstance_AParentThatIsNotOpen_AndAValueThatIsNoDocument_AreRefusedWithAReason)
{
	edt::document_manager& documents = context->documents();
	std::string why;

	BOOST_TEST(!host->open_instance(embedded_speed(), 99999, "node:1/m", false, why).has_value());
	BOOST_TEST(why == "the parent is not open");

	why.clear();
	edt::data_document::embedded_value broken = embedded_speed();
	broken.value.erase("__type");
	BOOST_TEST(!host->open_instance(std::move(broken), documents.scene().id(), "node:3/m", false, why).has_value());
	BOOST_TEST(!why.empty());
	BOOST_TEST(!documents.find_link(documents.scene().id(), "node:3/m").has_value());
}

namespace {

struct instance_window
{
	edt::document_id link = 0;
	edt::document* material = nullptr;
	edt::data_document_panel* window = nullptr;
	std::shared_ptr<int> writes = std::make_shared<int>(0);
};

instance_window open_instance_window(edt::data_document_host& host, edt::editor_context& context,
	std::string_view anchor)
{
	instance_window out;
	edt::data_document::embedded_value value = embedded_speed();
	value.sink = [writes = out.writes](const json::object&, const json::object&) {
		++*writes;
		return edt::save_result::ok();
	};
	std::string why;
	const std::optional<edt::document_id> link =
		host.open_instance(std::move(value), context.documents().scene().id(), anchor, false, why);
	BOOST_REQUIRE_MESSAGE(link, why);
	out.link = *link;
	out.material = context.documents().find(*link);
	out.window = &window_of(context, *out.material);
	draw_frame(*out.window);
	set_speed(*out.material, 8.0);
	return out;
}

}

BOOST_AUTO_TEST_CASE(AnInstanceWindow_SavesToInstanceByCtrlS_Once_AndUnderTheParentsBlockerTakesCtrlSWithTheReason)
{
	imgui_context imgui;
	std::optional<std::string> parent_blocker = "Play is running: stop it first";
	host->set_instance_write_blocker([&parent_blocker](edt::document_id) { return parent_blocker; });
	const instance_window opened = open_instance_window(*host, *context, "node:1/m");
	edt::data_document_panel& window = *opened.window;

	using enum edt::toolbar_button_id;
	const edt::toolbar_state blocked = window.toolbar();
	BOOST_TEST((window.link_context() == edt::toolbar_context::instance));
	BOOST_TEST(edt::find_button(blocked, save) == nullptr);
	BOOST_TEST(edt::find_button(blocked, save_to_asset) == nullptr);
	BOOST_TEST(edt::find_button(blocked, save_as_new) == nullptr);
	const edt::toolbar_button* to_instance = edt::find_button(blocked, save_to_instance);
	BOOST_REQUIRE(to_instance != nullptr);
	BOOST_TEST(!to_instance->enabled);
	BOOST_TEST(to_instance->hint.find("Play") != std::string::npos);
	// Ctrl+S is the window's: the level is not saved instead, the window says why.
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(*opened.writes == 0);
	BOOST_TEST(window.error().find("Play") != std::string::npos);
	window.press(save_to_instance);
	BOOST_TEST(*opened.writes == 0);

	parent_blocker.reset();
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(*opened.writes == 1);
	BOOST_TEST(!opened.material->is_dirty());
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(*opened.writes == 1);
	BOOST_TEST(window.error() == "no unsaved changes");
}

BOOST_AUTO_TEST_CASE(AnInstanceWindow_RevertsThroughItsOwner_AndSaysWhyNot_AndNotInPlay)
{
	imgui_context imgui;
	bool playing = true;
	host->set_edits_locked([&playing] { return playing; });
	std::vector<edt::document_id> reverted;
	std::optional<std::string> refusal = "not a link of an instance value";
	host->set_instance_revert([&reverted, &refusal](edt::document_id link) {
		reverted.push_back(link);
		return refusal;
	});
	const instance_window opened = open_instance_window(*host, *context, "node:5/m");
	edt::data_document_panel& window = *opened.window;

	window.press(edt::toolbar_button_id::revert);
	BOOST_TEST(reverted.empty());
	BOOST_TEST(context->dialogs().pending() == 0u);
	BOOST_TEST(window.error().find("Play") != std::string::npos);

	playing = false;
	window.press(edt::toolbar_button_id::revert);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST((reverted == std::vector<edt::document_id>{ opened.link }));
	BOOST_TEST(window.error() == "not a link of an instance value");
	BOOST_TEST(opened.material->is_dirty());
}

BOOST_AUTO_TEST_CASE(AnOrphanWindow_OffersDiscardOnly_WhichClosesItWithoutAQuestion)
{
	imgui_context imgui;
	edt::document_manager& documents = context->documents();
	const instance_window opened = open_instance_window(*host, *context, "node:4/m");
	edt::data_document_panel& window = *opened.window;
	// The instance node of the link is not in the level: following the level makes it an orphan, as a removal does.
	edt::follow_instance_material(documents, scene, { "no such world", { 4 }, { 1 }, "mesh" }, opened.link);
	BOOST_REQUIRE((documents.link_kind_of(opened.link) == edt::link_kind::orphan));

	using enum edt::toolbar_button_id;
	const edt::toolbar_state state = window.toolbar();
	BOOST_TEST((window.link_context() == edt::toolbar_context::orphan));
	BOOST_REQUIRE(state.buttons.size() == 1u);
	BOOST_TEST((state.buttons.front().id == discard));
	BOOST_TEST(state.buttons.front().enabled);
	BOOST_TEST(state.buttons.front().hint == "Drops the edits and closes the window");
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(window.error().find("is gone") != std::string::npos);
	window.press(save_to_instance);
	window.press(revert);
	host->request_save(opened.link);
	BOOST_TEST(*opened.writes == 0);
	BOOST_TEST(opened.material->is_dirty());

	window.press(discard);
	// The window goes through its own close at the next frame, drawn as the editor draws it (the registry keeps it
	// while it draws).
	ImGui::NewFrame();
	context->panels().render_all();
	ImGui::EndFrame();
	BOOST_TEST(context->dialogs().pending() == 0u);
	BOOST_TEST(!host->owns(opened.link));
	BOOST_TEST(documents.find(opened.link) == nullptr);
	BOOST_TEST(*opened.writes == 0);
}

BOOST_AUTO_TEST_CASE(ADirtyOrphan_ClosedWithSave_StaysOpenWithTheReason_AndIsNotSaved)
{
	imgui_context imgui;
	edt::document_manager& documents = context->documents();
	const instance_window opened = open_instance_window(*host, *context, "node:6/m");
	BOOST_REQUIRE(documents.make_orphan(opened.link, edt::orphan_reason::parent_closed));

	host->request_close(opened.link);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	answer_unsaved("save");
	BOOST_TEST(host->owns(opened.link));
	BOOST_TEST(*opened.writes == 0);
	BOOST_TEST(opened.window->error().find("was closed") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(CtrlS_PressesTheActiveDataWindowsSave_OnlyWhileTheButtonIsOn)
{
	imgui_context imgui;
	edt::document& config = open_config();
	edt::data_document_panel& window = window_of(*context, config);
	draw_frame(window);
	BOOST_REQUIRE(context->documents().active() == &config);
	// Nothing to save: the button is off and Ctrl+S goes on to the level, as before (#1404).
	BOOST_TEST(!host->press_default_of_active());

	make_dirty(config);
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(!config.is_dirty());
	BOOST_TEST(read_text("config.desc").find("5") != std::string::npos);

	set_speed(config, 7.0);
	context->documents().set_active(context->documents().scene().id());
	BOOST_TEST(!host->press_default_of_active());
	BOOST_TEST(config.is_dirty());
}

BOOST_AUTO_TEST_CASE(CtrlS_PressesNothing_InAWindowThatIsClosedOrNotDrawn)
{
	imgui_context imgui;
	edt::document& config = open_config();
	edt::data_document_panel& window = window_of(*context, config);
	make_dirty(config);
	// Not drawn yet.
	BOOST_TEST(!host->press_default_of_active());

	draw_frame(window);
	window.set_open(false);
	draw_frame(window);
	BOOST_TEST(!host->press_default_of_active());
	BOOST_TEST(config.is_dirty());
}

BOOST_AUTO_TEST_CASE(InPlay_SaveAndRevertAreOff_WithTheReason_AndCtrlSPressesNothing)
{
	imgui_context imgui;
	bool playing = true;
	host->set_edits_locked([&playing] { return playing; });
	edt::document& config = open_config();
	edt::data_document_panel& window = window_of(*context, config);
	draw_frame(window);
	make_dirty(config);

	const edt::toolbar_state state = window.toolbar();
	const edt::toolbar_button* save = edt::find_button(state, edt::toolbar_button_id::save);
	const edt::toolbar_button* revert = edt::find_button(state, edt::toolbar_button_id::revert);
	BOOST_REQUIRE(save != nullptr);
	BOOST_REQUIRE(revert != nullptr);
	BOOST_TEST(!save->enabled);
	BOOST_TEST(save->hint.find("Play") != std::string::npos);
	BOOST_TEST(!revert->enabled);
	BOOST_TEST(!host->press_default_of_active());
	BOOST_TEST(config.is_dirty());

	playing = false;
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(!config.is_dirty());
}

BOOST_AUTO_TEST_CASE(CtrlS_UnderAWriteBlocker_PressesNothing)
{
	imgui_context imgui;
	host.reset();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return res_root; };
	layout.layers = [this] { return std::vector<fs::path>{ res_root }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	layout.write_blocker = [] { return std::optional<std::string>("a migration runs"); };
	host = std::make_unique<edt::data_document_host>(*context, services, [layout] { return layout; },
		[](edt::document&) {});
	edt::document& config = open_config();
	edt::data_document_panel& window = window_of(*context, config);
	draw_frame(window);
	make_dirty(config);

	const edt::toolbar_state state = window.toolbar();
	BOOST_TEST(edt::default_button(state)->hint == "a migration runs");
	BOOST_TEST(!host->press_default_of_active());
	BOOST_TEST(config.is_dirty());
}

BOOST_AUTO_TEST_CASE(CtrlS_Twice_OnAFileThatChangedOnDisk_AsksOnce)
{
	imgui_context imgui;
	edt::document& config = open_config();
	draw_frame(window_of(*context, config));
	make_dirty(config);
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	BOOST_TEST(host->press_default_of_active());
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(context->dialogs().list().size() == 1u);

	// Cancel: the next Ctrl+S asks again.
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 2 } }).ok);
	BOOST_TEST(context->dialogs().list().empty());
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(context->dialogs().list().size() == 1u);
}

BOOST_AUTO_TEST_CASE(Revert_OfADirtyDocument_AsksBeforeItReloads)
{
	imgui_context imgui;
	edt::document& config = open_config();
	edt::data_document_panel& window = window_of(*context, config);
	draw_frame(window);
	make_dirty(config);

	window.press(edt::toolbar_button_id::revert);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(config.is_dirty());
	BOOST_REQUIRE(context->dialogs().answer(context->dialogs().list().front().id, json::object{ { "index", 0 } }).ok);
	BOOST_TEST(!config.is_dirty());
}

BOOST_AUTO_TEST_CASE(AChildWindow_ShowsTheUnsavedEditsOfItsOpenParent_AndItsFileOnceTheParentIsClosedWithoutSaving)
{
	edt::document& parent = open_config();
	const res::tag child_tag = put("child.desc", R"({"__type":"test.config","__parent":"res://config.desc"})");
	host->open(child_tag, true);
	auto* child = static_cast<edt::data_document*>(context->documents().find_by_source(child_tag));
	BOOST_REQUIRE(child != nullptr);
	BOOST_TEST(child->shown().at("speed").to_number<double>() == 2.0);

	make_dirty(parent);
	host->follow_parents();

	BOOST_TEST(child->shown().at("speed").to_number<double>() == 5.0);
	BOOST_REQUIRE(child->unsaved_parents().size() == 1u);
	BOOST_TEST(child->unsaved_parents()[0].view() == std::string_view{ "res://config.desc" });
	BOOST_TEST(!child->is_dirty());
	BOOST_TEST(child->inherited().at("speed").to_number<double>() == 2.0);

	host->request_close(parent.id());
	answer_unsaved("discard");

	BOOST_TEST(child->shown().at("speed").to_number<double>() == 2.0);
	BOOST_TEST(child->unsaved_parents().empty());
	BOOST_TEST(read_text("config.desc").find("5") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(AnInstanceWindow_ShowsTheUnsavedEditsOfTheOpenFileUnderIt_ThroughTheHost)
{
	edt::document& parent = open_config();
	edt::data_document::embedded_value value{
		json::object{ { "__type", "test.config" }, { "__version", 1 }, { "__parent", "res://config.desc" } }, "Speed",
		[](const json::object&, const json::object&) { return edt::save_result::ok(); } };
	std::string why;
	const std::optional<edt::document_id> link =
		host->open_instance(std::move(value), context->documents().scene().id(), "node:20/m", true, why);
	BOOST_REQUIRE_MESSAGE(link, why);
	auto* instance = static_cast<edt::data_document*>(context->documents().find(*link));
	BOOST_REQUIRE(instance != nullptr);
	BOOST_TEST(instance->shown().at("speed").to_number<double>() == 2.0);

	make_dirty(parent);
	host->follow_parents();

	BOOST_TEST(instance->shown().at("speed").to_number<double>() == 5.0);
	BOOST_TEST(instance->unsaved_parents().size() == 1u);
	BOOST_TEST(!instance->is_dirty());
}

BOOST_AUTO_TEST_CASE(AWindowTwoFilesBelowAnOpenParent_ShowsItsUnsavedEdits_ThroughTheFileBetween)
{
	edt::document& grand = open_config("grand.desc");
	put("mid.desc", R"({"__type":"test.config","__parent":"res://grand.desc"})");
	const res::tag child_tag = put("child.desc", R"({"__type":"test.config","__parent":"res://mid.desc"})");
	host->open(child_tag, true);
	auto* child = static_cast<edt::data_document*>(context->documents().find_by_source(child_tag));
	BOOST_REQUIRE(child != nullptr);
	BOOST_TEST(child->shown().at("speed").to_number<double>() == 2.0);

	make_dirty(grand);
	host->follow_parents();

	BOOST_TEST(child->shown().at("speed").to_number<double>() == 5.0);
	BOOST_REQUIRE(child->unsaved_parents().size() == 1u);
	BOOST_TEST(child->unsaved_parents()[0].view() == std::string_view{ "res://grand.desc" });
}

namespace {

// The calls of asset_open_component a window's Save to asset and Save as new... run (#1403 PR 4), as a test sees them.
struct fake_asset_calls
{
	std::vector<edt::document_id> to_asset;
	std::vector<std::string> as_new;
	std::optional<std::string> to_asset_refusal;
	std::optional<std::string> to_asset_blocker;
	std::optional<std::string> as_new_blocker;
	std::function<res::tag(const std::string& folder, const std::string& name)> make_file;
	edt::usage_answer users{ true, 1, { "res://levels/a.level.desc" }, true };
	bool no_database = false;

	void install(edt::data_document_host& host)
	{
		host.set_instance_asset_ports({
			.save_to_asset = [this](edt::document_id link) {
				to_asset.push_back(link);
				return to_asset_refusal;
			},
			.save_as_new = [this](edt::document_id, const std::string& folder, const std::string& name,
				res::tag& created) -> std::optional<std::string> {
				as_new.push_back(folder + "|" + name);
				if (!make_file) return std::string{ "nothing makes files here" };
				created = make_file(folder, name);
				return std::nullopt;
			},
			.save_to_asset_blocker = [this](edt::document_id) { return to_asset_blocker; },
			.save_as_new_blocker = [this](edt::document_id) { return as_new_blocker; },
			.asset_of = [](edt::document_id) { return std::optional<res::tag>(res::tag{ "res://face.mat.desc" }); },
		});
		host.set_usages([this](const res::tag&) {
			return no_database ? std::nullopt : std::optional<edt::usage_answer>(users);
		});
	}
};

void answer_choice(edt::editor_context& context, std::size_t index)
{
	const auto pending = context.dialogs().list();
	BOOST_REQUIRE(pending.size() == 1u);
	BOOST_REQUIRE(pending.front().kind == "choice");
	BOOST_REQUIRE(context.dialogs().answer(pending.front().id, json::object{ { "index", index } }).ok);
}

void answer_path(edt::editor_context& context, std::string_view path)
{
	const auto pending = context.dialogs().list();
	BOOST_REQUIRE(pending.size() == 1u);
	BOOST_REQUIRE(context.dialogs().answer(pending.front().id, json::object{ { "path", std::string(path) } }).ok);
}

}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfOneUser_WritesAtOnce_OfThree_AsksFirst_AndCancelWritesNothing)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	const instance_window opened = open_instance_window(*host, *context, "node:7/m");
	edt::data_document_panel& window = *opened.window;

	using enum edt::toolbar_button_id;
	const edt::toolbar_state state = window.toolbar();
	const std::vector<edt::toolbar_button_id> expected{ save_to_instance, save_to_asset, save_as_new, revert };
	std::vector<edt::toolbar_button_id> ids;
	for (const edt::toolbar_button& button : state.buttons) ids.push_back(button.id);
	BOOST_TEST((ids == expected));
	const edt::toolbar_button* to_asset = edt::find_button(state, save_to_asset);
	BOOST_REQUIRE(to_asset != nullptr);
	BOOST_TEST(to_asset->label == "Save to asset (1 user)");
	BOOST_TEST(to_asset->enabled);
	BOOST_TEST(to_asset->hint == edt::k_save_to_asset_note);

	window.press(save_to_asset);
	BOOST_TEST(context->dialogs().pending() == 0u);
	BOOST_TEST((calls.to_asset == std::vector<edt::document_id>{ opened.link }));

	calls.users = edt::usage_answer{ true, 3, { "res://a.desc", "res://b.desc", "res://c.desc" }, true };
	window.press(save_to_asset);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	BOOST_TEST(context->dialogs().list().front().text.find("res://b.desc") != std::string::npos);
	BOOST_TEST(context->dialogs().list().front().text.find("the material file stays written") != std::string::npos);
	answer_choice(*context, 1);
	BOOST_TEST(calls.to_asset.size() == 1u);

	window.press(save_to_asset);
	answer_choice(*context, 0);
	BOOST_TEST(calls.to_asset.size() == 2u);
	BOOST_TEST(*opened.writes == 0);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WhileTheUsersAreCounted_WaitsWithoutBlocking_AndGoesOnOnceTheCountIsThere)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.users = edt::usage_answer{};
	const instance_window opened = open_instance_window(*host, *context, "node:8/m");
	edt::data_document_panel& window = *opened.window;

	const edt::toolbar_state waiting = window.toolbar();
	const edt::toolbar_button* counting = edt::find_button(waiting, edt::toolbar_button_id::save_to_asset);
	BOOST_REQUIRE(counting != nullptr);
	BOOST_TEST(counting->label == "Save to asset (...)");
	window.press(edt::toolbar_button_id::save_to_asset);
	window.press(edt::toolbar_button_id::save_to_asset);
	host->tick();
	BOOST_TEST(calls.to_asset.empty());
	BOOST_TEST(context->dialogs().pending() == 0u);

	calls.users = edt::usage_answer{ true, 2, { "res://a.desc", "res://b.desc" }, true };
	host->tick();
	answer_choice(*context, 0);
	host->tick();
	BOOST_TEST((calls.to_asset == std::vector<edt::document_id>{ opened.link }));
}

BOOST_AUTO_TEST_CASE(SaveToAsset_ItsBlockerTurnsItOffWithTheReason_AndARefusalIsShownInTheWindow)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.to_asset_blocker = "res://face.mat.desc belongs to a lower layer: use Save as new";
	const instance_window opened = open_instance_window(*host, *context, "node:9/m");
	edt::data_document_panel& window = *opened.window;

	const edt::toolbar_state blocked = window.toolbar(true);
	const edt::toolbar_button* off = edt::find_button(blocked, edt::toolbar_button_id::save_to_asset);
	BOOST_REQUIRE(off != nullptr);
	BOOST_TEST(!off->enabled);
	BOOST_TEST(off->hint == *calls.to_asset_blocker);
	window.press(edt::toolbar_button_id::save_to_asset);
	BOOST_TEST(calls.to_asset.empty());
	BOOST_TEST(window.error() == *calls.to_asset_blocker);
	// Ctrl+S never writes the asset: it is Save to instance's.
	BOOST_TEST(host->press_default_of_active());
	BOOST_TEST(*opened.writes == 1);

	calls.to_asset_blocker.reset();
	calls.to_asset_refusal = "res://face.mat.desc changed on disk";
	window.press(edt::toolbar_button_id::save_to_asset);
	BOOST_TEST(calls.to_asset.size() == 1u);
	BOOST_TEST(window.error() == *calls.to_asset_refusal);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_OfAnInstance_AsksForThePath_MakesTheFile_AndKeepsTheWindow)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.make_file = [this](const std::string&, const std::string& name) {
		return put(name + ".desc", R"({"__type":"test.config","speed":8.0})");
	};
	const instance_window opened = open_instance_window(*host, *context, "node:10/m");
	edt::data_document_panel& window = *opened.window;
	const std::size_t before = open_documents();

	window.press(edt::toolbar_button_id::save_as_new);
	answer_path(*context, "res://mats/face_variant");

	BOOST_TEST((calls.as_new == std::vector<std::string>{ "mats|face_variant" }));
	BOOST_TEST(host->owns(opened.link));
	BOOST_TEST((context->documents().link_kind_of(opened.link) == edt::link_kind::instance));
	BOOST_TEST(open_documents() == before);
	BOOST_TEST(window.error().empty());
}

BOOST_AUTO_TEST_CASE(SaveAsNew_ARefusedName_IsShownInTheWindow_AndNothingOpens)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	const instance_window opened = open_instance_window(*host, *context, "node:11/m");
	edt::data_document_panel& window = *opened.window;
	const std::size_t before = open_documents();

	window.press(edt::toolbar_button_id::save_as_new);
	answer_path(*context, "face_variant");

	BOOST_TEST((calls.as_new == std::vector<std::string>{ "|face_variant" }));
	BOOST_TEST(window.error() == "nothing makes files here");
	BOOST_TEST(open_documents() == before);

	calls.as_new_blocker = "Play is running: stop it first";
	const edt::toolbar_state blocked = window.toolbar(true);
	const edt::toolbar_button* off = edt::find_button(blocked, edt::toolbar_button_id::save_as_new);
	BOOST_REQUIRE(off != nullptr);
	BOOST_TEST(!off->enabled);
	window.press(edt::toolbar_button_id::save_as_new);
	BOOST_TEST(context->dialogs().pending() == 0u);
	BOOST_TEST(calls.as_new.size() == 1u);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_OfAnOrphan_OpensTheNewFile_AndClosesTheOrphanWithoutAQuestion)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	res::tag made;
	calls.make_file = [this, &made](const std::string&, const std::string& name) {
		made = put(name + ".desc", R"({"__type":"test.config","speed":8.0})");
		return made;
	};
	edt::document_manager& documents = context->documents();
	const instance_window opened = open_instance_window(*host, *context, "node:12/m");
	edt::data_document_panel& window = *opened.window;
	edt::follow_instance_material(documents, scene, { "no such world", { 12 }, { 1 }, "mesh" }, opened.link);
	BOOST_REQUIRE((documents.link_kind_of(opened.link) == edt::link_kind::orphan));

	using enum edt::toolbar_button_id;
	const edt::toolbar_state state = window.toolbar();
	std::vector<edt::toolbar_button_id> ids;
	for (const edt::toolbar_button& button : state.buttons) ids.push_back(button.id);
	BOOST_TEST((ids == std::vector<edt::toolbar_button_id>{ save_as_new, discard }));
	BOOST_TEST((edt::default_button(state)->id == save_as_new));

	BOOST_TEST(host->press_default_of_active());
	answer_path(*context, "orphan_kept");

	edt::document* file = documents.find_by_source(made);
	BOOST_REQUIRE(file != nullptr);
	BOOST_TEST((documents.link_kind_of(file->id()) == edt::link_kind::asset));
	ImGui::NewFrame();
	context->panels().render_all();
	ImGui::EndFrame();
	BOOST_TEST(context->dialogs().pending() == 0u);
	BOOST_TEST(!host->owns(opened.link));
	BOOST_TEST(documents.find(opened.link) == nullptr);
	BOOST_TEST(*opened.writes == 0);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_PressedTwiceWhileItsQuestionIsOpen_AsksOnce_AndWritesOnce)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.users = edt::usage_answer{ true, 3, { "res://a.desc", "res://b.desc", "res://c.desc" }, true };
	const instance_window opened = open_instance_window(*host, *context, "node:30/m");
	edt::data_document_panel& window = *opened.window;

	window.press(edt::toolbar_button_id::save_to_asset);
	window.press(edt::toolbar_button_id::save_to_asset);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	answer_choice(*context, 0);

	BOOST_TEST(calls.to_asset.size() == 1u);
	window.press(edt::toolbar_button_id::save_to_asset);
	BOOST_TEST(context->dialogs().list().size() == 1u, "answered, the next press asks again");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_AnsweredAfterItsWindowClosed_WritesNothing)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.users = edt::usage_answer{ true, 3, { "res://a.desc", "res://b.desc", "res://c.desc" }, true };
	const instance_window opened = open_instance_window(*host, *context, "node:31/m");
	opened.window->press(edt::toolbar_button_id::save_to_asset);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	const edt::dialog_service::dialog_id question = context->dialogs().list().front().id;

	host->close(opened.link);
	const instance_window again = open_instance_window(*host, *context, "node:31/m");
	BOOST_REQUIRE(context->dialogs().answer(question, json::object{ { "index", 0 } }).ok);

	BOOST_TEST(calls.to_asset.empty());
	again.window->press(edt::toolbar_button_id::save_to_asset);
	BOOST_TEST(context->dialogs().pending() == 1u, "the new window asks its own question");
}

BOOST_AUTO_TEST_CASE(SaveAsNew_ACancelledPathQuestion_LetsTheNextPressAskAgain_ATwiceOpenOneAsksOnce)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	const instance_window opened = open_instance_window(*host, *context, "node:32/m");
	edt::data_document_panel& window = *opened.window;

	window.press(edt::toolbar_button_id::save_as_new);
	window.press(edt::toolbar_button_id::save_as_new);
	BOOST_REQUIRE(context->dialogs().list().size() == 1u);
	const edt::dialog_service::dialog_id path = context->dialogs().list().front().id;
	BOOST_REQUIRE(context->dialogs().answer(path, json::object{ { "cancel", true } }).ok);
	BOOST_REQUIRE(context->dialogs().pending() == 0u);

	window.press(edt::toolbar_button_id::save_as_new);
	BOOST_TEST(context->dialogs().pending() == 1u);
	BOOST_TEST(calls.as_new.empty());
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WaitingForACountThatCanNoLongerBeTaken_RunsTheCallForItsReason)
{
	imgui_context imgui;
	fake_asset_calls calls;
	calls.install(*host);
	calls.users = edt::usage_answer{};
	calls.to_asset_refusal = "the value has no material file under it: use Save as new";
	const instance_window opened = open_instance_window(*host, *context, "node:33/m");
	opened.window->press(edt::toolbar_button_id::save_to_asset);
	host->tick();
	BOOST_REQUIRE(calls.to_asset.empty());

	calls.no_database = true;
	host->tick();

	BOOST_TEST(calls.to_asset.size() == 1u);
	BOOST_TEST(opened.window->error() == *calls.to_asset_refusal);
}

// #1628: the host follows its pipeline windows each frame, and a closed or shut down window takes its copy with it.
BOOST_AUTO_TEST_CASE(AnEditedPipeline_HasALiveCopyFromTheNextTick_UntilItIsClosedWithoutSavingOrTheHostShutsDown)
{
	const res::tag copy{ "memory://editor/pipeline/1.pipeline.desc" };
	const res::tag file = put("main.pipeline.desc", R"({"__type":"pipeline_desc","__version":1,"passes":[]})");
	auto& resources = storage.require<res::resource_system>();
	const auto edit = [this, &file] {
		host->open(file, false);
		edt::document* document = context->documents().find_by_source(file);
		BOOST_REQUIRE(document != nullptr);
		BOOST_REQUIRE(static_cast<edt::data_document&>(*document).edit([](json::value& shown) {
			shown.as_object()["targets"] = json::parse(R"({"depth":{"format":"D32","size":"view"}})");
			return true;
		}));
		return document->id();
	};

	const edt::document_id id = edit();
	BOOST_TEST(!resources.exists(copy));
	host->tick();
	BOOST_TEST(resources.exists(copy));

	host->request_close(id);
	answer_unsaved("discard");
	BOOST_TEST(!host->owns(id));
	BOOST_TEST(!resources.exists(copy));
	BOOST_TEST(read_text("main.pipeline.desc").find("depth") == std::string::npos);

	(void)edit();
	host->tick();
	const res::tag second{ "memory://editor/pipeline/2.pipeline.desc" };
	BOOST_TEST(resources.exists(second));
	host->shutdown();
	BOOST_TEST(!resources.exists(second));
}

// #1476: "Preview" of a clip's window takes the node selected in the level, not one inside an instance.
BOOST_AUTO_TEST_CASE(ATimelinesPreview_IsOfferedOnTheSelectedNodeOfTheLevel)
{
	const res::tag clip = put("clip.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[]})");
	host->open(clip, false);
	edt::document* opened = context->documents().find_by_source(clip);
	BOOST_REQUIRE(opened != nullptr);
	edt::panel_base* window = context->panels().find(edt::data_document_panel_id(opened->id()));
	BOOST_REQUIRE(window != nullptr);

	imgui_context ui;
	const auto offers_no_object = [&] {
		std::string text;
		for (int frame = 0; frame < 3; ++frame) {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
			ImGui::SetNextWindowSize(ImVec2(800.f, 600.f), ImGuiCond_Always);
			ImGui::LogToBuffer();
			window->render();
			text = ImGui::GetCurrentContext()->LogBuffer.c_str();
			ImGui::LogFinish();
			ImGui::EndFrame();
		}
		BOOST_REQUIRE_MESSAGE(text.find("Preview") != std::string::npos, text);
		return text.find("select an object") != std::string::npos;
	};
	BOOST_TEST(offers_no_object());

	edt::selection selected;
	selected.document = context->documents().scene().id();
	selected.world = "w0";
	selected.path = { 0xd1 };
	context->selection().select(selected);
	BOOST_TEST(!offers_no_object());

	selected.target = { 0xe1 };
	context->selection().select(selected);
	BOOST_TEST(offers_no_object());
}

BOOST_AUTO_TEST_SUITE_END()
