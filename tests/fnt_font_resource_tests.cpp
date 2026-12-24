#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/render/text/rnd_font_desc.h>
#include <snk/resource/res_pack.h>
#include <snk/resource/res_pack_writer.h>
#include "test_asset_ids_index.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <vector>

// #1652: `*.font.desc` as rnd::font_resource through the resource system: one resource per font, the reload of the .ttf and of the
// desc, a broken file, the fallback chain. The .ttf is only in the memory:// store: whatever loads it, loads it through the resources.

namespace
{
	struct not_a_font_desc : desc::schema_desc<not_a_font_desc, desc::schema_kind::desc>
	{
		static constexpr std::string_view __type = "not_a_font_desc";
		using base_type = desc::desc_base;

		int albedo = 0;

		BOOST_DESCRIBE_CLASS(not_a_font_desc, (), (albedo), (), ())
	};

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
			descs->register_document<not_a_font_desc>("not_a_font_desc");
			rs->registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO, std::ref(*rs), std::ref(*descs));
			fnt::register_font_support(*rs, *descs);
			regular = read_font("NotoSans-Regular.ttf");
			bold = read_font("NotoSans-Bold.ttf");
			rs->store(ttf, regular);
		}

		~font_env()
		{
			fnt::unregister_font_support(*rs);
			rs->unregistrate_adapter(core::desc::desc_adapter_t::INFO);
			descs->unregister_desc("not_a_font_desc");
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

		template<class T>
		static std::vector<res::diagnostic> diagnostics_of(const res::res_handle<T>& handle)
		{
			res::diagnostics_collector collector;
			collector.collect(handle.get_control_block());
			return collector.items();
		}

		// Whether the failed load says `kind` at `path` of the JSON.
		static bool says(const std::vector<res::diagnostic>& items, std::string_view kind, std::string_view path)
		{
			return std::ranges::any_of(items, [&](const res::diagnostic& d) { return d.kind == kind && d.json_path == path; });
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
	BOOST_TEST(loaded->face_index() == 0u);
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

BOOST_AUTO_TEST_CASE(ABrokenTtf_SaysWhereItIs_AndAFileCutInHalfDoesNotCrashEither)
{
	const res::tag tag = simple("broken_says.font.desc");
	rs->store(ttf, std::vector<std::byte>(2048, std::byte{ 0x5A }));
	auto handle = require_loaded<rnd::font_resource>(tag);
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "load", "/source"));

	std::vector<std::byte> half = regular;
	half.resize(regular.size() / 2);
	rs->store(ttf, half);
	rs->signal_changed(ttf);
	pump();
	handle = require_loaded<rnd::font_resource>(tag);
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "load", "/source"));
}

BOOST_AUTO_TEST_CASE(AMissingTtf_FailsTheLoad_AndLoadsOnceItIsThere)
{
	ram->erase(ttf);
	const res::tag tag = simple("late_ttf.font.desc");
	auto handle = require_loaded<rnd::font_resource>(tag);
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "load", "/source"));

	rs->store(ttf, regular);
	rs->signal_changed(ttf);
	pump();
	const auto loaded = font(tag);
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->metrics().glyphs.size() == 3884u);
}

BOOST_AUTO_TEST_CASE(AWrongDesc_FailsTheLoad_WithTheKindAndThePathOfWhatIsWrong)
{
	struct refusal
	{
		const char* extra;
		const char* kind;
		const char* path;
	};
	const refusal refusals[] = {
		{ R"("charsets":["U+0041"])", "schema", "/charsets" },
		{ R"("charset":[])", "schema", "/charset" },
		{ R"("charset":["A"])", "schema", "/charset/0" },
		{ R"("charset":["u+0041"])", "schema", "/charset/0" },
		{ R"("charset":["U+0000-0800"])", "schema", "/charset" },
		{ R"("face_index":-1)", "schema", "/face_index" },
		{ R"("face_index":65536)", "schema", "/face_index" },
		{ R"("face_index":7)", "load", "/source" },
		{ R"("line_height":0)", "schema", "/line_height" },
		{ R"("line_height":-2.5)", "schema", "/line_height" },
		{ R"("line_height":17)", "schema", "/line_height" },
		{ R"("fallback":[""])", "schema", "/fallback/0" },
		{ R"("fallback":["memory://t/refused.font.desc"])", "schema", "/fallback/0" },
	};
	for (const refusal& wrong : refusals) {
		const res::tag tag = simple("refused.font.desc", wrong.extra);
		const auto handle = require_loaded<rnd::font_resource>(tag);
		BOOST_REQUIRE_MESSAGE(handle.has_error(), wrong.extra);
		BOOST_TEST(says(diagnostics_of(handle), wrong.kind, wrong.path), wrong.extra);
		rs->signal_changed(tag);
		pump();
	}
	BOOST_TEST(font(simple("good_charset.font.desc", R"("charset":["U+0041-005a","U+0061-007A"])")) != nullptr);

	auto handle = require_loaded<rnd::font_resource>(put("no_source.font.desc", R"({"__type":"font_desc","__version":1})"));
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "schema", "/source"));
	handle = require_loaded<rnd::font_resource>(put("user_source.font.desc", R"({"__type":"font_desc","__version":1,"source":"user://x.ttf"})"));
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "schema", "/source"));
}

