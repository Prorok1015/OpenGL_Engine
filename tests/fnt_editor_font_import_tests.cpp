#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include "test_temp_dir.hpp"
#include "edt_file_menu.h"
#include "edt_font_import.h"
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_job_service.h>
#include <snk/command/cmd_policy.h>
#include <snk/resource/res_asset_meta.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// #1652, US-68-C: the import of a font file. Four new files in the project's top layer, the font proved to load before anything is
// written, nothing left behind when a write fails, an agent's source looked at only after approval.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

std::string text_of(const json::value& value)
{
	return std::string(value.as_string());
}

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::string shipped_font()
{
	return read_file(fs::path(SNK_CORE_RES_DIR) / "fonts" / "NotoSans-Regular.ttf");
}

std::span<const std::byte> as_bytes(const std::string& text)
{
	return std::as_bytes(std::span(text));
}

struct font_fixture
{
	font_fixture()
	{
		fs::create_directories(lower());
		fs::create_directories(top());
		source = fs::weakly_canonical(dir.write("outside/NotoSans-Regular.ttf", font_text));
		importer = std::make_unique<edt::font_importer>(jobs, options());
	}

	fs::path lower() const { return dir.path() / "engine"; }
	fs::path top() const { return dir.path() / "project" / "res"; }

	edt::font_import_options options()
	{
		edt::font_import_options result;
		result.resource_layers = [this] { return std::vector<fs::path>{ lower(), top() }; };
		result.resources_path = [this] { return top(); };
		result.project_open = [this] { return project_open; };
		result.drive_type = [](char) { return edt::k_drive_fixed; };
		result.mount_table = []() -> std::optional<std::string> { return std::string("/dev/sda1 / ext4 rw 0 0\n"); };
		result.blocker = [this]() -> std::optional<std::string> { return blocked; };
		result.written = [this](const std::vector<res::tag>& tags) { reported = tags; };
		result.max_agent_bytes = max_agent_bytes;
		result.max_person_bytes = max_person_bytes;
		result.fail_step = [this](std::string_view step) { return step == failing_step; };
		return result;
	}

	edt::font_import_request request(std::optional<std::string> folder = std::nullopt, std::string name = {}) const
	{
		edt::font_import_request out;
		out.path = source.string();
		out.folder = std::move(folder);
		out.name = std::move(name);
		return out;
	}

	std::optional<edt::job_service::job_info> run(const edt::font_import_request& wanted)
	{
		const edt::font_importer::started started = importer->start(wanted, cmd::origin::ui());
		BOOST_REQUIRE_MESSAGE(started.ok(), started.error);
		test_util::pump(tasks);
		return jobs.info(started.job);
	}

	json::object imported(const edt::font_import_request& wanted)
	{
		const auto info = run(wanted);
		BOOST_REQUIRE(info.has_value());
		BOOST_REQUIRE_MESSAGE(info->status == edt::job_status::done, info->error);
		BOOST_REQUIRE(info->result.has_value());
		return info->result->as_object();
	}

	bool nothing_written(std::string_view folder = "fonts") const
	{
		const fs::path where = top() / folder;
		std::error_code ec;
		return !fs::exists(where, ec) || fs::is_empty(where, ec);
	}

	void replace_source(const std::string& bytes)
	{
		source = fs::weakly_canonical(dir.write("outside/NotoSans-Regular.ttf", bytes));
	}

	test_util::temp_dir dir{ "font_import" };
	const std::string font_text = shipped_font();
	fs::path source;
	ds::task_system tasks{ test_util::manual_tasks() };
	edt::job_service jobs{ tasks };
	std::unique_ptr<edt::font_importer> importer;
	std::optional<std::string> blocked;
	std::string failing_step;
	std::vector<res::tag> reported;
	const cmd::origin agent = cmd::origin::agent("session-1");
	bool project_open = true;
	std::uintmax_t max_agent_bytes = 64ull * 1024ull * 1024ull;
	std::uintmax_t max_person_bytes = 64ull * 1024ull * 1024ull;
};

}

BOOST_FIXTURE_TEST_SUITE(FntEditorFontImport, font_fixture)

