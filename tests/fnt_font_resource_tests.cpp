#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/render/text/rnd_font_desc.h>
#include "test_scene_env.hpp"

#include <boost/test/unit_test.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

// #1652: `*.font.desc` as rnd::font_resource through the resource system: one resource per font, the reload of the .ttf and of the
// desc, a broken file, the fallback chain. The .ttf is only in the memory:// store: whatever loads it, loads it through the resources.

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

	struct font_env : test_util::ram_res_env
	{
		font_env()
		{
			descs = std::make_unique<desc::desc_system>(*rs);
			descs->register_document<rnd::font_desc>("font_desc");
			fnt::register_font_support(*rs, *descs);
			regular = read_font("NotoSans-Regular.ttf");
			bold = read_font("NotoSans-Bold.ttf");
			rs->store(ttf, regular);
		}

		~font_env()
		{
			fnt::unregister_font_support(*rs);
			descs->unregister_desc("font_desc");
			descs.reset();
			rs.reset();
		}

		res::tag desc_at(std::string_view name, std::string_view json)
		{
			return put(name, json);
		}

		res::tag simple(std::string_view name, std::string_view extra = {})
		{
			std::string text = R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf")";
			if (!extra.empty()) {
				text += ",";
				text += extra;
			}
			text += "}";
			return put(name, text);
		}

		std::shared_ptr<const rnd::font_resource> font(const res::tag& tag)
		{
			auto handle = require_loaded<rnd::font_resource>(tag);
			return handle.is_ready() && !handle.has_error() ? handle.get() : nullptr;
		}

		std::unique_ptr<desc::desc_system> descs;
		std::vector<std::byte> regular;
		std::vector<std::byte> bold;
		res::tag ttf{ "memory://t/noto.ttf" };
	};
}

BOOST_FIXTURE_TEST_SUITE(FntFontResource, font_env)

BOOST_AUTO_TEST_CASE(AFontDesc_LoadsAsAFontResource_WithTheMetricsOfItsFile)
{
	const res::tag tag = simple("regular.font.desc");
	const auto loaded = font(tag);
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->metrics().units_per_em == 1000u);
	BOOST_TEST(loaded->metrics().glyphs.size() == 3884u);
	BOOST_TEST(loaded->metrics().glyph(loaded->metrics().glyph_of(U'A'))->advance == 639u);
	BOOST_TEST(loaded->metrics().kerning_of(loaded->metrics().glyph_of(U'A'), loaded->metrics().glyph_of(U'V')) == -40);
	BOOST_TEST(loaded->line_height() == 1.f);
	BOOST_TEST(loaded->fallback().empty());
	BOOST_TEST(loaded->bytes().size() == regular.size());
	BOOST_TEST(loaded->generation() > 0u);
}

BOOST_AUTO_TEST_CASE(TwoTextsWithOneFont_GetOneFontResource)
{
	const res::tag tag = simple("one.font.desc");
	const auto first = require_loaded<rnd::font_resource>(tag);
	const auto second = require_loaded<rnd::font_resource>(tag);
	BOOST_REQUIRE(first.is_ready());
	BOOST_REQUIRE(second.is_ready());
	BOOST_CHECK(first.get().get() == second.get().get());
	BOOST_CHECK(first.get_control_block() == second.get_control_block());
}

BOOST_AUTO_TEST_CASE(ANewTtf_LoadsTheFontAgain_WithAHigherGeneration)
{
	const res::tag tag = simple("reload_ttf.font.desc");
	const auto before = font(tag);
	BOOST_REQUIRE(before);
	rs->store(ttf, bold);
	rs->signal_changed(ttf);
	pump();
	const auto after = font(tag);
	BOOST_REQUIRE(after);
	BOOST_CHECK(after.get() != before.get());
	BOOST_TEST(after->generation() > before->generation());
	BOOST_TEST(after->metrics().glyph(after->metrics().glyph_of(U'A'))->advance == 692u);
	BOOST_TEST(before->metrics().glyph(before->metrics().glyph_of(U'A'))->advance == 639u);
}

BOOST_AUTO_TEST_CASE(ANewFontDesc_LoadsTheFontAgain_WithAHigherGeneration)
{
	const res::tag tag = simple("reload_desc.font.desc");
	const auto before = font(tag);
	BOOST_REQUIRE(before);
	BOOST_TEST(before->line_height() == 1.f);
	simple("reload_desc.font.desc", R"("line_height":1.25)");
	rs->signal_changed(tag);
	pump();
	const auto after = font(tag);
	BOOST_REQUIRE(after);
	BOOST_TEST(after->generation() > before->generation());
	BOOST_TEST(after->line_height() == 1.25f);
}

