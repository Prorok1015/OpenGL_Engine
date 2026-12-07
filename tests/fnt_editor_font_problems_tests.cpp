#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_desc.h>
#include "edt_asset_picker.h"
#include "edt_font_import.h"
#include "edt_font_problems.h"
#include "test_scene_env.hpp"

#include <boost/json/serialize.hpp>
#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <filesystem>
#include <map>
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
			// A desc that names a __parent reads it as a desc: the editor registers the same adapter.
			rs->registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO, std::ref(*rs), std::ref(*descs));
			fnt::register_font_support(*rs, *descs);
			rs->store(res::tag{ "memory://t/noto.ttf" }, read_font("NotoSans-Regular.ttf"));
			rs->store(res::tag{ "memory://t/garbage.ttf" }, test_util::to_bytes("this is not a font"));
		}

		~editor_font_env()
		{
			publisher.clear(problems);
			fnt::unregister_font_support(*rs);
			rs->unregistrate_adapter(core::desc::desc_adapter_t::INFO);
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
					[this](const res::tag& tag) { return edt::load_font(*rs, tag); },
					[this](const res::tag& tag) {
						const auto it = stamps.find(std::string(tag.view()));
						return it == stamps.end() ? std::string{ "1" } : it->second;
					});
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
		// What a file is "now": a test changes it where it changes the file's bytes (the real stamp is the asset database's record).
		std::map<std::string, std::string> stamps;
	};

	// The sfnt's table directory: where a table of the font lies.
	std::pair<std::size_t, std::size_t> table_range(const std::vector<std::byte>& font, std::string_view tag)
	{
		const auto u16 = [&](std::size_t at) { return (static_cast<std::size_t>(font[at]) << 8) | static_cast<std::size_t>(font[at + 1]); };
		const auto u32 = [&](std::size_t at) { return (u16(at) << 16) | u16(at + 2); };
		for (std::size_t i = 0; i < u16(4); ++i) {
			const std::size_t record = 12 + 16 * i;
			if (std::equal(tag.begin(), tag.end(), reinterpret_cast<const char*>(font.data()) + record)) return { u32(record + 8), u32(record + 12) };
		}
		return { 0, 0 };
	}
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
	// A file that is not there: the desc says it could not load its source and the file says why (two rows, one pointer); a file that is no
	// font is one row, the adapter's. Every row is an error of the desc.
	const auto count_of = [&](const res::tag& tag) {
		return std::ranges::count_if(found, [&](const edt::problem& row) { return row.file == tag.view(); });
	};
	BOOST_TEST(count_of(missing) == 2);
	BOOST_TEST(count_of(garbage) == 1);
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
	stamps[std::string(b.view())] = "2";
	settle(2);
	BOOST_TEST(rows().empty());
	(void)a;
}

