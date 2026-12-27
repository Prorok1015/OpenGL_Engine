#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "controller/edt_desc_file_commands.h"
#include "controller/edt_document_creator.h"
#include "localization/edt_strings_setup.h"

#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>

#include <boost/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace
{
	namespace json = boost::json;
	namespace fs = std::filesystem;

	std::string read_text(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void write_text(const fs::path& path, std::string_view text)
	{
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
	}

	struct setup_fixture : test_util::scene_env
	{
		setup_fixture()
		{
			fs::create_directories(res_root);
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
			creator = std::make_unique<edt::document_creator>(edt::document_creator::ports{
				.descs = [this] { return descs.get(); }, .resources = [this] { return rs.get(); },
				.layers = [this] { return std::vector<fs::path>{ res_root }; } });
		}

		~setup_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

		// The tables can be written, the manifest cannot.
		void refuse_the_manifest()
		{
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
				res::mount_access::read_write, res::write_policy{ res::tag::default_protocol(), { "res://locale/ui.*" } });
		}

		edt::strings_setup_ports ports()
		{
			return { .resources = *rs, .descs = *descs, .layout = [this] {
					edt::desc_file_layout layout;
					layout.top_layer = [this] { return res_root; };
					layout.layers = [this] { return std::vector<fs::path>{ res_root }; };
					layout.write_blocker = [this] { return blocker; };
					return layout;
				},
				.creator = [this]() -> const edt::document_creator* { return creator.get(); },
				.edited_elsewhere = [this](const res::tag& file) { return file == elsewhere; } };
		}

		void manifest(std::string_view text) { write_text(manifest_file, text); }

		test_util::temp_dir dir{ "edt_strings_setup" };
		const fs::path res_root = dir.path() / "res";
		const fs::path manifest_file = res_root / "locale" / "localization.desc";
		const fs::path german = res_root / "locale" / "ui.de.strings.desc";
		std::unique_ptr<edt::document_creator> creator;
		std::optional<std::string> blocker;
		res::tag elsewhere;
	};

	constexpr std::string_view k_manifest_text = R"({"__type": "localization_desc", "__version": 1, "base": "en", "note": "kept",
		"languages": [{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]}]})";
}

BOOST_AUTO_TEST_SUITE(EdtStringsSetup)

BOOST_AUTO_TEST_CASE(ALanguageCode_IsWrittenOneWay_OrRefused)
{
	BOOST_CHECK_EQUAL(edt::normalized_language_code("pt-br"), "pt-BR");
	BOOST_CHECK_EQUAL(edt::normalized_language_code("EN"), "en");
	BOOST_CHECK_EQUAL(edt::normalized_language_code("zh-hans"), "zh-Hans");
	for (const char* bad : { "", "e", "english", "en-", "-en", "en_US", "en/..", "qps", "en-US-x-much-too-long" }) {
		BOOST_CHECK_MESSAGE(edt::normalized_language_code(bad).empty(), bad);
	}
}

BOOST_FIXTURE_TEST_CASE(AProjectWithoutLocalization_GetsTheManifestAndTheBaseTable, setup_fixture)
{
	BOOST_REQUIRE_EQUAL(edt::create_localization(ports(), "en", "English", false).error, "");
	const json::object written = json::parse(read_text(manifest_file)).as_object();
	BOOST_CHECK_EQUAL(std::string(written.at("base").as_string()), "en");
	const json::object table = json::parse(read_text(res_root / "locale" / "ui.en.strings.desc")).as_object();
	BOOST_CHECK_EQUAL(std::string(table.at("language").as_string()), "en");
	BOOST_CHECK(!edt::create_localization(ports(), "ru", "Russian", false).ok());
	BOOST_CHECK(!fs::exists(res_root / "locale" / "ui.ru.strings.desc"));
}

BOOST_FIXTURE_TEST_CASE(AddingALanguage_MakesItsTable_AndKeepsWhatTheManifestHolds, setup_fixture)
{
	manifest(k_manifest_text);
	BOOST_REQUIRE_EQUAL(edt::add_language(ports(), "de", "Deutsch", false).error, "");
	const json::object written = json::parse(read_text(manifest_file)).as_object();
	BOOST_CHECK_EQUAL(std::string(written.at("note").as_string()), "kept");
	BOOST_REQUIRE_EQUAL(written.at("languages").as_array().size(), 2u);
	BOOST_CHECK_EQUAL(std::string(written.at("languages").as_array()[1].as_object().at("code").as_string()), "de");
	BOOST_CHECK(fs::exists(german));
	BOOST_CHECK(!edt::add_language(ports(), "DE", "Deutsch", false).ok());
}