BOOST_AUTO_TEST_CASE(ABrokenTtf_FailsTheLoad_WithoutCrashing_AndTheFileFixedLoadsIt)
{
	const res::tag tag = simple("broken.font.desc");
	std::vector<std::byte> garbage(2048, std::byte{ 0x5A });
	rs->store(ttf, garbage);
	auto handle = require_loaded<rnd::font_resource>(tag);
	BOOST_TEST(handle.has_error());
	std::vector<std::byte> truncated = regular;
	truncated.resize(100);
	rs->store(ttf, truncated);
	rs->signal_changed(ttf);
	pump();
	BOOST_TEST(require_loaded<rnd::font_resource>(tag).has_error());

	rs->store(ttf, regular);
	rs->signal_changed(ttf);
	pump();
	BOOST_TEST(font(tag) != nullptr);
}

BOOST_AUTO_TEST_CASE(AMissingTtf_AndAWrongDesc_FailTheLoad)
{
	ram->erase(ttf);
	BOOST_TEST(require_loaded<rnd::font_resource>(simple("no_file.font.desc")).has_error());
	rs->store(ttf, regular);

	BOOST_TEST(require_loaded<rnd::font_resource>(put("not_a_font.font.desc", R"({"__type":"shader_desc","__version":1})")).has_error());
	BOOST_TEST(require_loaded<rnd::font_resource>(put("no_source.font.desc", R"({"__type":"font_desc","__version":1})")).has_error());
	BOOST_TEST(require_loaded<rnd::font_resource>(put("user_source.font.desc", R"({"__type":"font_desc","__version":1,"source":"user://x.ttf"})")).has_error());
}

BOOST_AUTO_TEST_CASE(AnUnknownKey_AnEmptyCharset_ABadFaceAndABadLineHeight_AreRefused)
{
	for (const char* extra : { R"("charsets":["U+0041"])", R"("charset":[])", R"("charset":["A"])", R"("face_index":-1)", R"("face_index":7)",
		R"("line_height":0)", R"("line_height":-2.5)" }) {
		BOOST_TEST(require_loaded<rnd::font_resource>(simple("bad.font.desc", extra)).has_error(), extra);
		rs->signal_changed(res::tag{ "memory://t/bad.font.desc" });
		pump();
	}
	BOOST_TEST(font(simple("good_charset.font.desc", R"("charset":["U+0041-005a","U+0061-007A"])")) != nullptr);
}

BOOST_AUTO_TEST_CASE(AFontThatIsItsOwnFallback_FailsTheLoad)
{
	BOOST_TEST(require_loaded<rnd::font_resource>(simple("self.font.desc", R"("fallback":["memory://t/self.font.desc"])")).has_error());
}

BOOST_AUTO_TEST_CASE(AFallbackCycleOfTwoFonts_LoadsBoth_AndTheChainStopsWithAProblem)
{
	const res::tag a = simple("cycle_a.font.desc", R"("fallback":["memory://t/cycle_b.font.desc"])");
	const res::tag b = simple("cycle_b.font.desc", R"("fallback":["memory://t/cycle_a.font.desc"])");
	BOOST_REQUIRE(font(a));
	BOOST_REQUIRE(font(b));
	const rnd::font_chain chain = rnd::walk_font_chain(a, [this](const res::tag& tag) { return font(tag); });
	BOOST_TEST(chain.fonts.size() == 2u);
	BOOST_REQUIRE_EQUAL(chain.problems.size(), 1u);
	BOOST_TEST(chain.problems[0].find("cycle") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFallback_IsFoundThroughTheChain)
{
	const res::tag base = simple("chain_base.font.desc");
	const res::tag top = simple("chain_top.font.desc", R"("fallback":["memory://t/chain_base.font.desc"])");
	BOOST_REQUIRE(font(top));
	const rnd::font_chain chain = rnd::walk_font_chain(top, [this](const res::tag& tag) { return font(tag); });
	BOOST_TEST(chain.problems.empty());
	BOOST_REQUIRE_EQUAL(chain.fonts.size(), 2u);
	BOOST_CHECK(chain.fonts[0]->get_tag() == top);
	BOOST_CHECK(chain.fonts[1]->get_tag() == base);
}

BOOST_AUTO_TEST_SUITE_END()