BOOST_AUTO_TEST_CASE(AFileThatIsAnotherTypeOrANewerVersion_IsRefusedByWhatItIs_NotByItsKeys)
{
	// A desc of another registered type has keys a font_desc has not: the refusal is the type, at /__type.
	auto handle = require_loaded<rnd::font_resource>(put("a_shader.font.desc", R"({"__type":"not_a_font_desc","__version":1,"albedo":1})"));
	BOOST_REQUIRE(handle.has_error());
	const auto wrong_type = diagnostics_of(handle);
	BOOST_TEST(says(wrong_type, "unknown_type", "/__type"));
	BOOST_TEST(!says(wrong_type, "schema", "/albedo"));

	// A file of a version this engine does not know is refused as that, not for the keys it may have added.
	handle = require_loaded<rnd::font_resource>(put("newer.font.desc",
		R"({"__type":"font_desc","__version":99,"source":"memory://t/noto.ttf","a_key_of_version_99":true})"));
	BOOST_REQUIRE(handle.has_error());
	const auto newer = diagnostics_of(handle);
	BOOST_TEST(says(newer, "load", ""));
	BOOST_TEST(!says(newer, "schema", "/a_key_of_version_99"));
}

BOOST_AUTO_TEST_CASE(AParentWhoseGuidNoFileHolds_IsTheFileOfItsPath_ForTheDescAndTheFontAlike)
{
	const res::tag parent = simple("parent.font.desc", R"("line_height":1.5)");
	const res::tag child = put("moved.font.desc",
		R"({"__type":"font_desc","__version":1,"__parent":{"guid":"00000000-0000-4000-8000-00000000f001","path":"memory://t/parent.font.desc"}})");
	const auto base = font(parent);
	const auto moved = font(child);
	BOOST_REQUIRE(base);
	BOOST_REQUIRE(moved);
	BOOST_TEST(moved->line_height() == 1.5f);
	BOOST_CHECK(std::ranges::equal(moved->file()->bytes(), base->file()->bytes()));
}

BOOST_AUTO_TEST_CASE(AParentWrittenAsGuidAndPath_IsTheFileThatHasTheGuid_ForTheDescAndTheFontAlike)
{
	const res::tag parent = simple("moved_parent.font.desc", R"("line_height":1.5)");
	auto index = std::make_shared<test_util::asset_ids_index>();
	index->hold("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0b2", "memory://t/moved_parent.font.desc");
	const test_util::asset_index_scope scope(*rs, index);
	const std::string reference = test_util::reference_text("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0b2", "memory://t/where_it_was.font.desc");
	const res::tag child = put("follows_guid.font.desc", R"({"__type":"font_desc","__version":1,"__parent":)" + reference + "}");
	const auto base = font(parent);
	const auto moved = font(child);
	BOOST_REQUIRE(base);
	BOOST_REQUIRE(moved);
	BOOST_TEST(moved->line_height() == 1.5f);
	BOOST_CHECK(std::ranges::equal(moved->file()->bytes(), base->file()->bytes()));
}

BOOST_AUTO_TEST_CASE(ADescThatInheritsItsSource_LoadsTheFileOfItsParent)
{
	const res::tag parent = simple("parent.font.desc");
	const res::tag child = put("title.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/parent.font.desc","line_height":1.2})");
	const auto base = font(parent);
	const auto title = font(child);
	BOOST_REQUIRE(base);
	BOOST_REQUIRE(title);
	BOOST_TEST(title->line_height() == 1.2f);
	BOOST_TEST(base->line_height() == 1.f);
	BOOST_TEST(title->metrics().glyphs.size() == base->metrics().glyphs.size());
	BOOST_TEST(title->metrics().glyph(title->metrics().glyph_of(U'A'))->advance == 639u);
	BOOST_CHECK(std::ranges::equal(title->file()->bytes(), base->file()->bytes()));
}

BOOST_AUTO_TEST_CASE(ADescThatInheritsItsSource_FollowsTheNewTtfOfItsParent)
{
	simple("parent_hot.font.desc");
	const res::tag child = put("child_hot.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/parent_hot.font.desc"})");
	const auto before = font(child);
	BOOST_REQUIRE(before);
	BOOST_TEST(before->metrics().glyph(before->metrics().glyph_of(U'A'))->advance == 639u);
	rs->store(ttf, bold);
	rs->signal_changed(ttf);
	pump();
	const auto after = font(child);
	BOOST_REQUIRE(after);
	BOOST_TEST(after->generation() > before->generation());
	BOOST_TEST(after->metrics().glyph(after->metrics().glyph_of(U'A'))->advance == 692u);
}

BOOST_AUTO_TEST_CASE(ADescThatNamesItsOwnSource_DoesNotUseTheFileOfItsParent)
{
	const res::tag other{ "memory://t/other.ttf" };
	rs->store(other, bold);
	simple("parent_own.font.desc");
	const res::tag child = put("child_own.font.desc", R"({"__type":"font_desc","__version":1,"__parent":"memory://t/parent_own.font.desc","source":"memory://t/other.ttf"})");
	const auto loaded = font(child);
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->metrics().glyph(loaded->metrics().glyph_of(U'A'))->advance == 692u);
}

BOOST_AUTO_TEST_CASE(ASourceWrittenAsAGuidAndAPath_LoadsTheFileThatHasTheGuid)
{
	auto index = std::make_shared<test_util::asset_ids_index>();
	index->hold("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a1", "memory://t/noto.ttf");
	const test_util::asset_index_scope scope(*rs, index);
	const std::string source = test_util::reference_text("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a1", "memory://t/noto.ttf");
	const res::tag tag = put("by_guid.font.desc", R"({"__type":"font_desc","__version":1,"source":)" + source + "}");
	const auto loaded = font(tag);
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->metrics().glyphs.size() == 3884u);
}

