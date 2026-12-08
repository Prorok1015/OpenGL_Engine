#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_pipeline_check.h"
#include "edt_pipeline_links.h"
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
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