// The migration step assets.refs writes {guid, path} where a reference is bare: what the window writes leaves it nothing.
BOOST_FIXTURE_TEST_CASE(AfterAddLanguage_TheMigrationHasNoReferenceToWrite, setup_fixture)
{
	BOOST_REQUIRE_EQUAL(edt::create_localization(ports(), "en", "English", false).error, "");
	BOOST_REQUIRE_EQUAL(edt::add_language(ports(), "de", "Deutsch", false).error, "");

	const auto id_of = [&](const res::tag& tag) {
		fs::path meta = res_root / fs::path(std::string(tag.relative()));
		meta += res::asset_meta_suffix;
		const std::string text = read_text(meta);
		if (text.empty()) return std::optional<res::asset_id>{};
		return res::asset_id_from_text(std::string_view(json::parse(text).as_object().at("__guid").as_string()));
	};
	json::value written = json::parse(read_text(manifest_file));
	for (const json::value& language : written.at("languages").as_array()) {
		const json::object& table = language.at("tables").as_array().at(0).as_object();
		const res::tag path{ std::string(table.at("path").as_string()) };
		const std::optional<res::asset_id> id = id_of(path);
		BOOST_REQUIRE(id);
		BOOST_CHECK_EQUAL(std::string(table.at("guid").as_string()), res::to_text(*id));
	}
	desc::reference_ids ids;
	ids.id_of = id_of;
	BOOST_CHECK_EQUAL(descs->write_references_with(written, ids).total(), 0u);
}

BOOST_FIXTURE_TEST_CASE(ATableThatIsThereAlready_IsConnectedOnlyWhenAsked_AndNeverChanged, setup_fixture)
{
	manifest(k_manifest_text);
	const std::string_view table = R"({"__type": "string_table_desc", "__version": 1, "language": "DE", "strings": {"play": "Spielen"}})";
	write_text(german, table);
	const edt::strings_setup_result asked = edt::add_language(ports(), "de", "Deutsch", false);
	BOOST_CHECK(asked.existing_table == res::tag{ "res://locale/ui.de.strings.desc" });
	BOOST_CHECK_EQUAL(read_text(manifest_file), k_manifest_text);
	BOOST_REQUIRE_EQUAL(edt::add_language(ports(), "de", "Deutsch", true).error, "");
	BOOST_CHECK_EQUAL(read_text(german), table);

	manifest(k_manifest_text);
	write_text(german, R"({"__type": "string_table_desc", "__version": 1, "language": "fr", "strings": {}})");
	BOOST_CHECK(!edt::add_language(ports(), "de", "Deutsch", true).error.empty());
	BOOST_CHECK_EQUAL(read_text(manifest_file), k_manifest_text);
}

BOOST_FIXTURE_TEST_CASE(ARefusedLanguage_LeavesNothing, setup_fixture)
{
	manifest(k_manifest_text);
	elsewhere = res::tag{ "res://locale/localization.desc" };
	BOOST_CHECK(!edt::add_language(ports(), "de", "Deutsch", false).ok());
	elsewhere = res::tag{};
	blocker = "a migration runs";
	BOOST_CHECK_EQUAL(edt::add_language(ports(), "de", "Deutsch", false).error, "a migration runs");
	blocker.reset();
	BOOST_CHECK(!edt::add_language(ports(), "de", "", false).ok());
	BOOST_CHECK(!fs::exists(german));
	BOOST_CHECK_EQUAL(read_text(manifest_file), k_manifest_text);
}

BOOST_FIXTURE_TEST_CASE(AManifestThatCannotBeWritten_TakesTheNewTableAndItsFolderBack, setup_fixture)
{
	refuse_the_manifest();
	BOOST_CHECK(!edt::create_localization(ports(), "de", "Deutsch", false).ok());
	BOOST_CHECK(!fs::exists(res_root / "locale"));
}

BOOST_FIXTURE_TEST_CASE(ALanguageTheManifestCannotName_LeavesNoTable, setup_fixture)
{
	manifest(k_manifest_text);
	refuse_the_manifest();
	BOOST_CHECK(!edt::add_language(ports(), "de", "Deutsch", false).ok());
	BOOST_CHECK(!fs::exists(german));
	BOOST_CHECK_EQUAL(read_text(manifest_file), std::string(k_manifest_text));
}

BOOST_FIXTURE_TEST_CASE(AManifestThatInheritsItsLanguages_GetsNoListOfItsOwn, setup_fixture)
{
	constexpr std::string_view inherited = R"({"__type": "localization_desc", "__parent": "res://base/localization.desc"})";
	manifest(inherited);
	const std::string why = edt::add_language(ports(), "de", "Deutsch", false).error;
	BOOST_CHECK_MESSAGE(why.find("__parent") != std::string::npos, why);
	BOOST_CHECK(!fs::exists(german));
	BOOST_CHECK_EQUAL(read_text(manifest_file), std::string(inherited));
}

BOOST_AUTO_TEST_SUITE_END()
