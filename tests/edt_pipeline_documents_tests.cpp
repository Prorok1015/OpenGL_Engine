#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_pipeline_check.h"
#include "edt_pipeline_links.h"
#include "edt_pipeline_window_panel.h"
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <thread>
#include <string>

// #1628: a .pipeline.desc and a .pass.desc are data documents; the edits of the `passes` list and the check of the document's value.

namespace json = boost::json;
namespace fs = std::filesystem;
namespace links_edit = edt::pipeline_links;

namespace
{
	struct pipeline_fixture : test_util::scene_env
	{
		pipeline_fixture()
			: test_util::scene_env(test_util::test_descs::without)
		{
			engine::render::register_render_descs(*descs);
			fs::create_directories(res_root);
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
			services.base_descs = descs.get();
			services.base_resources = rs.get();
		}

		~pipeline_fixture()
		{
			rs->unregistrate_resolver(res::tag::default_protocol());
			engine::render::unregister_render_descs(*descs);
		}

		edt::desc_file_layout layout()
		{
			edt::desc_file_layout out;
			out.top_layer = [this] { return res_root; };
			out.layers = [this] { return std::vector<fs::path>{ res_root }; };
			out.open_level_files = [] { return std::vector<std::string>{}; };
			return out;
		}

		res::tag put(std::string_view name, std::string_view content) const
		{
			std::ofstream out(res_root / std::string(name), std::ios::binary);
			out << content;
			return res::tag{ "res://" + std::string(name) };
		}

		json::object parsed(std::string_view name) const
		{
			std::ifstream in(res_root / std::string(name), std::ios::binary);
			return json::parse(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>())).as_object();
		}

		static std::string read(const fs::path& path)
		{
			std::ifstream in(path, std::ios::binary);
			return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		}

		// The engine's own pass files as passes: what `engine://passes/<name>.pass.desc` gives a link.
		rnd::pass_lookup_fn engine_passes()
		{
			return [this](const res::tag& parent, std::string& failure) -> const rnd::pass_desc* {
				const std::string name = links_edit::name_of_pass(parent.view());
				const auto found = loaded.find(name);
				if (found != loaded.end()) return found->second.get();
				const fs::path file = fs::path(SNK_CORE_RES_DIR) / "passes" / (name + ".pass.desc");
				if (!fs::exists(file)) {
					failure = "failed to load '__parent' '" + std::string(parent.view()) + "'";
					return nullptr;
				}
				auto pass = std::dynamic_pointer_cast<rnd::pass_desc>(descs->create_instance(rnd::pass_desc::__type, parent));
				pass->deserialize(*descs, json::parse(read(file)).as_object());
				return loaded.emplace(name, std::move(pass)).first->second.get();
			};
		}

		test_util::temp_dir dir{ "edt_pipeline_documents" };
		const fs::path res_root = dir.path() / "res";
		edt::editor_services services;
		std::map<std::string, std::shared_ptr<rnd::pass_desc>> loaded;
	};

	std::string read_file(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// The default pipeline's value with one link, made from `parent`.
	json::object pipeline_over(std::string_view parent)
	{
		json::object value = json::parse(read_file(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc")).as_object();
		json::array& passes = value["passes"].as_array();
		passes.erase(passes.begin() + 1, passes.end());
		passes[0].as_object()["__parent"] = parent;
		return value;
	}

	json::array links_of(std::string_view text)
	{
		return json::parse(text).as_array();
	}

	constexpr std::string_view k_two_links = R"([
		{"__type":"pass_desc","__version":1,"name":"a","__parent":"engine://passes/depth_prepass.pass.desc"},
		{"__type":"pass_desc","__version":1,"name":"b","__parent":"engine://passes/oit_resolve.pass.desc"}])";
}

BOOST_FIXTURE_TEST_SUITE(EdtPipelineDocuments, pipeline_fixture)

BOOST_AUTO_TEST_CASE(PassAndPipelineDescs_AreDataDocuments)
{
	for (const std::string_view type : { "pass_desc", "pipeline_desc" }) {
		const desc::type_schema* schema = descs->find_schema(type);
		BOOST_REQUIRE_MESSAGE(schema != nullptr, type);
		BOOST_TEST_MESSAGE(type);
		BOOST_TEST(schema->is_document);
	}
	const std::vector<std::string> types = descs->document_types();
	BOOST_TEST(std::ranges::count(types, "pipeline_desc") == 1);
	BOOST_TEST(std::ranges::count(types, "pass_desc") == 1);
}

