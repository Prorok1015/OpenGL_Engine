#include <boost/test/unit_test.hpp>
#include "../test_fake_asset_catalog.hpp"
#include "../test_inspector_window.hpp"
#include "../test_module_env.hpp"
#include "../test_temp_dir.hpp"
#include "test_game_dll_api.h"
#include "edt_data_document.h"
#include "edt_document_creator.h"
#include <snk/application/app_module_source.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <boost/json.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// AC02 of stage A (#1826): cards, a pack and the rules of a game made as data without writing JSON. The types are the
// module's, the files are made as "Create Document..." makes them, every value is clicked or typed into the inspector's
// fields, and what a save wrote is read back by a new document.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

const fs::path g_module_path{ SNK_TEST_GAME_DLL_PATH };

// The fields of an open document as its window draws them.
class document_window final : public test_util::inspector_window
{
public:
	document_window(edt::data_document& document, const desc::desc_system& descs, const edt::picker::catalog& files)
		: m_document(document), m_descs(descs)
	{
		assets = &files;
		frames(3);
	}

	void draw() override
	{
		edt::schema_ui::context ctx{ m_descs.schemas(), {}, {} };
		follow(ctx);
		m_document.edit_marked([&](json::value& shown, const edt::schema_ui::field_origin& origin) {
			ctx.origin = &origin;
			return edt::schema_ui::draw_fields(*m_document.schema(), shown, ctx);
		});
		if (!ImGui::IsAnyItemActive()) m_document.commit_pending();
	}

private:
	edt::data_document& m_document;
	const desc::desc_system& m_descs;
};

struct game_data_fixture : test_util::module_env
{
	game_data_fixture()
	{
		fs::create_directories(res_root / "cards");
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		services.ctx_manager = root.require_shared<scn::context_manager>();
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		loader.load(std::make_unique<app::modules::native_library_source>(g_module_path, g_module_path.parent_path()), root);
		BOOST_REQUIRE(contexts().game_layer() != nullptr);
	}

	~game_data_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	edt::desc_file_layout layout() const
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	res::tag create(std::string_view folder, std::string_view type, std::string_view name)
	{
		const edt::document_creator creator{ { [this] { return services.descs(); }, [this] { return rs.get(); },
			[this] { return std::vector<fs::path>{ res_root }; } } };
		const edt::document_creation made = creator.create(folder, type, name);
		BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
		return made.tag;
	}

	// The list of files the picker shows, as the disk has them now.
	test_util::fake_catalog files() const
	{
		test_util::fake_catalog out;
		out.layers = 1;
		for (const auto& entry : fs::recursive_directory_iterator(res_root)) {
			if (!entry.is_regular_file() || entry.path().extension() != ".desc") continue;
			std::ifstream in(entry.path(), std::ios::binary);
			const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
			const std::string type{ json::parse(text).at("__type").as_string() };
			out.add(entry.path().lexically_relative(res_root).generic_string(), 0, "desc", type.c_str());
		}
		return out;
	}

	std::unique_ptr<edt::data_document> open(const res::tag& tag)
	{
		auto document = std::make_unique<edt::data_document>(services, layout());
		const edt::open_result opened = document->open(tag);
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
		return document;
	}

	// Creates a document, lets `edit` click through its fields, saves it, and gives the same file opened anew.
	template<class Edit>
	std::unique_ptr<edt::data_document> made_by_hand(std::string_view folder, std::string_view type, std::string_view name, Edit&& edit)
	{
		const res::tag tag = create(folder, type, name);
		const std::unique_ptr<edt::data_document> document = open(tag);
		const test_util::fake_catalog listed = files();
		{
			document_window window(*document, *services.descs(), listed);
			edit(window);
		}
		document->commit_pending();
		BOOST_TEST(document->is_dirty());
		const json::value shown = document->shown();
		const edt::save_result saved = document->save();
		BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);

