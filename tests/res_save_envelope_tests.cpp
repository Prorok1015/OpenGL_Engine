#include <boost/test/unit_test.hpp>
#include <snk/resource/res_save_envelope.h>
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(res::envelope_status)

// The envelope of a save file (#1488): a header with the game's version of its bytes, their size and a SHA-256.
namespace {

std::vector<std::byte> bytes_of(std::string_view text)
{
	const auto* first = reinterpret_cast<const std::byte*>(text.data());
	return { first, first + text.size() };
}

std::string text_of(std::span<const std::byte> bytes)
{
	return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
}

}

BOOST_AUTO_TEST_SUITE(ResSaveEnvelope)

BOOST_AUTO_TEST_CASE(WhatIsSealed_IsOpenedAgain_WithTheGamesVersion)
{
	const std::vector<std::byte> file = res::seal_save(bytes_of("the game's bytes"), 7);
	BOOST_TEST(file.size() == res::k_save_header_bytes + 16u);
	const res::opened_save opened = res::open_save(file);
	BOOST_TEST(opened.status == res::envelope_status::ok);
	BOOST_TEST(opened.format_version == 7u);
	BOOST_TEST(text_of(opened.bytes) == "the game's bytes");
}

BOOST_AUTO_TEST_CASE(NothingIsAlsoASave)
{
	const std::vector<std::byte> file = res::seal_save({}, 0);
	BOOST_TEST(file.size() == res::k_save_header_bytes);
	const res::opened_save opened = res::open_save(file);
	BOOST_TEST(opened.status == res::envelope_status::ok);
	BOOST_TEST(opened.bytes.empty());
}

BOOST_AUTO_TEST_CASE(TheHeaderIsLittleEndian_WithTheMagicFirst)
{
	const std::vector<std::byte> file = res::seal_save(bytes_of("x"), 0x01020304u);
	BOOST_TEST((file[0] == std::byte{ 'S' } && file[1] == std::byte{ 'N' } && file[2] == std::byte{ 'K' } && file[3] == std::byte{ 'S' }));
	BOOST_TEST((file[4] == std::byte{ 1 } && file[5] == std::byte{ 0 } && file[6] == std::byte{ 0 } && file[7] == std::byte{ 0 }));
	BOOST_TEST((file[8] == std::byte{ 4 } && file[9] == std::byte{ 3 } && file[10] == std::byte{ 2 } && file[11] == std::byte{ 1 }));
	BOOST_TEST((file[12] == std::byte{ 1 } && file[13] == std::byte{ 0 }));
}

BOOST_AUTO_TEST_CASE(AFileCutShort_IsNeverASave)
{
	const std::vector<std::byte> file = res::seal_save(bytes_of(std::string(300, 'g')), 1);
	for (std::size_t length = 0; length < file.size(); ++length) {
		BOOST_TEST_CONTEXT("cut at " << length) {
			BOOST_TEST(res::open_save(std::span<const std::byte>(file.data(), length)).status != res::envelope_status::ok);
		}
	}
	std::vector<std::byte> longer = file;
	longer.push_back(std::byte{ 0 });
	BOOST_TEST(res::open_save(longer).status == res::envelope_status::bad_size);
}