BOOST_AUTO_TEST_CASE(TheDefaultPipelineOpensAsADataDocument_AndANewLinkIsOneEditSavedAndUndone)
{
	const std::string text = read(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc");
	const res::tag tag = put("main.pipeline.desc", text);
	edt::data_document document(services, layout());
	const edt::open_result opened = document.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.type() == "pipeline_desc");
	BOOST_TEST(!document.is_dirty());
	const std::size_t before = document.shown().at("passes").as_array().size();
	BOOST_REQUIRE(before > 0u);

	const bool changed = document.edit([&](json::value& shown) {
		return links_edit::add(shown.as_object()["passes"].as_array(), "engine://passes/debug_screen.pass.desc", 1);
	});
	BOOST_TEST(changed);
	document.commit_pending();
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(document.shown().at("passes").as_array().size() == before + 1);

	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const json::object file = parsed("main.pipeline.desc");
	BOOST_REQUIRE_EQUAL(file.at("passes").as_array().size(), before + 1);
	const json::object& added = file.at("passes").as_array().back().as_object();
	BOOST_TEST(std::string(added.at("__parent").as_string()) == "engine://passes/debug_screen.pass.desc");
	BOOST_TEST(std::string(added.at("name").as_string()) == "debug_screen_2");

	BOOST_TEST(document.undo());
	BOOST_TEST(document.shown().at("passes").as_array().size() == before);
}