BOOST_AUTO_TEST_CASE(AFontWhoseKerningTableIsDamaged_IsAWarning)
{
	std::vector<std::byte> damaged = read_font("NotoSans-Regular.ttf");
	const auto [offset, length] = table_range(damaged, "GPOS");
	BOOST_REQUIRE(length > 100u && offset + length <= damaged.size());
	std::fill(damaged.begin() + static_cast<std::ptrdiff_t>(offset), damaged.begin() + static_cast<std::ptrdiff_t>(offset + length), std::byte{ 0xFF });
	rs->store(res::tag{ "memory://t/nokern.ttf" }, std::move(damaged));
	const res::tag tag = font_file("nokern.font.desc", "memory://t/nokern.ttf");
	settle();
	const auto found = rows();
	BOOST_REQUIRE_EQUAL(found.size(), 1u);
	BOOST_TEST(found[0].file == tag.view());
	BOOST_TEST((found[0].severity == edt::problem_severity::warning));
	BOOST_TEST(found[0].message.find("kerning") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFontFileThatIsAddedLater_TakesTheRowAway)
{
	const res::tag tag = font_file("late.font.desc", "memory://t/late.ttf");
	settle();
	BOOST_REQUIRE_EQUAL(rows().size(), 2u);

	rs->store(res::tag{ "memory://t/late.ttf" }, read_font("NotoSans-Regular.ttf"));
	rs->signal_changed(res::tag{ "memory://t/late.ttf" });
	stamps["memory://t/late.ttf"] = "2";
	settle(2);
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AFontWhoseFallbackLoadsLater_SettlesAndStaysSettled)
{
	// The fallback is not a font file of the list: only the head asks for it, so it matures after the head did.
	put("fallback.font.desc", R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf"})");
	font_file("head.font.desc", "memory://t/noto.ttf", R"("fallback":["memory://t/fallback.font.desc"])");
	settle();
	BOOST_TEST(rows().empty());
	BOOST_TEST(!publisher.loading());
}

BOOST_AUTO_TEST_CASE(ALoadedFontNamesTheFilesItsVerdictDependsOn)
{
	const res::tag base = font_file("base.font.desc", "memory://t/noto.ttf");
	const res::tag child = put("child.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/base.font.desc"})");
	// The handle of the last pass stays: a request nobody holds is dropped by the cache and starts over.
	std::shared_ptr<void> held;
	for (int pass = 0; pass < 200; ++pass) {
		pump();
		const edt::font_load load = edt::load_font(*rs, child);
		held = load.keep;
		if (load.pending) continue;
		BOOST_REQUIRE(load.font);
		const auto has = [&](std::string_view name) {
			return std::ranges::any_of(load.depends_on, [&](const res::tag& tag) { return tag.view() == name; });
		};
		BOOST_TEST(has(base.view()));
		BOOST_TEST(has("memory://t/noto.ttf"));
		return;
	}
	BOOST_FAIL("the font did not load");
}

BOOST_AUTO_TEST_CASE(TheFontDescTheImportWrites_IsTakenByTheLoader_AndItsSourceMatchesThePickerFilter)
{
	const res::asset_id guid = res::generate_asset_id();
	const res::tag source{ "memory://t/noto.ttf" };
	const res::tag desc = put("imported.font.desc", boost::json::serialize(edt::font_importer::font_desc_json(source, guid)));
	files.push_back(desc);
	settle();
	BOOST_TEST(rows().empty());
	auto handle = rs->require<rnd::font_resource>(desc);
	handle.wait();
	BOOST_REQUIRE(handle.is_ready());
	BOOST_REQUIRE(!handle.has_error());
	BOOST_TEST(handle.get()->file()->get_tag().view() == source.view());
	BOOST_TEST(handle.get()->metrics().glyphs.size() > 1000u);
}

BOOST_AUTO_TEST_CASE(TheSourceFieldOfAFontDesc_TakesATtfAndAnOtf_InThePickerAndTheFilter)
{
	const desc::type_schema* schema = descs->find_schema("font_desc");
	BOOST_REQUIRE(schema != nullptr);
	// The key of a field is its JSON pointer ("/source"); the name is the member's.
	const auto found = std::ranges::find_if(schema->fields, [](const desc::field_schema& item) { return item.name == "source" || item.key == "/source"; });
	BOOST_REQUIRE(found != schema->fields.end());
	const desc::field_schema* field = &*found;
	const edt::picker::filter filter = edt::picker::filter_of(*field);
	BOOST_TEST(edt::picker::extension_matches("res://fonts/a.ttf", filter.extensions));
	BOOST_TEST(edt::picker::extension_matches("res://fonts/a.otf", filter.extensions));
	BOOST_TEST(!edt::picker::extension_matches("res://fonts/a.png", filter.extensions));
}

// #1715: the whole __parent chain is what a verdict depends on, the grandparent's desc included.
BOOST_AUTO_TEST_CASE(AFontNamesItsWholeParentChain_NearestFirst)
{
	const res::tag grandparent = put("chain_g.font.desc", R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf"})");
	const res::tag parent = put("chain_p.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/chain_g.font.desc"})");
	const res::tag child = put("chain_c.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/chain_p.font.desc"})");
	std::shared_ptr<void> held;
	for (int pass = 0; pass < 200; ++pass) {
		pump();
		const edt::font_load load = edt::load_font(*rs, child);
		held = load.keep;
		if (load.pending) continue;
		BOOST_REQUIRE(load.font);
		const std::vector<res::tag> expected{ res::tag{ "memory://t/noto.ttf" }, parent, grandparent };
		BOOST_TEST((load.depends_on == expected), "the file, the parent, the grandparent");
		return;
	}
	BOOST_FAIL("the font did not load");
}

BOOST_AUTO_TEST_CASE(AnEditOfTheGrandparent_JudgesTheGrandchildAgain)
{
	const res::tag grandparent = put("edit_g.font.desc", R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf"})");
	put("edit_p.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/edit_g.font.desc"})");
	const res::tag child = put("edit_c.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/edit_p.font.desc"})");
	files.push_back(child);
	settle();
	BOOST_TEST(rows().empty());

	// Only the grandparent's bytes change (a face this font does not have): neither the child's nor the parent's file did.
	rs->store(grandparent, test_util::to_bytes(R"({"__type":"font_desc","__version":1,"source":"memory://t/noto.ttf","face_index":70000})"));
	rs->signal_changed(grandparent);
	stamps[std::string(grandparent.view())] = "2";
	settle(2);
	const auto found = rows();
	BOOST_TEST(std::ranges::any_of(found, [&](const edt::problem& row) { return row.file == child.view(); }),
		"the child inherits what the grandparent refuses");
}

BOOST_AUTO_TEST_SUITE_END()