		std::unique_ptr<edt::data_document> again = open(tag);
		BOOST_TEST(!again->is_dirty());
		BOOST_TEST(again->type() == type);
		BOOST_TEST(json::serialize(again->shown()) == json::serialize(shown));
		return again;
	}

	std::unique_ptr<edt::data_document> make_card(std::string_view name, const char* title, const char* cost, const std::string& rarity)
	{
		return made_by_hand("cards", dll_game::card_type, name, [&](document_window& window) {
			window.type_into("/title#value", title);
			window.press(ImGuiKey_Enter);
			window.type_into_number("/cost#value", cost);
			window.click("/rarity#value");
			window.click("/rarity#value/" + rarity);
		});
	}

	test_util::temp_dir dir{ "edt_game_data_dll" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
};

std::string text_at(const json::value& shown, std::string_view pointer)
{
	return std::string(shown.at_pointer(pointer).as_string());
}

}

BOOST_FIXTURE_TEST_SUITE(edt_game_data_dll_tests, game_data_fixture)

BOOST_AUTO_TEST_CASE(cards_a_pack_and_rules_are_made_in_the_inspector_saved_and_read_back)
{
	const auto ace = make_card("ace", "Ace of spades", "7", "legendary");
	BOOST_TEST(text_at(ace->shown(), "/title") == "Ace of spades");
	BOOST_TEST(ace->shown().at("cost").to_number<int>() == 7);
	BOOST_TEST(text_at(ace->shown(), "/rarity") == "legendary");
	const auto two = make_card("two", "Two of hearts", "2", "rare");
	BOOST_TEST(text_at(two->shown(), "/title") == "Two of hearts");

	const auto pack = made_by_hand("", dll_game::pack_type, "starter", [](document_window& window) {
		for (const char* card : { "ace", "two" }) {
			const std::string item = std::string("/cards/") + (std::string_view(card) == "ace" ? "0" : "1");
			window.click("/cards#add");
			window.frames(2);
			window.click(item + "#pick");
			window.frames(3);
			window.click(item + "#pick/cards/" + card + ".desc");
			window.frames(2);
		}
	});
	const json::array cards = pack->shown().at("cards").as_array();
	BOOST_REQUIRE_EQUAL(cards.size(), 2u);
	BOOST_TEST(std::string(cards[0].as_string()) == "res://cards/ace.desc");
	BOOST_TEST(std::string(cards[1].as_string()) == "res://cards/two.desc");

	const auto rules = made_by_hand("", dll_game::rules_type, "rules", [](document_window& window) {
		window.type_into_number("/hand#value", "6");
		window.type_into("/limits#new_key", "rounds");
		window.press(ImGuiKey_Enter);
		window.frames(2);
		window.type_into_number("/limits/rounds#value", "10");
	});
	BOOST_TEST(rules->shown().at("hand").to_number<int>() == 6);
	BOOST_TEST(rules->shown().at("limits").at("rounds").to_number<int>() == 10);
}

BOOST_AUTO_TEST_CASE(a_pack_whose_card_is_deleted_or_renamed_outside_the_editor_shows_the_problem_at_the_card)
{
	make_card("ace", "Ace", "1", "rare");
	make_card("two", "Two", "2", "rare");
	const auto pack = made_by_hand("", dll_game::pack_type, "starter", [](document_window& window) {
		for (const std::string item : { "/cards/0", "/cards/1" }) {
			window.click("/cards#add");
			window.frames(2);
			window.click(item + "#pick");
			window.frames(3);
			window.click(item + (item == "/cards/0" ? "#pick/cards/ace.desc" : "#pick/cards/two.desc"));
			window.frames(2);
		}
	});
	const std::string ace_problem = "/cards/0#problem/file not found: res://cards/ace.desc";
	const std::string two_problem = "/cards/1#problem/file not found: res://cards/two.desc";
	{
		const test_util::fake_catalog listed = files();
		const document_window window(*pack, *services.descs(), listed);
		BOOST_TEST(!window.targets.contains(ace_problem));
		BOOST_TEST(!window.targets.contains(two_problem));
	}
	fs::remove(res_root / "cards" / "ace.desc");
	fs::rename(res_root / "cards" / "two.desc", res_root / "cards" / "deuce.desc");
	const test_util::fake_catalog listed = files();
	const document_window window(*pack, *services.descs(), listed);
	BOOST_TEST(window.targets.contains(ace_problem));
	BOOST_TEST(window.targets.contains(two_problem));
	BOOST_TEST(!pack->is_dirty());
}

BOOST_AUTO_TEST_SUITE_END()
