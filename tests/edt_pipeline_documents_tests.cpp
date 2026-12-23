#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_desc_file_commands.h"
#include "edt_pipeline_check.h"
#include "edt_pipeline_links.h"
#include "edt_pipeline_live.h"
#include "edt_pipeline_window_panel.h"
#include <snk/config/cfg_variables.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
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
	// Loads *.pass.desc as the engine's adapter does, through the generic desc adapter (the engine does not export its own).
	class test_pass_adapter final : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<rnd::pass_desc>({ "desc" });

		test_pass_adapter(res::resource_system& resources, desc::desc_system& descs) : m_descs(resources, descs) {}

		std::vector<res::res_dep> collect_dependencies(const res::tag& tag, const std::vector<std::byte>& raw_data) const override
		{
			return m_descs.collect_dependencies(tag, raw_data);
		}
		using core::res::adapter_interface::deserialize;
		std::shared_ptr<res::resource_entry> deserialize(const res::tag& tag, const std::vector<std::byte>& raw_data, const res::res_deps& deps) const override
		{
			return m_descs.deserialize(tag, raw_data, deps);
		}
		std::shared_ptr<res::resource_entry> deserialize(const res::tag& tag, const std::vector<std::byte>& raw_data) const override
		{
			return m_descs.deserialize(tag, raw_data);
		}
		std::vector<std::byte> serialize(const res::tag& tag, const std::shared_ptr<res::resource_entry>& resource) const override
		{
			return m_descs.serialize(tag, resource);
		}

	private:
		core::desc::desc_adapter_t m_descs;
	};

	struct pipeline_fixture : test_util::scene_env
	{
		pipeline_fixture()
			: test_util::scene_env(test_util::test_descs::without)
		{
			engine::render::register_render_descs(*descs);
			rs->registrate_adapter<test_pass_adapter>(test_pass_adapter::INFO, std::ref(*rs), std::ref(*descs));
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
			rs->unregistrate_adapter(test_pass_adapter::INFO);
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

		static std::string path_of(std::string_view name) { return "res://" + std::string(name); }

		// Checks again until no pass is loading (the io thread loads the files).
		edt::pipeline_check settled(edt::pipeline_checker& checker, const json::object& value)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			edt::pipeline_check check;
			do {
				pump();
				check = checker.check(*rs, *descs, res::tag{ path_of("main.pipeline.desc") }, value);
				if (!check.pending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			} while (std::chrono::steady_clock::now() < deadline);
			return check;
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
		{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc"},
		{"__type":"pass_desc","__version":1,"name":"b","__parent":"res://passes/oit_resolve.pass.desc"}])";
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
	// The files an editor project refers to are res:// tags: the engine's passes are named by the layer they are in.
	std::string text = read(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc");
	for (std::size_t at = text.find("engine://"); at != std::string::npos; at = text.find("engine://", at)) text.replace(at, 9, "res://");
	const res::tag tag = put("main.pipeline.desc", text);
	edt::data_document document(services, layout());
	const edt::open_result opened = document.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.type() == "pipeline_desc");
	BOOST_TEST(!document.is_dirty());
	const std::size_t before = document.shown().at("passes").as_array().size();
	BOOST_REQUIRE(before > 0u);

	const bool changed = document.edit([&](json::value& shown) {
		return links_edit::add(shown.as_object()["passes"].as_array(), "res://passes/debug_screen.pass.desc", 1);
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
	BOOST_TEST(std::string(added.at("__parent").as_string()) == "res://passes/debug_screen.pass.desc");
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

// With the renderer's types the window says what the renderer would: the module that has the type is not loaded.
BOOST_AUTO_TEST_CASE(APassOfAModuleThatIsNotLoaded_IsAProblemOfTheWindow_OnlyWithTheRenderersTypes)
{
	const json::object value = json::parse(R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"repeat":{"count":2},"passes":[{"__type":"pass_desc","name":"o","primitive":"game.outline"}]}]})").as_object();
	const res::tag scope{ "res://main.pipeline.desc" };
	BOOST_TEST(edt::check_pipeline_value(*descs, scope, value, engine_passes()).problems.empty());
	const rnd::pipeline_pass_registry types;
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, scope, value, engine_passes(), &types);
	BOOST_REQUIRE_EQUAL(check.problems.size(), 1u);
	BOOST_TEST(check.problems.front().json_pointer == "/passes/0/passes/0/primitive");
	BOOST_TEST(check.problems.front().code == "pipeline/unknown_primitive");
}