BOOST_AUTO_TEST_CASE(TheDefaultPipeline_CheckedAsAValue_HasNoProblems_AndEachLinkSaysWhatItComesTo)
{
	const json::object value = json::parse(read(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc")).as_object();
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, res::tag{ "res://main.pipeline.desc" }, value, engine_passes());
	for (const rnd::pipeline_problem& problem : check.problems) BOOST_TEST_MESSAGE(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(check.problems.empty());
	BOOST_TEST(!check.pending);
	BOOST_REQUIRE_EQUAL(check.merged.size(), value.at("passes").as_array().size());
	BOOST_TEST(check.merged.front().starts_with("draw"));
}

BOOST_AUTO_TEST_CASE(APassThatDoesNotLoad_IsAProblemAtItsLinkAndTheOthersStayChecked)
{
	json::object value = json::parse(read(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc")).as_object();
	value["passes"].as_array()[0].as_object()["__parent"] = "engine://passes/no_such_pass.pass.desc";
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, res::tag{ "res://main.pipeline.desc" }, value, engine_passes());
	BOOST_REQUIRE(!check.problems.empty());
	BOOST_TEST(std::ranges::any_of(check.problems, [](const rnd::pipeline_problem& p) { return p.json_pointer.starts_with("/passes/0"); }));
	BOOST_TEST(check.merged.size() == value.at("passes").as_array().size());
}

BOOST_AUTO_TEST_CASE(AFileWithAKeyThePipelineDoesNotHave_IsAProblemOfTheValue)
{
	json::object value = json::parse(read(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc")).as_object();
	value["__parent"] = "res://other.pipeline.desc";
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, res::tag{ "res://main.pipeline.desc" }, value, engine_passes());
	BOOST_REQUIRE(!check.problems.empty());
	BOOST_TEST(check.problems.front().json_pointer == "/__parent");
}

BOOST_AUTO_TEST_CASE(TheCheckReadsTheDocumentAsShown_UnsavedEditsIncluded)
{
	const res::tag tag = put("main.pipeline.desc", json::serialize(pipeline_over("engine://passes/depth_prepass.pass.desc")));
	edt::data_document document(services, layout());
	BOOST_REQUIRE(document.open(tag).opened);
	BOOST_TEST(edt::check_pipeline_value(*descs, tag, document.shown().as_object(), engine_passes()).problems.size() == 0u);

	document.edit([](json::value& shown) { return links_edit::add(shown.as_object()["passes"].as_array(), "res://nothing.pass.desc", 1); });
	document.commit_pending();
	BOOST_TEST(document.is_dirty());
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, tag, document.shown().as_object(), engine_passes());
	BOOST_TEST(std::ranges::any_of(check.problems, [](const rnd::pipeline_problem& p) { return p.json_pointer.starts_with("/passes/1"); }));
}

BOOST_AUTO_TEST_CASE(Rename_Move_AndRemove_AreOneUndoRecordEach)
{
	put("depth.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	json::object value = pipeline_over("engine://passes/depth_prepass.pass.desc");
	value["passes"] = links_of(k_two_links);
	const res::tag tag = put("main.pipeline.desc", json::serialize(value));
	edt::data_document document(services, layout());
	BOOST_REQUIRE(document.open(tag).opened);
	const auto names = [&document] {
		std::string out;
		const json::value shown = document.shown();
		for (const json::value& link : shown.at("passes").as_array()) out += std::string(link.at("name").as_string()) + ",";
		return out;
	};
	BOOST_TEST(names() == "a,b,");

	const auto edit = [&document](const std::function<bool(json::array&)>& change) {
		BOOST_TEST(document.edit([&change](json::value& shown) { return change(shown.as_object()["passes"].as_array()); }));
		document.commit_pending();
	};
	edit([](json::array& links) { return links_edit::rename(links, 0, "first"); });
	BOOST_TEST(names() == "first,b,");
	edit([](json::array& links) { return links_edit::move(links, 0, 1); });
	BOOST_TEST(names() == "b,first,");
	edit([](json::array& links) { return links_edit::remove(links, 0); });
	BOOST_TEST(names() == "first,");

	BOOST_TEST(document.undo());
	BOOST_TEST(names() == "b,first,");
	BOOST_TEST(document.undo());
	BOOST_TEST(names() == "first,b,");
	BOOST_TEST(document.undo());
	BOOST_TEST(names() == "a,b,");
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(TheNameOfALink_IsTheNameOfItsPass_AndNeverTwice)
{
	json::array links = links_of(k_two_links);
	BOOST_TEST(links_edit::name_of_pass("engine://passes/opaque_screen.pass.desc") == "opaque_screen");
	BOOST_TEST(links_edit::unique_name(links, "a") == "a_2");
	BOOST_TEST(links_edit::unique_name(links, "c") == "c");
	BOOST_TEST(links_edit::unique_name(links, "") == "pass");

	BOOST_TEST(links_edit::add(links, "engine://passes/depth_prepass.pass.desc", 1));
	BOOST_REQUIRE_EQUAL(links.size(), 3u);
	BOOST_TEST(std::string(links[2].at("name").as_string()) == "depth_prepass");
	BOOST_TEST(links[2].at("__version").to_number<int>() == 1);
	BOOST_TEST(!links_edit::add(links, "", 1));

	BOOST_TEST(!links_edit::rename(links, 1, "a"));
	BOOST_TEST(!links_edit::rename(links, 1, ""));
	BOOST_TEST(!links_edit::rename(links, 1, "b"));
	BOOST_TEST(links_edit::rename(links, 1, "resolve"));
	BOOST_TEST(std::string(links[1].at("name").as_string()) == "resolve");
	BOOST_TEST(links_edit::name_problem(links, 1, "resolve").empty());
	BOOST_TEST(!links_edit::name_problem(links, 0, "resolve").empty());
}

BOOST_AUTO_TEST_CASE(LinksMove_AreRemoved_AndStopAtTheEnds)
{
	json::array links = links_of(k_two_links);
	BOOST_TEST(!links_edit::move(links, 0, -1));
	BOOST_TEST(!links_edit::move(links, 1, 1));
	BOOST_TEST(!links_edit::move(links, 5, 1));
	BOOST_TEST(links_edit::move(links, 0, 1));
	BOOST_TEST(std::string(links[0].at("name").as_string()) == "b");
	BOOST_TEST(std::string(links[1].at("name").as_string()) == "a");
	BOOST_TEST(links_edit::remove(links, 0));
	BOOST_TEST(links.size() == 1u);
	BOOST_TEST(!links_edit::remove(links, 3));
}

BOOST_AUTO_TEST_CASE(EnabledAndTheViewCondition_AreWrittenOnlyWhenTheyDiffer_AndTakenOutCleanly)
{
	json::array links = links_of(k_two_links);
	BOOST_TEST(links_edit::enabled(links[0].as_object()));
	BOOST_TEST(!links_edit::set_enabled(links, 0, true));
	BOOST_TEST(links_edit::set_enabled(links, 0, false));
	BOOST_TEST(!links_edit::enabled(links[0].as_object()));
	BOOST_TEST(links_edit::set_enabled(links, 0, true));
	BOOST_TEST(!links[0].as_object().contains("enabled"));

	BOOST_TEST(!links_edit::target_is_texture(links[0].as_object()).has_value());
	BOOST_TEST(links_edit::set_target_is_texture(links, 0, true));
	BOOST_TEST((links_edit::target_is_texture(links[0].as_object()) == std::optional<bool>(true)));
	BOOST_TEST(links_edit::set_target_is_texture(links, 0, false));
	BOOST_TEST((links_edit::target_is_texture(links[0].as_object()) == std::optional<bool>(false)));
	BOOST_TEST(links_edit::set_target_is_texture(links, 0, std::nullopt));
	BOOST_TEST(!links[0].as_object().contains("when"));
	BOOST_TEST(!links_edit::set_target_is_texture(links, 0, std::nullopt));

	BOOST_TEST(links_edit::set_parent(links, 1, "engine://passes/sky_screen.pass.desc"));
	BOOST_TEST(!links_edit::set_parent(links, 1, "engine://passes/sky_screen.pass.desc"));
	BOOST_TEST(!links_edit::set_parent(links, 1, ""));
}

BOOST_AUTO_TEST_SUITE_END()

namespace
{
	// The engine with its adapters (the render init registers the pass adapter, which the engine does not export): the passes a pipeline
	// names are loaded as the editor loads them, from files under ./res.
	struct pass_files_fixture : test_util::null_engine_fixture
	{
		pass_files_fixture() : null_engine_fixture(false)
		{
			fs::create_directories(res_root);
			services.base_descs = &storage.require<desc::desc_system>();
			services.base_resources = &storage.require<res::resource_system>();
		}

		~pass_files_fixture()
		{
			for (const std::string& name : written) fs::remove(res_root / name);
		}

		res::resource_system& resources() { return storage.require<res::resource_system>(); }
		desc::desc_system& descs() { return storage.require<desc::desc_system>(); }

		edt::desc_file_layout layout()
		{
			edt::desc_file_layout out;
			out.top_layer = [this] { return res_root; };
			out.layers = [this] { return std::vector<fs::path>{ res_root }; };
			out.open_level_files = [] { return std::vector<std::string>{}; };
			return out;
		}

		res::tag put(std::string_view name, std::string_view content)
		{
			const std::string file = std::string(prefix) + std::string(name);
			std::ofstream out(res_root / file, std::ios::binary);
			out << content;
			if (std::ranges::count(written, file) == 0) written.push_back(file);
			return res::tag{ "res://" + file };
		}

		std::string path_of(std::string_view name) const { return "res://" + std::string(prefix) + std::string(name); }

		// Checks again until no pass is loading (the io thread loads the files).
		edt::pipeline_check settled(edt::pipeline_checker& checker, const json::object& value)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			edt::pipeline_check check;
			do {
				test_util::pump(tasks);
				check = checker.check(resources(), descs(), res::tag{ path_of("main.pipeline.desc") }, value);
				if (!check.pending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			} while (std::chrono::steady_clock::now() < deadline);
			return check;
		}

		static constexpr std::string_view prefix = "pipecheck_";
		const fs::path res_root = fs::path("./res");
		edt::editor_services services;
		std::vector<std::string> written;
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtPipelineChecks, pass_files_fixture)

BOOST_AUTO_TEST_CASE(ThePassesOfTheChecker_ArePendingThenReady_AndLetGoOnceNoLinkNamesThem)
{
	put("depth.pass.desc", read_file(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	edt::pipeline_checker checker;
	json::object value = pipeline_over(path_of("depth.pass.desc"));
	const edt::pipeline_check first = checker.check(resources(), descs(), res::tag{ path_of("main.pipeline.desc") }, value);
	BOOST_TEST(first.pending);
	BOOST_TEST(checker.held() == 1u);

	const edt::pipeline_check ready = settled(checker, value);
	BOOST_REQUIRE(!ready.pending);
	for (const rnd::pipeline_problem& problem : ready.problems) BOOST_TEST_MESSAGE(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(ready.problems.empty());
	BOOST_REQUIRE_EQUAL(ready.merged.size(), 1u);

	value["passes"].as_array().clear();
	checker.check(resources(), descs(), res::tag{ path_of("main.pipeline.desc") }, value);
	BOOST_TEST(checker.held() == 0u);
}

BOOST_AUTO_TEST_CASE(APassThatFailsToLoad_SaysWhy_AndIsReadAgainOnceTheFileIsFixed)
{
	put("a.pass.desc", std::string(R"({"__type":"pass_desc","__version":1,"__parent":")") + path_of("b.pass.desc") + R"("})");
	put("b.pass.desc", std::string(R"({"__type":"pass_desc","__version":1,"__parent":")") + path_of("a.pass.desc") + R"("})");
	edt::pipeline_checker checker;
	const json::object value = pipeline_over(path_of("a.pass.desc"));
	const edt::pipeline_check broken = settled(checker, value);
	BOOST_REQUIRE(!broken.pending);
	const std::string generic = "failed to load '__parent' '" + path_of("a.pass.desc") + "'";
	BOOST_TEST(std::ranges::any_of(broken.problems, [&](const rnd::pipeline_problem& p) {
		return p.json_pointer.starts_with("/passes/0") && p.message.starts_with(generic) && p.message.size() > generic.size();
	}));

	const res::tag fixed = put("a.pass.desc", read_file(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	resources().signal_changed(fixed);
	test_util::pump(tasks);
	const edt::pipeline_check again = settled(checker, value);
	BOOST_REQUIRE(!again.pending);
	for (const rnd::pipeline_problem& problem : again.problems) BOOST_TEST_MESSAGE(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(again.problems.empty());
}

BOOST_AUTO_TEST_CASE(TheWindowsRows_AreOnePerChange_AreTakenBackWhenFixed_AndWhenTheWindowGoes)
{
	put("depth.pass.desc", read_file(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	const res::tag tag = put("main.pipeline.desc", json::serialize(pipeline_over(path_of("nothing.pass.desc"))));
	auto document = std::make_unique<edt::data_document>(services, layout());
	const edt::open_result opened = document->open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);

	struct publish
	{
		std::string file;
		std::size_t rows;
	};
	std::vector<publish> published;
	auto panel = std::make_unique<edt::pipeline_window_panel>(*document, services, 1);
	panel->set_problem_sink([&published](const res::tag& file, std::vector<edt::problem> rows) {
		published.push_back({ std::string(file.view()), rows.size() });
	});
	auto now = std::chrono::steady_clock::now();
	const auto run = [&] {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			test_util::pump(tasks);
			now += std::chrono::seconds(2);
			panel->update(now);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		} while (panel->check().pending && std::chrono::steady_clock::now() < deadline);
	};
	run();
	BOOST_REQUIRE_EQUAL(published.size(), 1u);
	BOOST_TEST(published[0].file == std::string(tag.view()));
	BOOST_TEST(published[0].rows > 0u);

	panel->update(now + std::chrono::seconds(5));
	panel->update(now + std::chrono::seconds(10));
	BOOST_TEST(published.size() == 1u);

	const std::string fixed_parent = path_of("depth.pass.desc");
	document->edit([&](json::value& shown) { return links_edit::set_parent(shown.as_object()["passes"].as_array(), 0, fixed_parent); });
	document->commit_pending();
	run();
	BOOST_REQUIRE_EQUAL(published.size(), 2u);
	BOOST_TEST(published[1].rows == 0u);

	document->undo();
	run();
	BOOST_REQUIRE_EQUAL(published.size(), 3u);
	BOOST_TEST(published[2].rows > 0u);

	// The window goes after its document: the rows are taken back by the file it published for.
	document.reset();
	panel.reset();
	BOOST_REQUIRE_EQUAL(published.size(), 4u);
	BOOST_TEST(published[3].rows == 0u);
	BOOST_TEST(published[3].file == std::string(tag.view()));
}

BOOST_AUTO_TEST_SUITE_END()
