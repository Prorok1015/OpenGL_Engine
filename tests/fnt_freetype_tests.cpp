#include <snk/font_rasterizer/fnt_probe.h>

#include <boost/test/unit_test.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
	std::vector<std::byte> read_font(const char* file)
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / file;
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) {
			bytes[i] = static_cast<std::byte>(chars[i]);
		}
		return bytes;
	}
}

BOOST_AUTO_TEST_SUITE(FntFreeType)

BOOST_AUTO_TEST_CASE(ProbeFont_ReadsTheShippedNotoSans)
{
	for (const char* file : { "NotoSans-Regular.ttf", "NotoSans-Bold.ttf" }) {
		const std::vector<std::byte> bytes = read_font(file);
		const std::optional<fnt::font_probe> probe = fnt::probe_font(bytes);
		BOOST_REQUIRE_MESSAGE(probe.has_value(), file);
		BOOST_TEST(probe->family == "Noto Sans", file);
		BOOST_TEST(probe->glyph_count == 3884u, file);
		BOOST_TEST(probe->units_per_em == 1000u, file);
		// Noto Sans keeps its kerning in GPOS and has no `kern` table (checked on the files); 3884 glyphs in both.
		BOOST_TEST(probe->has_gpos_table, file);
		BOOST_TEST(!probe->has_kern_table, file);
		// FreeType 2.13.3 with TT_CONFIG_OPTION_GPOS_KERNING (snk_ftoption.h) reports the GPOS kerning of Noto Sans (draft CI of #1680).
		BOOST_TEST(probe->reports_kerning, file);
	}
}

BOOST_AUTO_TEST_CASE(ProbeFont_RefusesNoBytes_AndWhatIsNotAFont)
{
	BOOST_TEST(!fnt::probe_font({}).has_value());
	const std::vector<std::byte> text{ std::byte{ 'n' }, std::byte{ 'o' }, std::byte{ 't' }, std::byte{ ' ' }, std::byte{ 'a' }, std::byte{ ' ' }, std::byte{ 'f' }, std::byte{ 'o' }, std::byte{ 'n' }, std::byte{ 't' } };
	BOOST_TEST(!fnt::probe_font(text).has_value());
	std::vector<std::byte> truncated = read_font("NotoSans-Regular.ttf");
	truncated.resize(64);
	BOOST_TEST(!fnt::probe_font(truncated).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