BOOST_AUTO_TEST_CASE(TheWindowSaysWhatThePassTypeSays_AndLeavesOutAPassTheSettingsTurnOff)
{
	struct outline_type final : rnd::pipeline_pass_type
	{
		std::string_view name() const override { return "game.outline"; }
		std::string_view params_schema() const override
		{
			return R"({"name":"game.outline","version":1,"kind":"component","fields":[{"name":"width","key":"/width","kind":"f32","default":1}]})";
		}
		void validate(const json::object&, std::vector<std::string>& problems) const override
		{
			if (!refusal.empty()) problems.push_back(refusal);
		}
		std::unique_ptr<rnd::pass_instance> create(const json::object&) const override { return nullptr; }

		std::string refusal;
	};
	CFG_VAR_DEF_BOOL(cfg_outlines, "test/window_outlines", true);
	const res::tag scope{ "res://main.pipeline.desc" };
	const auto pointers = [&](std::string_view width, const rnd::pipeline_pass_registry& types) {
		const json::object value = json::parse(std::format(R"({{"__type":"pipeline_desc","__version":1,
			"targets":{{"glow":{{"format":"RGBA8","size":"view"}}}},"passes":[
			{{"__type":"pass_desc","__version":1,"name":"o","primitive":"game.outline","params":{{"width":{}}},
				"when":{{"settings":[{{"key":"test/window_outlines","equals":true}}]}},"targets":{{"color":[{{"name":"glow","load":"clear"}}]}}}},
			{{"__type":"pass_desc","__version":1,"name":"r","primitive":"draw","inputs":["glow"],
				"when":{{"settings":[{{"key":"test/window_outlines","equals":true}}]}},"targets":{{"color":[{{"name":"view.color"}}]}}}}]}})", width)).as_object();
		std::vector<std::string> out;
		for (const rnd::pipeline_problem& problem : edt::check_pipeline_value(*descs, scope, value, engine_passes(), &types).problems) {
			out.push_back(problem.json_pointer);
		}
		return out;
	};
	using rows = std::vector<std::string>;
	const std::string reader = "/passes/1/inputs/0/name";
	rnd::pipeline_pass_registry types;
	BOOST_TEST(pointers("2", types) == (rows{ "/passes/0/primitive", reader }), boost::test_tools::per_element());
	const auto type = std::make_shared<outline_type>();
	const rnd::pass_type_registration registration = types.add(type);
	BOOST_TEST(pointers("2", types).empty());
	BOOST_TEST(pointers("\"wide\"", types) == (rows{ "/passes/0/params/width", reader }), boost::test_tools::per_element());
	type->refusal = "not today";
	BOOST_TEST(pointers("2", types) == (rows{ "/passes/0", reader }), boost::test_tools::per_element());

	*cfg_outlines = false;
	BOOST_TEST(pointers("2", types).empty());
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
	const res::tag tag = put("main.pipeline.desc", json::serialize(pipeline_over("res://passes/depth_prepass.pass.desc")));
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
	json::object value = pipeline_over("res://passes/depth_prepass.pass.desc");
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