BOOST_AUTO_TEST_CASE(AByteChangedAnywhere_IsNeverASave_AndOnlyAHigherEnvelopeVersionIsANewerBuild)
{
	const std::vector<std::byte> file = res::seal_save(bytes_of(std::string(300, 'g')), 1);
	for (std::size_t at = 0; at < file.size(); ++at) {
		std::vector<std::byte> changed = file;
		changed[at] ^= std::byte{ 0x01 };
		BOOST_TEST_CONTEXT("changed at " << at) {
			const res::envelope_status status = res::open_save(changed).status;
			if (at == 4) {
				// 1 with its low bit changed is 0: no build wrote that, it is damage and not "a newer build".
				BOOST_TEST(status == res::envelope_status::bad_version);
			} else if (at > 4 && at < 8) {
				BOOST_TEST(status == res::envelope_status::unsupported_version);
			} else {
				BOOST_TEST(status != res::envelope_status::ok);
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotASave_IsToldByItsMagic)
{
	const std::vector<std::byte> zeros(200, std::byte{ 0 });
	BOOST_TEST(res::open_save(zeros).status == res::envelope_status::bad_magic);
	BOOST_TEST(res::open_save({}).status == res::envelope_status::too_short);
}

BOOST_AUTO_TEST_CASE(TheEnvelopeVersionZeroIsDamage_AndOnlyAHigherOneIsANewerBuild)
{
	std::vector<std::byte> file = res::seal_save(bytes_of("bytes"), 1);
	file[4] = std::byte{ 0 };
	BOOST_TEST(res::open_save(file).status == res::envelope_status::bad_version);
	file[4] = std::byte{ 2 };
	BOOST_TEST(res::open_save(file).status == res::envelope_status::unsupported_version);
	file[4] = std::byte{ 0xFF };
	file[7] = std::byte{ 0xFF };
	BOOST_TEST(res::open_save(file).status == res::envelope_status::unsupported_version);
}

// The format on disk, byte for byte: a change of what the hash covers, of the order of the fields or of their width breaks
// this test, and so it is a change of the format (a new envelope version), never a quiet one.
BOOST_AUTO_TEST_CASE(TheFormatIsFixedByAKnownFile)
{
	const std::string expected =
		"534e4b53"                                                          // magic SNKS
		"01000000"                                                          // envelope version 1
		"02000000"                                                          // the game's version 2
		"0300000000000000"                                                  // size 3
		"cd569f7c0900b6bd9ded8388781bebf44d352ec46c9611714ad2a62c73a95329"  // SHA-256 of the 20 bytes above and the payload
		"616263";                                                           // "abc"
	const std::vector<std::byte> file = res::seal_save(bytes_of("abc"), 2);
	std::string hex;
	for (const std::byte b : file) {
		constexpr char digits[] = "0123456789abcdef";
		hex += digits[std::to_integer<unsigned>(b) >> 4];
		hex += digits[std::to_integer<unsigned>(b) & 0xF];
	}
	BOOST_TEST(hex == expected);
	const res::opened_save opened = res::open_save(file);
	BOOST_TEST(opened.status == res::envelope_status::ok);
	BOOST_TEST(opened.format_version == 2u);
	BOOST_TEST(text_of(opened.bytes) == "abc");
}

BOOST_AUTO_TEST_CASE(TheGamesVersionIsPartOfWhatTheHashCovers)
{
	std::vector<std::byte> file = res::seal_save(bytes_of("bytes"), 1);
	file[8] = std::byte{ 2 };
	BOOST_TEST(res::open_save(file).status == res::envelope_status::bad_hash);
}

BOOST_AUTO_TEST_CASE(TheHeaderAloneTellsANewerBuildFromDamage)
{
	const std::vector<std::byte> file = res::seal_save(bytes_of("x"), 1);
	const auto head = [&](std::size_t count) { return std::span<const std::byte>(file.data(), count); };
	BOOST_TEST(res::check_save_header(head(res::k_save_header_bytes)) == res::envelope_status::ok);
	BOOST_TEST(res::check_save_header(head(3)) == res::envelope_status::too_short);

	std::vector<std::byte> changed = file;
	changed[4] = std::byte{ 2 };
	BOOST_TEST(res::check_save_header(changed) == res::envelope_status::unsupported_version);
	changed[4] = std::byte{ 0 };
	BOOST_TEST(res::check_save_header(changed) == res::envelope_status::bad_version);
	changed = file;
	changed[0] = std::byte{ 'X' };
	BOOST_TEST(res::check_save_header(changed) == res::envelope_status::bad_magic);
}

BOOST_AUTO_TEST_SUITE_END()