BOOST_AUTO_TEST_CASE(AnImport_WritesTheFontItsDescAndTheirSidecars)
{
	const json::object done = imported(request());
	BOOST_CHECK_EQUAL(text_of(done.at("font")), "res://fonts/NotoSans-Regular.ttf");
	BOOST_CHECK_EQUAL(text_of(done.at("resource")), "res://fonts/NotoSans-Regular.ttf.resource");
	BOOST_CHECK_EQUAL(text_of(done.at("desc")), "res://fonts/NotoSans-Regular.font.desc");
	BOOST_CHECK_EQUAL(text_of(done.at("desc_resource")), "res://fonts/NotoSans-Regular.font.desc.resource");
	BOOST_CHECK_NE(text_of(done.at("guid")), text_of(done.at("desc_guid")));

	BOOST_CHECK(read_file(top() / "fonts" / "NotoSans-Regular.ttf") == font_text);

	const std::string meta_text = read_file(top() / "fonts" / "NotoSans-Regular.ttf.resource");
	const res::asset_meta_result meta = res::read_asset_meta(meta_text);
	BOOST_REQUIRE(meta);
	BOOST_CHECK_EQUAL(meta.meta->importer, "font");
	BOOST_CHECK_EQUAL(res::to_text(meta.meta->guid), text_of(done.at("guid")));
	BOOST_CHECK_EQUAL(json::serialize(meta.meta->settings), json::serialize(edt::font_importer::font_settings_json()));
	BOOST_CHECK_EQUAL(res::write_asset_meta(*meta.meta), meta_text);

	const json::object desc = json::parse(read_file(top() / "fonts" / "NotoSans-Regular.font.desc")).as_object();
	BOOST_CHECK_EQUAL(text_of(desc.at("__type")), "font_desc");
	const json::object& referenced = desc.at("source").as_object();
	BOOST_CHECK_EQUAL(text_of(referenced.at("path")), "res://fonts/NotoSans-Regular.ttf");
	BOOST_CHECK_EQUAL(text_of(referenced.at("guid")), text_of(done.at("guid")));

	const res::asset_meta_result desc_meta = res::read_asset_meta(read_file(top() / "fonts" / "NotoSans-Regular.font.desc.resource"));
	BOOST_REQUIRE(desc_meta);
	BOOST_CHECK(desc_meta.meta->importer.empty());
	BOOST_CHECK_EQUAL(res::to_text(desc_meta.meta->guid), text_of(done.at("desc_guid")));

	BOOST_CHECK(fs::is_empty(lower()));
	BOOST_REQUIRE_EQUAL(reported.size(), 4u);
	BOOST_CHECK_EQUAL(reported[0].view(), "res://fonts/NotoSans-Regular.ttf.resource");
	BOOST_CHECK_EQUAL(reported[1].view(), "res://fonts/NotoSans-Regular.font.desc.resource");
	BOOST_CHECK_EQUAL(reported[2].view(), "res://fonts/NotoSans-Regular.ttf");
	BOOST_CHECK_EQUAL(reported[3].view(), "res://fonts/NotoSans-Regular.font.desc");
}

BOOST_AUTO_TEST_CASE(TheFolderAndTheNameCanBeChosen_TheDescFollowsTheName)
{
	const json::object done = imported(request(std::string{ "ui/fonts" }, "Body.ttf"));
	BOOST_CHECK_EQUAL(text_of(done.at("font")), "res://ui/fonts/Body.ttf");
	BOOST_CHECK_EQUAL(text_of(done.at("desc")), "res://ui/fonts/Body.font.desc");
	BOOST_CHECK(fs::exists(top() / "ui" / "fonts" / "Body.font.desc.resource"));
}