BOOST_AUTO_TEST_CASE(ThePassesOfTheChecker_ArePendingThenReady_AndLetGoOnceNoLinkNamesThem)
{
	put("depth.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	edt::pipeline_checker checker;
	json::object value = pipeline_over(path_of("depth.pass.desc"));
	const edt::pipeline_check first = checker.check(*rs, *descs, res::tag{ path_of("main.pipeline.desc") }, value);
	BOOST_TEST(first.pending);
	BOOST_TEST(checker.held() == 1u);

	const edt::pipeline_check ready = settled(checker, value);
	BOOST_REQUIRE(!ready.pending);
	for (const rnd::pipeline_problem& problem : ready.problems) BOOST_TEST_MESSAGE(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(ready.problems.empty());
	BOOST_REQUIRE_EQUAL(ready.merged.size(), 1u);

	value["passes"].as_array().clear();
	checker.check(*rs, *descs, res::tag{ path_of("main.pipeline.desc") }, value);
	BOOST_TEST(checker.held() == 0u);
}

BOOST_AUTO_TEST_CASE(APassThatFailsToLoad_SaysWhy_AndIsReadAgainOnceTheFileIsFixed)
{
	edt::pipeline_checker checker;
	const json::object value = pipeline_over(path_of("late.pass.desc"));
	const edt::pipeline_check broken = settled(checker, value);
	BOOST_REQUIRE(!broken.pending);
	const std::string generic = "failed to load '__parent' '" + path_of("late.pass.desc") + "'";
	BOOST_TEST(std::ranges::any_of(broken.problems, [&](const rnd::pipeline_problem& p) {
		return p.json_pointer.starts_with("/passes/0") && p.message.starts_with(generic);
	}));

	const res::tag fixed = put("late.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	rs->signal_changed(fixed);
	pump();
	const edt::pipeline_check again = settled(checker, value);
	BOOST_REQUIRE(!again.pending);
	for (const rnd::pipeline_problem& problem : again.problems) BOOST_TEST_MESSAGE(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(again.problems.empty());
}

BOOST_AUTO_TEST_CASE(TheWindowsRows_AreOnePerChange_AreTakenBackWhenFixed_AndWhenTheWindowGoes)
{
	put("depth.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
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
			pump();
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

namespace
{
	// The errors validate_desc_tree finds in a file (the warnings of a type without a schema are not asked).
	std::vector<res::diagnostic> errors_of(const desc::desc_system& descs, std::string_view text)
	{
		std::vector<res::diagnostic> out;
		for (res::diagnostic& item : edt::validate_desc_tree(descs, json::parse(text), "res://x.pipeline.desc").problems) {
			if (item.severity == res::diagnostic_severity::error) out.push_back(std::move(item));
		}
		return out;
	}

	bool error_at(const std::vector<res::diagnostic>& errors, std::string_view pointer)
	{
		return std::ranges::any_of(errors, [pointer](const res::diagnostic& item) { return item.json_path == pointer; });
	}

	std::string pipeline_with(std::string_view links)
	{
		return std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{}},"passes":[{}]}})", links);
	}

	constexpr std::string_view k_good_link = R"({"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc"})";
}

BOOST_AUTO_TEST_CASE(TheFileValidation_AcceptsAGoodLink_AndTheShorthandsOfAPass)
{
	BOOST_TEST(errors_of(*descs, pipeline_with(k_good_link)).empty());
	BOOST_TEST(errors_of(*descs, pipeline_with(R"({"__type":"pass_desc","__version":1,"name":"a","enabled":false,"when":{"view":{"target_is_texture":true}},)"
		R"("__parent":"res://passes/depth_prepass.pass.desc","inputs":["accum"],"state":{"blend":"none"}})")).empty());
	BOOST_TEST(errors_of(*descs, R"({"__type":"pipeline_desc","__version":1})").empty());
}

BOOST_AUTO_TEST_CASE(TheFileValidation_RefusesAWrongLink_AtItsExactPointer)
{
	const auto refused = [this](std::string_view links, std::string_view at) {
		const auto errors = errors_of(*descs, pipeline_with(links));
		BOOST_TEST_CONTEXT(links) BOOST_TEST(error_at(errors, at));
	};
	constexpr std::string_view head = R"({"__type":"pass_desc","__version":1,"name":"a",)";
	for (const std::string_view parent : { "http://x/y.pass.desc", "engine://passes/depth_prepass.pass.desc", "file:///x.pass.desc", "../x.pass.desc", "/abs/x.pass.desc" }) {
		refused(std::format(R"({}"__parent":"{}"}})", head, parent), "/passes/0/__parent");
	}
	refused(std::format(R"({}"__parent":"res://passes/depth_prepass.pass.desc","bogus":{{}}}})", head), "/passes/0/bogus");
	refused(std::format(R"({}"__parent":"res://passes/depth_prepass.pass.desc","primitive":5}})", head), "/passes/0/primitive");
	refused(std::format(R"({}"enabled":"yes"}})", head), "/passes/0/enabled");
	refused(std::format(R"({}"when":5}})", head), "/passes/0/when");
	refused(std::format(R"({}"shader":{{"source":"shader_pass","vertex":"../../outside.vert"}}}})", head), "/passes/0/shader/vertex");
	refused(std::format(R"({}"shader":{{"source":"shader_pass","vertex":"/etc/passwd"}}}})", head), "/passes/0/shader/vertex");
	refused(std::format(R"({}"shader":{{"source":"shader_pass","fragment":"../../outside.frag"}}}})", head), "/passes/0/shader/fragment");
	refused(R"({"__type":"pass_desc","__version":99,"name":"a"})", "/passes/0/__version");
	refused(R"("../../etc")", "/passes/0");
	refused(R"({"name":"a","__parent":"res://passes/depth_prepass.pass.desc"})", "/passes/0/__type");
	refused(R"({"__type":"material_desc","name":"a"})", "/passes/0/__type");
	refused(R"({"__type":"pass_desc","__version":1})", "/passes/0/name");
	refused(R"({"__type":"pass_desc","__version":1,"name":""})", "/passes/0/name");
	refused(std::format(R"({},{})", k_good_link, k_good_link), "/passes/1/name");
	BOOST_TEST(error_at(errors_of(*descs, R"({"__type":"pipeline_desc","__version":1,"passes":5})"), "/passes"));
}

BOOST_AUTO_TEST_CASE(OnlyAPipelineHasLinks_AnotherTypesPassesAreCheckedBySchema)
{
	const auto errors = errors_of(*descs, R"({"__type":"pass_desc","__version":1,"primitive":"draw",)"
		R"("passes":[{"__type":"pass_desc","__version":1,"name":"x"}]})");
	BOOST_TEST(error_at(errors, "/passes/0/name"));
}

BOOST_AUTO_TEST_CASE(TheVersionOfALink_IsTheCurrentVersionOfAPass)
{
	BOOST_TEST(rnd::k_pass_desc_version == descs->current_version("pass_desc"));
	std::vector<rnd::pipeline_pass_link> links(1);
	links[0].name = "a";
	const json::value written = rnd::pipeline_passes_to_json(links);
	BOOST_TEST(written.as_array()[0].at("__version").to_number<int>() == descs->current_version("pass_desc"));
}

BOOST_AUTO_TEST_CASE(TheNameOfALink_IsTheNameOfItsPass_AndNeverTwice)
{
	json::array links = links_of(k_two_links);
	BOOST_TEST(links_edit::name_of_pass("engine://passes/opaque_screen.pass.desc") == "opaque_screen");
	BOOST_TEST(links_edit::unique_name(links, "a") == "a_2");
	BOOST_TEST(links_edit::unique_name(links, "c") == "c");
	BOOST_TEST(links_edit::unique_name(links, "") == "pass");

	BOOST_TEST(links_edit::add(links, "res://passes/depth_prepass.pass.desc", 1));
	BOOST_REQUIRE_EQUAL(links.size(), 3u);
	BOOST_TEST(std::string(links[2].at("name").as_string()) == "depth_prepass");
	BOOST_TEST(links[2].at("__version").to_number<int>() == 1);
	BOOST_TEST(!links_edit::add(links, "", 1));
	BOOST_TEST(!links_edit::add(links, "engine://passes/depth_prepass.pass.desc", 1));
	BOOST_TEST(!links_edit::parent_problem("engine://passes/x.pass.desc").empty());
	BOOST_TEST(links_edit::parent_problem("res://passes/x.pass.desc").empty());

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

BOOST_AUTO_TEST_CASE(ARepeatGroup_IsLeftAsItIs_ByTheEditsOfTheLinksAroundIt)
{
	json::array links = links_of(k_two_links);
	const json::value group = json::parse(R"({"repeat":{"count":2,"swap":["x","y"]},"passes":[
		{"__type":"pass_desc","__version":1,"name":"c","__parent":"res://passes/depth_prepass.pass.desc"}]})");
	links.insert(links.begin() + 1, group);

	BOOST_TEST(!links_edit::rename(links, 1, "z"));
	BOOST_TEST(!links_edit::set_enabled(links, 1, false));
	BOOST_TEST(!links_edit::set_view_flag(links, 1, "target_is_texture", true));
	BOOST_TEST(!links_edit::set_parent(links, 1, "res://passes/sky_screen.pass.desc"));
	BOOST_TEST(links_edit::unique_name(links, "c") == "c_2");
	BOOST_TEST(links_edit::move(links, 0, 1));
	BOOST_TEST(links_edit::remove(links, 2));
	BOOST_TEST(links[0] == group);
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

	BOOST_TEST(!links_edit::view_flag(links[0].as_object(), "target_is_texture").has_value());
	BOOST_TEST(links_edit::set_view_flag(links, 0, "target_is_texture", true));
	BOOST_TEST((links_edit::view_flag(links[0].as_object(), "target_is_texture") == std::optional<bool>(true)));
	BOOST_TEST(links_edit::set_view_flag(links, 0, "target_is_texture", false));
	BOOST_TEST((links_edit::view_flag(links[0].as_object(), "target_is_texture") == std::optional<bool>(false)));
	BOOST_TEST(links_edit::set_view_flag(links, 0, "target_is_texture", std::nullopt));
	BOOST_TEST(!links[0].as_object().contains("when"));
	BOOST_TEST(!links_edit::set_view_flag(links, 0, "target_is_texture", std::nullopt));

	BOOST_TEST(links_edit::set_view_flag(links, 0, "editor_camera", false));
	BOOST_TEST(links_edit::set_view_flag(links, 0, "has_overlays", true));
	BOOST_TEST(links_edit::set_view_flag(links, 0, "editor_camera", std::nullopt));
	BOOST_TEST((links_edit::view_flag(links[0].as_object(), "has_overlays") == std::optional<bool>(true)));
	BOOST_TEST(!links_edit::view_flag(links[0].as_object(), "editor_camera").has_value());
	BOOST_TEST(links_edit::set_view_flag(links, 0, "has_overlays", std::nullopt));
	BOOST_TEST(!links[0].as_object().contains("when"));

	BOOST_TEST(links_edit::set_parent(links, 1, "res://passes/sky_screen.pass.desc"));
	BOOST_TEST(!links_edit::set_parent(links, 1, "res://passes/sky_screen.pass.desc"));
	BOOST_TEST(!links_edit::set_parent(links, 1, "engine://passes/sky_screen.pass.desc"));
	BOOST_TEST(!links_edit::set_parent(links, 1, ""));
}

// #1628: the copy a view draws is what Save would write, unsaved edits included, and no asset of its own.
BOOST_AUTO_TEST_CASE(TheLiveCopy_HoldsTheUnsavedEdit_WithoutTheFilesId)
{
	put("depth.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	const res::tag tag = put("main.pipeline.desc", R"({"__type":"pipeline_desc","__version":1,"__guid":"6c3f1d2e-9a4b-4c7d-8e1f-2a3b4c5d6e7f",
		"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"first","__parent":"res://depth.pass.desc"}]})");
	edt::data_document document(services, layout());
	const edt::open_result opened = document.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_REQUIRE(document.edit([](json::value& shown) { return links_edit::rename(shown.as_object()["passes"].as_array(), 0, "edited"); }));
	document.commit_pending();

	const auto bytes = edt::live_pipeline_bytes(document, *descs);
	BOOST_REQUIRE(bytes);
	const json::value copy = json::parse(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
	BOOST_TEST(copy.at("__type").as_string() == "pipeline_desc");
	BOOST_TEST(copy.at("passes").at(0).at("name").as_string() == "edited");
	BOOST_TEST(!copy.as_object().contains("__guid"));
	BOOST_TEST(read(res_root / "main.pipeline.desc").find("edited") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(ARepeatGroup_StaysAsItIs_ThroughAnEditAnUndoAndASave)
{
	put("depth.pass.desc", read(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc"));
	const std::string link = R"({"__type":"pass_desc","__version":1,"name":"%","__parent":"res://depth.pass.desc"})";
	const auto named = [&link](std::string_view name) { std::string out = link; out.replace(out.find('%'), 1, name); return out; };
	const std::string group = R"({"repeat":{"count":2},"passes":[)" + named("inner") + "]}";
	const res::tag tag = put("main.pipeline.desc", R"({"__type":"pipeline_desc","__version":1,
		"targets":{"depth":{"format":"D32","size":"view"},"ping":{"format":"RGBA8","size":"view"},"pong":{"format":"RGBA8","size":"view"}},
		"passes":[)" + named("first") + "," + group + "," + named("last") + "]}");
	const json::value original = json::parse(group);

	edt::data_document document(services, layout());
	const edt::open_result opened = document.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_REQUIRE(document.edit([](json::value& shown) { return links_edit::remove(shown.as_object()["passes"].as_array(), 0); }));
	document.commit_pending();
	BOOST_REQUIRE(document.undo());
	BOOST_REQUIRE(document.edit([](json::value& shown) { return links_edit::rename(shown.as_object()["passes"].as_array(), 2, "final"); }));
	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);

	const json::value written = json::parse(read(res_root / "main.pipeline.desc"));
	const json::array& passes = written.at("passes").as_array();
	BOOST_REQUIRE_EQUAL(passes.size(), 3u);
	BOOST_TEST(passes[1] == original);
}

BOOST_AUTO_TEST_SUITE_END()

namespace
{
	// The engine's res/ as the lowest layer under the project's, the way the editor mounts them (#1751).
	struct engine_layer_fixture : pipeline_fixture
	{
		engine_layer_fixture()
		{
			fs::create_directories(engine / "pipelines");
			fs::create_directories(engine / "passes");
			fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "pipelines" / "default.pipeline.desc", engine / "pipelines" / "default.pipeline.desc");
			fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "passes" / "depth_prepass.pass.desc", engine / "passes" / "depth_prepass.pass.desc");
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ engine, res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
		}

		edt::desc_file_layout layered()
		{
			edt::desc_file_layout out = layout();
			out.layers = [this] { return std::vector<fs::path>{ engine, res_root }; };
			out.engine_base = [this] { return engine; };
			return out;
		}

		const fs::path engine = dir.path() / "engine";
		const res::tag default_pipeline{ "res://pipelines/default.pipeline.desc" };
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtEnginePipelines, engine_layer_fixture)

BOOST_AUTO_TEST_CASE(TheEnginesDefaultPipeline_OpensReadOnly_WithItsLinksAndWhatTheyComeTo)
{
	edt::data_document document(services, layered());
	const edt::open_result opened = document.open(default_pipeline);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(!document.read_only_reason().empty());
	BOOST_TEST(!document.can_save());
	BOOST_TEST(!document.is_dirty());

	const json::value shown = document.shown();
	const json::array& passes = shown.at("passes").as_array();
	BOOST_REQUIRE(!passes.empty());
	BOOST_TEST(std::string(passes[0].at("__parent").as_string()).starts_with("engine://passes/"));
	const edt::pipeline_check check = edt::check_pipeline_value(*descs, default_pipeline, shown.as_object(), engine_passes());
	BOOST_TEST(check.problems.empty());
	BOOST_REQUIRE_EQUAL(check.merged.size(), passes.size());
	BOOST_TEST(!check.merged.front().empty());
}

BOOST_AUTO_TEST_CASE(ADocumentOfTheEngine_CannotBeChangedOrSaved)
{
	const std::string before = read(engine / "pipelines" / "default.pipeline.desc");
	edt::data_document document(services, layered());
	BOOST_REQUIRE(document.open(default_pipeline).opened);
	const std::uint64_t generation = document.generation();
	const auto remove_first = [](json::value& shown) {
		return links_edit::remove(shown.as_object()["passes"].as_array(), 0);
	};
	BOOST_TEST(!document.edit(remove_first));
	BOOST_TEST(!document.edit_marked([&](json::value& shown, const edt::schema_ui::field_origin&) { return remove_first(shown); }));
	BOOST_TEST(!document.restore_own(json::object{}));
	BOOST_TEST(document.generation() == generation);
	BOOST_TEST(!document.is_dirty());

	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("read-only") != std::string::npos);
	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(read(engine / "pipelines" / "default.pipeline.desc") == before);
	BOOST_TEST(!fs::exists(res_root / "pipelines" / "default.pipeline.desc"));
}

BOOST_AUTO_TEST_CASE(AnEnginePass_OpensReadOnly_AndIsNotSaved)
{
	const std::string before = read(engine / "passes" / "depth_prepass.pass.desc");
	edt::data_document document(services, layered());
	const edt::open_result opened = document.open(res::tag{ "res://passes/depth_prepass.pass.desc" });
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(!document.read_only_reason().empty());
	BOOST_TEST(!document.needs_version_confirmation());
	BOOST_TEST(!document.save().saved);
	BOOST_TEST(read(engine / "passes" / "depth_prepass.pass.desc") == before);
}

BOOST_AUTO_TEST_CASE(AProjectCopyThatAppearsOverAnOpenEngineFile_MakesItWritable)
{
	edt::data_document document(services, layered());
	BOOST_REQUIRE(document.open(default_pipeline).opened);
	fs::create_directories(res_root / "pipelines");
	fs::copy_file(engine / "pipelines" / "default.pipeline.desc", res_root / "pipelines" / "default.pipeline.desc");
	BOOST_REQUIRE(document.reload().opened);
	BOOST_TEST(document.read_only_reason().empty());
	BOOST_TEST(document.can_save());
}

BOOST_AUTO_TEST_CASE(TheSameBytesInTheProject_AreNoticedByTheWatch_NotOnlyByReload)
{
	edt::data_document document(services, layered());
	BOOST_REQUIRE(document.open(default_pipeline).opened);
	fs::create_directories(res_root / "pipelines");
	fs::copy_file(engine / "pipelines" / "default.pipeline.desc", res_root / "pipelines" / "default.pipeline.desc");
	rs->signal_changed(default_pipeline);
	pump();
	BOOST_TEST(document.read_only_reason().empty());
	BOOST_TEST(!document.changed_on_disk());
}

BOOST_AUTO_TEST_CASE(AProjectsShadowThatIsDeleted_LeavesAReadOnlyDocument)
{
	fs::create_directories(res_root / "pipelines");
	put("pipelines/default.pipeline.desc", json::serialize(pipeline_over("res://passes/depth_prepass.pass.desc")));
	const std::string engines = read(engine / "pipelines" / "default.pipeline.desc");
	edt::data_document document(services, layered());
	BOOST_REQUIRE(document.open(default_pipeline).opened);
	BOOST_REQUIRE(document.read_only_reason().empty());
	fs::remove(res_root / "pipelines" / "default.pipeline.desc");
	BOOST_REQUIRE(document.reload().opened);
	BOOST_TEST(!document.read_only_reason().empty());
	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(read(engine / "pipelines" / "default.pipeline.desc") == engines);
	BOOST_TEST(!fs::exists(res_root / "pipelines" / "default.pipeline.desc"));
}

BOOST_AUTO_TEST_CASE(AProjectsPipeline_NamingAnEnginePass_ByEngineScheme_IsStillRefused)
{
	json::object value = pipeline_over("engine://passes/depth_prepass.pass.desc");
	const res::tag tag = put("main.pipeline.desc", json::serialize(value));
	edt::data_document document(services, layered());
	const edt::open_result opened = document.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.read_only_reason().empty());
	BOOST_TEST(document.edit([](json::value& shown) { return links_edit::rename(shown.as_object()["passes"].as_array(), 0, "renamed"); }));
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("res://<path>") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AProjectFileOverTheEnginesPath_IsTheProjects_AndCanBeSaved)
{
	fs::create_directories(res_root / "pipelines");
	put("pipelines/default.pipeline.desc", json::serialize(pipeline_over("res://passes/depth_prepass.pass.desc")));
	fs::create_directories(res_root / "passes");
	put("passes/depth_prepass.pass.desc", read(engine / "passes" / "depth_prepass.pass.desc"));
	const std::string engines = read(engine / "pipelines" / "default.pipeline.desc");
	edt::data_document document(services, layered());
	BOOST_REQUIRE(document.open(default_pipeline).opened);
	BOOST_TEST(document.read_only_reason().empty());
	BOOST_REQUIRE(document.edit([](json::value& shown) { return links_edit::rename(shown.as_object()["passes"].as_array(), 0, "renamed"); }));
	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(read(res_root / "pipelines" / "default.pipeline.desc").find("renamed") != std::string::npos);
	BOOST_TEST(read(engine / "pipelines" / "default.pipeline.desc") == engines);
}

BOOST_AUTO_TEST_CASE(ALowerLayerThatIsNotTheEngines_IsStillNotOpened)
{
	edt::desc_file_layout package = layered();
	package.engine_base = [this] { return dir.path() / "elsewhere"; };
	edt::data_document document(services, package);
	const edt::open_result refused = document.open(default_pipeline);
	BOOST_TEST(!refused.opened);
	BOOST_TEST(refused.error.find("lower layer") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AnEngineFileThatIsNoPipelineOrPass_IsStillNotOpened)
{
	fs::create_directories(engine / "materials");
	std::ofstream(engine / "materials" / "m.mat.desc", std::ios::binary) << R"({"__type":"material_desc","__version":1})";
	edt::data_document document(services, layered());
	const edt::open_result refused = document.open(res::tag{ "res://materials/m.mat.desc" });
	BOOST_TEST(!refused.opened);
	BOOST_TEST(refused.error.find("lower layer") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
