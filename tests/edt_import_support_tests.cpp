#include <boost/test/unit_test.hpp>
#include "test_temp_dir.hpp"
#include "edt_import_support.h"
#include <snk/command/cmd_types.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// What the imports of a file share (#1652, moved out of the picture import): names, the single read of a source and the check that it is
// still the file a person was shown. The write of a new file is covered by the picture import's own cases.

namespace fs = std::filesystem;
namespace support = edt::import_support;

namespace
{
	void write_text(const fs::path& path, const std::string& text)
	{
		fs::create_directories(path.parent_path());
		std::ofstream out(path, std::ios::binary);
		out << text;
	}

	support::source_state state_of(const fs::path& path)
	{
		support::source_state state;
		state.source = fs::canonical(path);
		state.size = fs::file_size(state.source);
		state.modified = fs::last_write_time(state.source);
		state.id = edt::file_id_of(state.source);
		return state;
	}
}

BOOST_AUTO_TEST_SUITE(EdtImportSupport)

BOOST_AUTO_TEST_CASE(Names_ExtensionInLowerCase_JoinedFolder_SizeText)
{
	BOOST_TEST(support::extension_of("Face.PNG") == ".png");
	BOOST_TEST(support::extension_of("a.tar.gz") == ".gz");
	BOOST_TEST(support::extension_of(".hidden").empty());
	BOOST_TEST(support::extension_of("noext").empty());
	BOOST_TEST(support::lowered("AbC") == "abc");
	BOOST_TEST(support::joined("", "a.ttf") == "a.ttf");
	BOOST_TEST(support::joined("fonts", "a.ttf") == "fonts/a.ttf");
	BOOST_TEST(support::size_text(1048576) == "1048576 bytes (1.0 MiB)");
	BOOST_TEST(support::from_utf8("fonts/a.ttf") == fs::path("fonts/a.ttf"));
}

BOOST_AUTO_TEST_CASE(Shown_HasNoRawControlCharacter)
{
	const std::string text = support::shown(std::string("a\nb\tc\x01"));
	BOOST_TEST(text.find('\n') == std::string::npos);
	BOOST_TEST(text.find('\t') == std::string::npos);
	BOOST_TEST(text.find('\x01') == std::string::npos);
}

BOOST_AUTO_TEST_CASE(NameHeld_IsNothingForAFreeName_AndTheLayerAndHolderForATakenOne)
{
	test_util::temp_dir dir("import_support_names");
	const fs::path engine = dir.path() / "engine";
	const fs::path project = dir.path() / "project";
	write_text(project / "fonts" / "a.ttf", "x");
	fs::create_directories(engine);
	const std::vector<fs::path> layers{ engine, project };

	BOOST_TEST(!support::name_held(layers, "fonts/free.ttf").has_value());
	const auto held = support::name_held(layers, "fonts/a.ttf");
	BOOST_REQUIRE(held.has_value());
	BOOST_TEST(std::string(held->first) == std::string(cmd::codes::needs_input));
	BOOST_TEST(held->second.find("is taken in the") != std::string::npos);
	BOOST_TEST(held->second.find("a.ttf") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(NameHeld_ALeftResourceOfADeletedFileIsSaid)
{
	test_util::temp_dir dir("import_support_meta");
	const fs::path project = dir.path() / "project";
	write_text(project / "fonts" / "gone.ttf.resource", "{}");
	const auto held = support::name_held({ project }, "fonts/gone.ttf");
	BOOST_REQUIRE(held.has_value());
	BOOST_TEST(held->second.find(".resource") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ReadCheckedSource_ReadsTheFileOnce_AndRefusesAFileThatChanged)
{
	test_util::temp_dir dir("import_support_read");
	const fs::path file = dir.path() / "source.bin";
	write_text(file, "twelve bytes");
	const support::source_state state = state_of(file);
	BOOST_TEST(support::identity_problem(state, nullptr).empty());

	const std::vector<std::byte> bytes = support::read_checked_source(state, nullptr);
	BOOST_REQUIRE_EQUAL(bytes.size(), 12u);
	BOOST_TEST(static_cast<char>(bytes[0]) == 't');

	write_text(file, "twelve bytes and more");
	BOOST_TEST(support::identity_problem(state, nullptr).find("size") != std::string::npos);
	BOOST_CHECK_THROW(support::read_checked_source(state, nullptr), std::runtime_error);

	fs::remove(file);
	BOOST_TEST(!support::identity_problem(state, nullptr).empty());
	BOOST_CHECK_THROW(support::read_checked_source(state, nullptr), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(IdentityProblem_ARelativeSpellingOfThePathIsAnotherPath)
{
	test_util::temp_dir dir("import_support_path");
	const fs::path file = dir.path() / "source.bin";
	write_text(file, "abc");
	support::source_state state = state_of(file);
	state.source = state.source.parent_path() / "." / "source.bin";
	BOOST_TEST(!support::identity_problem(state, nullptr).empty());
}

BOOST_AUTO_TEST_CASE(TempLeaf_IsAHiddenTmpSiblingOfTheLeaf)
{
	const fs::path leaf = support::temp_leaf_for("a.ttf");
	const std::string name = leaf.string();
	BOOST_TEST(name.starts_with(".a.ttf."));
	BOOST_TEST(name.ends_with(".tmp"));
}

BOOST_AUTO_TEST_SUITE_END()