BOOST_AUTO_TEST_CASE(ASourceWhosePathIsStale_LoadsTheFileThatHasTheGuid)
{
	auto index = std::make_shared<test_util::asset_ids_index>();
	index->hold("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a1", "memory://t/noto.ttf");
	const test_util::asset_index_scope scope(*rs, index);
	const std::string source = test_util::reference_text("5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a1", "memory://t/where_it_was.ttf");
	const auto loaded = font(put("moved_ttf.font.desc", R"({"__type":"font_desc","__version":1,"source":)" + source + "}"));
	BOOST_REQUIRE(loaded);
	BOOST_CHECK(std::ranges::equal(loaded->file()->bytes(), regular));
}

// A file of the engine has two names in a pack; the cook writes one of them beside the guid, the pack answers the guid with the other.
BOOST_AUTO_TEST_CASE(AFontOfAPack_LoadsItsFile_UnderEitherNameOfIt)
{
	constexpr std::string_view ttf_guid = "5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a1";
	test_util::temp_dir dir("font_pack");
	res::pack_writer writer(dir.path() / "game.pak");
	const auto add = [&writer](const std::string& name, std::string_view guid, std::span<const std::byte> bytes) {
		res::pack_entry entry;
		entry.paths = { "engine://" + name, "res://" + name };
		entry.type = "file";
		entry.id = res::asset_id_from_text(guid);
		BOOST_REQUIRE_EQUAL(writer.add(entry, bytes), "");
	};
	const std::string desc = R"({"__type":"font_desc","__version":1,"source":)" + test_util::reference_text(ttf_guid, "res://fonts/noto.ttf") + "}";
	add("fonts/noto.font.desc", "5d0a3bde-91c6-4ec9-9e53-3e4f6fd0f0a2", std::as_bytes(std::span{ desc }));
	add("fonts/noto.ttf", ttf_guid, regular);
	BOOST_REQUIRE_EQUAL(writer.finish("0.2.0", R"({ "format_version": 2, "name": "Packed", "engine_version": "0.2.0" })"), "");
	const res::pack_open_result opened = res::pack_file::open(dir.path() / "game.pak");
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);

	res::resource_system packed(tasks, res::mount_table{});
	res::mount_pack(packed, opened.file);
	desc::desc_system packed_descs(packed);
	packed_descs.register_document<rnd::font_desc>("font_desc");
	packed.registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO, std::ref(packed), std::ref(packed_descs));
	fnt::register_font_support(packed, packed_descs);
	for (const char* name : { "engine://fonts/noto.font.desc", "res://fonts/noto.font.desc" }) {
		const auto handle = packed.require_sync<rnd::font_resource>(res::tag{ name });
		pump();
		BOOST_TEST_CONTEXT(name) {
			BOOST_REQUIRE(handle.is_ready());
			BOOST_REQUIRE(!handle.has_error());
			BOOST_CHECK(std::ranges::equal(handle.get()->file()->bytes(), regular));
		}
	}
	fnt::unregister_font_support(packed);
	packed.unregistrate_adapter(core::desc::desc_adapter_t::INFO);
	packed_descs.unregister_desc("font_desc");
}

BOOST_AUTO_TEST_CASE(AFontThatIsItsOwnFallback_FailsTheLoad_WithThePathOfTheEntry)
{
	const auto handle = require_loaded<rnd::font_resource>(simple("self.font.desc", R"("fallback":["memory://t/self.font.desc"])"));
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "schema", "/fallback/0"));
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

BOOST_AUTO_TEST_CASE(AFontFileOverTheLimit_IsALoadErrorThatSaysSo)
{
	const res::tag big{ "memory://t/big.ttf" };
	rs->store(big, std::vector<std::byte>(fnt::k_max_font_file_bytes + 1));
	const auto handle = require_loaded<rnd::font_resource>(put("big.font.desc", R"({"__type":"font_desc","__version":1,"source":"memory://t/big.ttf"})"));
	BOOST_REQUIRE(handle.has_error());
	BOOST_TEST(says(diagnostics_of(handle), "load", "/source"));
}

BOOST_AUTO_TEST_SUITE_END()
