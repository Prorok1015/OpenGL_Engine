#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_desc.h>
#include "edt_font_problems.h"
#include "test_scene_env.hpp"

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

// #1652: the source `fonts` of Problems over the real font adapter and the shipped Noto Sans: the loads are the resource system's.

namespace
{
	std::vector<std::byte> read_font(const char* file)
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / file;
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) bytes[i] = static_cast<std::byte>(chars[i]);
		return bytes;
	}

	struct editor_font_env : test_util::ram_res_env
	{
		editor_font_env()
		{
			descs = std::make_unique<desc::desc_system>(*rs);
			descs->register_document<rnd::font_desc>("font_desc");
			fnt::register_font_support(*rs, *descs);
			rs->store(res::tag{ "memory://t/noto.ttf" }, read_font("NotoSans-Regular.ttf"));
			rs->store(res::tag{ "memory://t/garbage.ttf" }, test_util::to_bytes("this is not a font"));
		}

		~editor_font_env()
		{
			publisher.clear(problems);
			fnt::unregister_font_support(*rs);
			descs->unregister_desc("font_desc");
			descs.reset();
			rs.reset();
		}

		res::tag font_file(std::string_view name, std::string_view source, std::string_view extra = {})
		{
			std::string text = R"({"__type":"font_desc","__version":1,"source":")";
			text += source;
			text += '"';
			if (!extra.empty()) {
				text += ',';
				text += extra;
			}
			text += '}';
			files.push_back(put(name, text));
			return files.back();
		}

		// Passes until the loads settled (each one is a load of the resource system on the manual task system).
		void settle(std::uint64_t revision = 1)
		{
			for (int pass = 0; pass < 200; ++pass) {
				pump();
				publisher.follow(problems, revision, [this] { return files; },
					[this](const res::tag& tag) { return edt::load_font(*rs, tag); });
				if (!publisher.loading()) return;
			}
			BOOST_FAIL("the fonts did not settle");
		}

		std::vector<edt::problem> rows() const
		{
			std::vector<edt::problem> out;
			for (const edt::sourced_problem& item : problems.list()) {
				if (item.source == edt::font_problem_publisher::source) out.push_back(item.item);
			}
			return out;
		}

		std::unique_ptr<desc::desc_system> descs;
		edt::problem_list problems;
		edt::font_problem_publisher publisher;
		std::vector<res::tag> files;
	};
}

BOOST_FIXTURE_TEST_SUITE(FntEditorFontProblems, editor_font_env)

BOOST_AUTO_TEST_CASE(AGoodFont_HasNoRows)
{
	font_file("good.font.desc", "memory://t/noto.ttf");
	settle();
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AFontWhoseFileIsMissing_AndOneWhoseFileIsNoFont_AreErrorRowsOfTheirOwn)
{
	const res::tag missing = font_file("missing.font.desc", "memory://t/nothing.ttf");
	const res::tag garbage = font_file("garbage.font.desc", "memory://t/garbage.ttf");
	settle();
	const auto found = rows();
	// Each font has its row (the failed file may add one of its own).
	for (const res::tag& tag : { missing, garbage }) {
		const auto own = std::ranges::find_if(found, [&](const edt::problem& row) {
			return row.file == tag.view() && row.message.find("/source") != std::string::npos;
		});
		BOOST_REQUIRE_MESSAGE(own != found.end(), tag.view());
		BOOST_TEST((own->severity == edt::problem_severity::error));
	}
}

BOOST_AUTO_TEST_CASE(ARefusedFontDesc_SaysTheKeyAndTheKind)
{
	const res::tag tag = font_file("refused.font.desc", "memory://t/noto.ttf", R"("face_index":70000)");
	settle();
	const auto found = rows();
	BOOST_REQUIRE_EQUAL(found.size(), 1u);
	BOOST_TEST(found[0].file == tag.view());
	BOOST_TEST(found[0].code == "schema");
	BOOST_TEST(found[0].message.find("/face_index") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFallbackCycleOfTwoFonts_IsAWarningOfEach_AndMendingTheFileClearsIt)
{
	const res::tag a = font_file("cycle_a.font.desc", "memory://t/noto.ttf", R"("fallback":["memory://t/cycle_b.font.desc"])");
	const res::tag b = font_file("cycle_b.font.desc", "memory://t/noto.ttf", R"("fallback":["memory://t/cycle_a.font.desc"])");
	settle();
	auto found = rows();
	BOOST_REQUIRE_EQUAL(found.size(), 2u);
	BOOST_TEST(std::ranges::all_of(found, [](const edt::problem& row) { return row.message.find("cycle") != std::string::npos; }));

	rs->store(b, test_util::to_bytes(R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf"})"));
	rs->signal_changed(b);
	settle(2);
	BOOST_TEST(rows().empty());
	(void)a;
}

BOOST_AUTO_TEST_SUITE_END()