BOOST_AUTO_TEST_CASE(ANameTakenInAnyLayer_IsNotImported_ForEachOfTheFourFiles)
{
	for (const char* taken : { "NotoSans-Regular.ttf", "NotoSans-Regular.ttf.resource", "NotoSans-Regular.font.desc",
		"NotoSans-Regular.font.desc.resource" }) {
		for (const fs::path& layer : { lower(), top() }) {
			BOOST_TEST_CONTEXT(std::string(taken) + " in " + layer.filename().string())
			{
				const fs::path file = layer / "fonts" / taken;
				fs::create_directories(file.parent_path());
				std::ofstream(file, std::ios::binary) << "mine";
				const edt::font_import_plan plan = importer->resolve(request(), true);
				BOOST_CHECK(!plan.ok());
				const edt::font_importer::started started = importer->start(request(), cmd::origin::ui());
				BOOST_CHECK(!started.ok());
				BOOST_CHECK_EQUAL(read_file(file), "mine");
				fs::remove(file);
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(ARequestThatCannotBeResolved_IsRefused)
{
	const auto code_of = [this](const edt::font_import_request& wanted) {
		const edt::font_import_plan plan = importer->resolve(wanted, true);
		BOOST_CHECK(!plan.ok());
		return plan.code;
	};
	project_open = false;
	BOOST_CHECK_EQUAL(code_of(request()), cmd::codes::disabled);
	project_open = true;

	edt::font_import_request wanted = request();
	wanted.path.clear();
	BOOST_CHECK_EQUAL(code_of(wanted), cmd::codes::invalid_args);
	wanted.path = "relative/font.ttf";
	BOOST_CHECK_EQUAL(code_of(wanted), cmd::codes::invalid_args);
	wanted.path = (dir.path() / "outside" / "missing.ttf").string();
	BOOST_CHECK_EQUAL(code_of(wanted), cmd::codes::not_found);
	wanted.path = (dir.path() / "outside").string();
	BOOST_CHECK_EQUAL(code_of(wanted), cmd::codes::invalid_args);

	BOOST_CHECK_EQUAL(code_of(request(std::nullopt, "Body.otf")), cmd::codes::invalid_args);
	BOOST_CHECK_EQUAL(code_of(request(std::string{ "../escape" })), cmd::codes::invalid_args);

	const fs::path text_file = fs::weakly_canonical(dir.write("outside/readme.txt", "x"));
	wanted = request();
	wanted.path = text_file.string();
	BOOST_CHECK_EQUAL(code_of(wanted), cmd::codes::invalid_args);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AFileOverTheLimit_IsRefused)
{
	max_person_bytes = font_text.size() - 1;
	importer = std::make_unique<edt::font_importer>(jobs, options());
	const edt::font_import_plan plan = importer->resolve(request(), true);
	BOOST_CHECK(!plan.ok());
	BOOST_CHECK_EQUAL(plan.code, cmd::codes::invalid_args);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AFileThatIsNoUsableTrueTypeFont_IsRefusedAndNothingIsWritten)
{
	const std::string truncated = font_text.substr(0, 200);
	const std::string garbage(4096, 'x');
	const std::string collection = std::string("ttcf") + std::string(4096, '\0');
	const std::string cff = std::string("OTTO") + std::string(4096, '\0');
	struct item
	{
		const char* label;
		std::string bytes;
		const char* why;
	};
	const std::vector<item> items{
		{ "truncated", truncated, "cannot be read" },
		{ "garbage", garbage, "not a TrueType font" },
		{ "collection", collection, ".ttc" },
		{ "cff", cff, "CFF" },
		{ "empty", std::string{}, "empty" },
	};
	for (const item& entry : items) {
		BOOST_TEST_CONTEXT(entry.label)
		{
			replace_source(entry.bytes);
			const auto info = [&] {
				const edt::font_importer::started started = importer->start(request(), cmd::origin::ui());
				if (!started.ok()) {
					BOOST_CHECK_MESSAGE(started.error.find(entry.why) != std::string::npos, started.error);
					return std::optional<edt::job_service::job_info>{};
				}
				test_util::pump(tasks);
				return jobs.info(started.job);
			}();
			if (info) {
				BOOST_CHECK(info->status == edt::job_status::failed);
				BOOST_CHECK_MESSAGE(info->error.find(entry.why) != std::string::npos, info->error);
			}
			BOOST_CHECK(nothing_written());
			BOOST_CHECK(reported.empty());
		}
	}
}

BOOST_AUTO_TEST_CASE(FontProblem_AcceptsTheShippedFont_AndSaysWhyForTheRest)
{
	std::vector<std::string> warnings;
	BOOST_CHECK_EQUAL(edt::font_importer::font_problem(as_bytes(font_text), &warnings), "");
	BOOST_CHECK(warnings.empty());
	BOOST_CHECK(!edt::font_importer::font_problem({}).empty());
	const std::string cff = std::string("OTTO") + std::string(64, '\0');
	BOOST_CHECK(edt::font_importer::font_problem(as_bytes(cff)).find("CFF") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AWriteThatFails_AtAnyOfTheFourSteps_LeavesNothing)
{
	for (const char* step : { "meta", "desc_meta", "font", "desc" }) {
		BOOST_TEST_CONTEXT(step)
		{
			failing_step = step;
			const auto info = run(request());
			BOOST_REQUIRE(info.has_value());
			BOOST_CHECK(info->status == edt::job_status::failed);
			BOOST_CHECK(nothing_written());
			BOOST_CHECK(reported.empty());
		}
	}
}

BOOST_AUTO_TEST_CASE(ATargetThatAppearsBeforeTheWrite_IsNotOverwritten_AndTheRestIsTakenBack)
{
	const edt::font_import_plan plan = importer->resolve(request(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	dir.write("project/res/fonts/NotoSans-Regular.font.desc", "someone else's");
	const edt::font_import_written written = edt::font_importer::write_files(top(), plan, as_bytes(font_text));
	BOOST_CHECK(!written.ok());
	BOOST_CHECK(!fs::exists(top() / "fonts" / "NotoSans-Regular.ttf.resource"));
	BOOST_CHECK(!fs::exists(top() / "fonts" / "NotoSans-Regular.font.desc.resource"));
	BOOST_CHECK(!fs::exists(top() / "fonts" / "NotoSans-Regular.ttf"));
	BOOST_CHECK_EQUAL(read_file(top() / "fonts" / "NotoSans-Regular.font.desc"), "someone else's");
	BOOST_CHECK_MESSAGE(written.error.find(dir.path().generic_string()) == std::string::npos, written.error);
}

BOOST_AUTO_TEST_CASE(AFailingWritesError_HoldsNoAbsolutePath)
{
	const edt::font_import_plan plan = importer->resolve(request(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	dir.write("project/res/fonts", "a file");
	const edt::font_import_written written = edt::font_importer::write_files(top(), plan, as_bytes(font_text));
	BOOST_REQUIRE(!written.ok());
	for (const std::string& part : { std::string("unit_test_tmp"), dir.path().string(), dir.path().generic_string(),
		top().string(), top().generic_string() }) {
		BOOST_CHECK_MESSAGE(written.error.find(part) == std::string::npos, written.error);
	}
}

BOOST_AUTO_TEST_CASE(WhileSomethingBlocks_OrAnImportRuns_NothingStarts)
{
	blocked = "Play is running";
	const edt::font_importer::started refused = importer->start(request(), cmd::origin::ui());
	BOOST_CHECK(!refused.ok());
	BOOST_CHECK_EQUAL(refused.code, cmd::codes::busy);
	blocked.reset();

	const edt::font_importer::started first = importer->start(request(), cmd::origin::ui());
	BOOST_REQUIRE_MESSAGE(first.ok(), first.error);
	BOOST_CHECK(importer->running());
	BOOST_CHECK_EQUAL(importer->start(request(std::string{ "other" }), cmd::origin::ui()).code, cmd::codes::busy);
	test_util::pump(tasks);
	BOOST_CHECK(!importer->running());
}

BOOST_AUTO_TEST_CASE(AnAgent_NeedsThePlanDescribedForThatVeryCall_AndForItsTicket)
{
	BOOST_CHECK_EQUAL(importer->start(request(), agent).code, cmd::codes::denied);

	const std::optional<std::string> question = importer->describe(request(), agent, "ticket-a");
	BOOST_REQUIRE(question.has_value());
	BOOST_CHECK(question->find("res://fonts/NotoSans-Regular.font.desc") != std::string::npos);
	BOOST_CHECK_EQUAL(importer->start(request(), agent, "ticket-b").code, cmd::codes::denied);

	BOOST_REQUIRE(importer->describe(request(), agent, "ticket-a").has_value());
	BOOST_CHECK_EQUAL(importer->start(request(std::string{ "other" }), agent, "ticket-a").code, cmd::codes::denied);

	BOOST_REQUIRE(importer->describe(request(), agent, "ticket-a").has_value());
	const edt::font_importer::started started = importer->start(request(), agent, "ticket-a");
	BOOST_REQUIRE_MESSAGE(started.ok(), started.error);
	test_util::pump(tasks);
	BOOST_CHECK(fs::exists(top() / "fonts" / "NotoSans-Regular.font.desc"));
	BOOST_CHECK_EQUAL(importer->start(request(), agent, "ticket-a").code, cmd::codes::denied);
}

BOOST_AUTO_TEST_CASE(AnAgentsQuestion_DoesNotLookAtTheSource)
{
	edt::font_import_request missing = request();
	missing.path = (dir.path() / "outside" / "missing.ttf").string();
	const std::optional<std::string> question = importer->describe(missing, agent);
	BOOST_REQUIRE(question.has_value());
	BOOST_CHECK_MESSAGE(question->find("This request will be refused") == std::string::npos, *question);
	BOOST_CHECK_EQUAL(importer->start(missing, agent).code, cmd::codes::not_found);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AnAgentsFileChangedAfterTheStart_FailsTheJob)
{
	BOOST_REQUIRE(importer->describe(request(), agent).has_value());
	const edt::font_importer::started started = importer->start(request(), agent);
	BOOST_REQUIRE_MESSAGE(started.ok(), started.error);
	{
		std::ofstream out(source, std::ios::binary | std::ios::app);
		out << "more";
	}
	test_util::pump(tasks);
	const auto info = jobs.info(started.job);
	BOOST_REQUIRE(info.has_value());
	BOOST_CHECK(info->status == edt::job_status::failed);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AnAgentsFileOverItsLimit_IsRefused)
{
	max_agent_bytes = font_text.size() - 1;
	importer = std::make_unique<edt::font_importer>(jobs, options());
	BOOST_REQUIRE(importer->describe(request(), agent).has_value());
	const edt::font_importer::started started = importer->start(request(), agent);
	BOOST_CHECK(!started.ok());
	BOOST_CHECK_EQUAL(started.code, cmd::codes::invalid_args);
	BOOST_CHECK_EQUAL(started.job, 0u);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AnAgentsNetworkSource_IsRefusedBeforeAnyDiskAccess)
{
	for (const std::string& path : { std::string("\\\\server\\share\\x.ttf"), std::string("//server/share/x.ttf") }) {
		BOOST_TEST_CONTEXT(path)
		{
			edt::font_import_request wanted = request();
			wanted.path = path;
			const std::optional<std::string> question = importer->describe(wanted, agent);
			BOOST_REQUIRE(question.has_value());
			BOOST_CHECK_MESSAGE(question->find("network share or a device path") != std::string::npos, *question);
			BOOST_CHECK_EQUAL(importer->start(wanted, agent).code, cmd::codes::denied);
		}
	}
}

BOOST_AUTO_TEST_CASE(APersonSees_BeforeImport_ThatTheFileIsNoFontTheImportTakes)
{
	struct item
	{
		const char* label;
		std::string bytes;
		const char* why;
	};
	const std::vector<item> items{
		{ "garbage", std::string(4096, 'x'), "not a TrueType font" },
		{ "collection", std::string("ttcf") + std::string(4096, '\0'), ".ttc" },
		{ "cff", std::string("OTTO") + std::string(4096, '\0'), "CFF" },
	};
	for (const item& entry : items) {
		BOOST_TEST_CONTEXT(entry.label)
		{
			replace_source(entry.bytes);
			edt::font_import_form form(*importer);
			form.open("fonts", source);
			BOOST_CHECK(!form.can_submit());
			BOOST_CHECK_MESSAGE(form.problem().find(entry.why) != std::string::npos, form.problem());
			const edt::font_import_plan plan = importer->resolve(request(), true);
			BOOST_CHECK_EQUAL(plan.code, cmd::codes::invalid_args);
		}
	}
}

BOOST_AUTO_TEST_CASE(AnAgentsQuestion_DoesNotSniffTheSource_ItsJobDoes)
{
	replace_source(std::string(4096, 'x'));
	const std::optional<std::string> question = importer->describe(request(), agent);
	BOOST_REQUIRE(question.has_value());
	BOOST_CHECK_MESSAGE(question->find("This request will be refused") == std::string::npos, *question);
	const edt::font_importer::started started = importer->start(request(), agent);
	BOOST_REQUIRE_MESSAGE(started.ok(), started.error);
	test_util::pump(tasks);
	const auto info = jobs.info(started.job);
	BOOST_REQUIRE(info.has_value());
	BOOST_CHECK(info->status == edt::job_status::failed);
	BOOST_CHECK_MESSAGE(info->error.find("not a TrueType font") != std::string::npos, info->error);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(AFontWithNoGlyphOfTheDefaultCharset_IsImportedWithAWarning)
{
	const std::string icons = read_file(fs::path(SNK_CORE_RES_DIR) / "fonts" / "lucide-icons.ttf");
	std::vector<std::string> warnings;
	const std::string why = edt::font_importer::font_problem(as_bytes(icons), &warnings);
	BOOST_REQUIRE_MESSAGE(why.empty(), why);
	BOOST_REQUIRE_EQUAL(warnings.size(), 1u);
	BOOST_CHECK_MESSAGE(warnings[0].find("no glyph of the default character set") != std::string::npos, warnings[0]);

	replace_source(icons);
	const json::object done = imported(request());
	BOOST_REQUIRE_EQUAL(done.at("warnings").as_array().size(), 1u);
}

BOOST_AUTO_TEST_CASE(AFontWhoseKerningTableIsDamaged_IsImportedWithAWarning)
{
	std::string damaged = font_text;
	const auto u16 = [&](std::size_t at) {
		return (static_cast<std::size_t>(static_cast<unsigned char>(damaged[at])) << 8) | static_cast<std::size_t>(static_cast<unsigned char>(damaged[at + 1]));
	};
	std::size_t offset = 0;
	std::size_t length = 0;
	for (std::size_t i = 0; i < u16(4); ++i) {
		const std::size_t record = 12 + 16 * i;
		if (damaged.compare(record, 4, "GPOS") == 0) {
			offset = (u16(record + 8) << 16) | u16(record + 10);
			length = (u16(record + 12) << 16) | u16(record + 14);
		}
	}
	BOOST_REQUIRE(length > 100u && offset + length <= damaged.size());
	std::fill(damaged.begin() + static_cast<std::ptrdiff_t>(offset), damaged.begin() + static_cast<std::ptrdiff_t>(offset + length), static_cast<char>(0xFF));
	std::vector<std::string> warnings;
	const std::string why = edt::font_importer::font_problem(as_bytes(damaged), &warnings);
	BOOST_REQUIRE_MESSAGE(why.empty(), why);
	BOOST_REQUIRE_EQUAL(warnings.size(), 1u);
	BOOST_CHECK_MESSAGE(warnings[0].find("kerning") != std::string::npos, warnings[0]);

	replace_source(damaged);
	const json::object done = imported(request());
	BOOST_CHECK_EQUAL(done.at("warnings").as_array().size(), 1u);
}

BOOST_AUTO_TEST_CASE(TheForm_ChecksTheNames_AndSubmitsAsAPerson)
{
	edt::font_import_form form(*importer);
	form.open("fonts", source);
	BOOST_CHECK(form.can_submit());
	BOOST_CHECK_EQUAL(form.name(), "NotoSans-Regular.ttf");
	BOOST_REQUIRE_EQUAL(form.final_names().size(), 4u);

	form.set_name("Body.otf");
	BOOST_CHECK(!form.can_submit());
	BOOST_CHECK(!form.problem().empty());
	BOOST_CHECK(form.final_names().empty());

	form.set_name("Body.ttf");
	BOOST_CHECK(form.can_submit());
	const std::optional<std::uint64_t> job = form.submit();
	BOOST_REQUIRE_MESSAGE(job.has_value(), form.error());
	test_util::pump(tasks);
	BOOST_CHECK(fs::exists(top() / "fonts" / "Body.font.desc"));

	// The names are taken now: a form opened again on the same name is refused.
	form.open("fonts", source);
	form.set_name("Body.ttf");
	BOOST_CHECK(!form.can_submit());
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct font_action_fixture : font_fixture
{
	font_action_fixture()
	{
		hooks.font_import = importer.get();
		menu = std::make_unique<edt::file_menu>(dialogs, actions, hooks);
		menu->register_actions();
	}

	~font_action_fixture() { menu.reset(); }

	cmd::result call(const cmd::origin& from, const json::object& args, std::string ticket = {})
	{
		cmd::call request;
		request.args = args;
		request.from = from;
		request.confirmation = std::move(ticket);
		return actions.invoke("file.import_font", request);
	}

	edt::dialog_service dialogs;
	edt::action_registry actions;
	edt::file_menu_hooks hooks;
	std::unique_ptr<edt::file_menu> menu;
};

struct fixed_gate final : cmd::policy_gate
{
	explicit fixed_gate(cmd::policy_mode answer) : mode(answer) {}
	cmd::policy_decision decide(const cmd::command_desc&, const cmd::call&) override
	{
		return { mode, "test policy", cmd::agent_category::unset };
	}
	bool can_ask() const override { return true; }
	cmd::policy_mode mode;
};

}

BOOST_FIXTURE_TEST_SUITE(FntEditorFontImportAction, font_action_fixture)

BOOST_AUTO_TEST_CASE(TheCommand_IsRegisteredWithItsSchema_AndAsksAPerson)
{
	const cmd::command_desc* command = actions.commands().find("file.import_font");
	BOOST_REQUIRE(command != nullptr);
	BOOST_CHECK((command->risk == cmd::danger::confirm));
	BOOST_CHECK(command->starts_job);
	BOOST_CHECK(command->mutates);
	BOOST_CHECK(static_cast<bool>(command->describe));
	BOOST_CHECK(command->describe_before_allowed_invoke);
	BOOST_CHECK(!command->args_schema.as_object().at("additionalProperties").as_bool());
}

BOOST_AUTO_TEST_CASE(AnExtraProperty_IsRefusedByTheSchema)
{
	const cmd::result extra = call(cmd::origin::ui(), json::object{ { "path", source.string() }, { "overwrite", true } });
	BOOST_CHECK(!extra.ok);
	BOOST_CHECK_EQUAL(extra.code, cmd::codes::invalid_args);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_CASE(APersonsCall_StartsTheJob)
{
	const cmd::result result = call(cmd::origin::ui(), json::object{ { "path", source.string() }, { "folder", "type" } });
	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	BOOST_CHECK_GT(result.value.as_object().at("job").as_int64(), 0);
	test_util::pump(tasks);
	BOOST_CHECK(fs::exists(top() / "type" / "NotoSans-Regular.font.desc"));
}

BOOST_AUTO_TEST_CASE(AnAgentsCallThePolicyAllows_IsDescribedByTheRegistry_AndRuns)
{
	actions.commands().set_policy_gate(std::make_shared<fixed_gate>(cmd::policy_mode::allow));
	const cmd::result result = call(agent, json::object{ { "path", source.string() } });
	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	test_util::pump(tasks);
	BOOST_CHECK(fs::exists(top() / "fonts" / "NotoSans-Regular.font.desc"));
	actions.commands().set_policy_gate(nullptr);
}

BOOST_AUTO_TEST_CASE(AnAgentsCall_WithATicketNotApproved_IsDenied_AnApprovedOneRuns)
{
	actions.commands().set_policy_gate(std::make_shared<fixed_gate>(cmd::policy_mode::ask));
	const json::object args{ { "path", source.string() } };
	const cmd::result asked = call(agent, args);
	BOOST_REQUIRE_EQUAL(asked.code, cmd::codes::confirmation_required);
	const std::string ticket(asked.value.at("ticket").as_string());
	BOOST_CHECK_EQUAL(call(agent, args, ticket).code, cmd::codes::denied);
	test_util::pump(tasks);
	BOOST_CHECK(nothing_written());

	const cmd::result again = call(agent, args);
	BOOST_REQUIRE_EQUAL(again.code, cmd::codes::confirmation_required);
	const std::string approved(again.value.at("ticket").as_string());
	BOOST_REQUIRE(actions.commands().approve(approved));
	const cmd::result ran = call(agent, args, approved);
	BOOST_REQUIRE_MESSAGE(ran.ok, ran.error);
	test_util::pump(tasks);
	BOOST_CHECK(fs::exists(top() / "fonts" / "NotoSans-Regular.font.desc"));
	actions.commands().set_policy_gate(nullptr);
}

BOOST_AUTO_TEST_CASE(ACallNeverDescribed_IsDenied)
{
	const cmd::result result = call(cmd::origin::test(), json::object{ { "path", source.string() } });
	BOOST_CHECK(!result.ok);
	BOOST_CHECK_EQUAL(result.code, cmd::codes::denied);
	BOOST_CHECK(nothing_written());
}

BOOST_AUTO_TEST_SUITE_END()
