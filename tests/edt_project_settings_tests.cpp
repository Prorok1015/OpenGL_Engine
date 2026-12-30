#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "test_temp_dir.hpp"
#include "settings/edt_manifest_patch.h"
#include "settings/edt_project_settings.h"
#include <snk/render/rnd_pipeline_desc.h>

#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace edt::project_settings;

namespace
{
	constexpr const char* k_own = "res://pipelines/own.pipeline.desc";

	std::string patched(std::string_view text, std::optional<std::string_view> value)
	{
		const edt::manifest_patch_result result = edt::set_manifest_string(text, "default_pipeline", value);
		BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);
		return result.text;
	}

	std::string manifest(std::string_view extra = {})
	{
		std::string out = "{\n\t\"format_version\": 1,\n\t\"name\": \"Game\",\n\t\"engine_version\": \"0.4.0\",\n\t\"mine\": [1, 2]";
		out += extra;
		return out + "\n}\n";
	}

	struct settings_fixture
	{
		test_util::temp_dir dir{ "edt_project_settings" };
		std::set<std::string> files{ std::string(k_linear_pipeline), k_own };
		std::vector<std::string> applied;
		std::string drawn;
		std::string started;
		bool forced = false;
		std::vector<std::optional<float>> blooms;
		bool bloom_forced = false;
		std::optional<std::string> blocker;

		ports make_ports()
		{
			return {
				.project_root = [this]() -> std::optional<fs::path> { return dir.path(); },
				.exists = [this](const std::string& tag) { return files.contains(tag); },
				.apply = [this](const std::string& tag) {
					applied.push_back(tag);
					drawn = tag;
				},
				.drawn = [this] { return drawn; },
				.forced = [this] { return forced; },
				.bloom_of = [](const std::string& tag) {
					return tag == k_linear_pipeline ? std::optional(bloom_range{ 0.f, 1.f, 0.125f }) : std::nullopt;
				},
				.draw_bloom = [this](std::optional<float> strength) { blooms.push_back(strength); },
				.drawn_bloom = [this] { return blooms.empty() ? std::nullopt : blooms.back(); },
				.bloom_forced = [this] { return bloom_forced; },
				.write_blocker = [this] { return blocker; },
				.apply_start_level = [this](const std::string& tag) { started = tag; },
				.start_level = [this] { return started; },
			};
		}

		void write(const std::string& text) const
		{
			dir.write("project.snkproj", text);
		}

		std::string read() const
		{
			std::ifstream in(dir.path() / "project.snkproj", std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(in), {});
		}
	};
}

BOOST_AUTO_TEST_SUITE(EdtManifestPatch)

BOOST_AUTO_TEST_CASE(AMemberIsAdded_AfterTheLastOne_AndTheRestIsKept)
{
	BOOST_TEST(patched(manifest(), k_own) == manifest(std::string(",\n\t\"default_pipeline\": \"") + k_own + "\""));
}

BOOST_AUTO_TEST_CASE(AValueIsReplaced_WhereItIs)
{
	const std::string before = "{ \"default_pipeline\" :  \"res://a.pipeline.desc\" , \"name\": \"x\" }";
	BOOST_TEST(patched(before, k_own) == std::string("{ \"default_pipeline\" :  \"") + k_own + "\" , \"name\": \"x\" }");
}

BOOST_AUTO_TEST_CASE(RemovingTheMember_GivesTheOriginalBack)
{
	BOOST_TEST(patched(patched(manifest(), k_own), std::nullopt) == manifest());
	BOOST_TEST(patched("{\"default_pipeline\": \"a\", \"name\": \"x\"}", std::nullopt) == "{\"name\": \"x\"}");
	BOOST_TEST(patched("{\n  \"default_pipeline\": \"a\"\n}", std::nullopt) == "{}");
}

BOOST_AUTO_TEST_CASE(LineEndsAndTheBom_AreKept)
{
	const std::string before = "\xEF\xBB\xBF{\r\n    \"name\": \"x\"\r\n}\r\n";
	BOOST_TEST(patched(before, "res://a") == "\xEF\xBB\xBF{\r\n    \"name\": \"x\",\r\n    \"default_pipeline\": \"res://a\"\r\n}\r\n");
}

BOOST_AUTO_TEST_CASE(AMemberOfANestedObject_IsLeftAlone)
{
	const std::string before = "{\"package\": {\"default_pipeline\": \"keep\", \"s\": \"}\\\"\"}, \"name\": \"x\"}";
	BOOST_TEST(patched(before, std::nullopt) == before);
	BOOST_TEST(patched(before, "res://a")
		== "{\"package\": {\"default_pipeline\": \"keep\", \"s\": \"}\\\"\"}, \"name\": \"x\", \"default_pipeline\": \"res://a\"}");
}

BOOST_AUTO_TEST_CASE(AMemberOfAnObject_IsWrittenInIt_AndTheObjectComesAndGoesWithIt)
{
	const auto version = [](std::string_view text, std::optional<std::string_view> value) {
		const edt::manifest_patch_result result = edt::set_manifest_string_in(text, "package", "version", value);
		BOOST_REQUIRE_MESSAGE(result.error.empty(), result.error);
		return result.text;
	};
	const std::string bare = "{\n    \"name\": \"x\"\n}\n";
	const std::string made = "{\n    \"name\": \"x\",\n    \"package\": {\"version\":\"1.2.0\"}\n}\n";
	BOOST_TEST(version(bare, "1.2.0") == made);
	BOOST_TEST(version(made, std::nullopt) == bare);
	BOOST_TEST(version(bare, std::nullopt) == bare);

	const std::string laid_out = "{ \"package\": { \"icon\": \"a.ico\" }, \"name\": \"x\" }";
	const std::string with = "{ \"package\": { \"icon\": \"a.ico\", \"version\": \"1.2.0\" }, \"name\": \"x\" }";
	BOOST_TEST(version(laid_out, "1.2.0") == with);
	BOOST_TEST(version(with, "1.3.0") == "{ \"package\": { \"icon\": \"a.ico\", \"version\": \"1.3.0\" }, \"name\": \"x\" }");
	BOOST_TEST(version(with, std::nullopt) == laid_out);

	BOOST_TEST(edt::set_manifest_string_in("{\"package\": 1}", "package", "version", "1.2.0").error != "");
	BOOST_TEST(edt::set_manifest_string_in("[]", "package", "version", "1.2.0").error != "");
}

BOOST_AUTO_TEST_CASE(AnEmptyObject_TakesTheFirstMember)
{
	BOOST_TEST(patched("{}", "res://a") == "{\n    \"default_pipeline\": \"res://a\"\n}");
}

BOOST_AUTO_TEST_CASE(OfADuplicatedKey_TheLastIsReplaced_AndAllAreRemoved)
{
	const std::string before = "{\"default_pipeline\": \"a\", \"name\": \"x\", \"default_pipeline\": \"b\"}";
	BOOST_TEST(patched(before, "c") == "{\"default_pipeline\": \"a\", \"name\": \"x\", \"default_pipeline\": \"c\"}");
	BOOST_TEST(patched(before, std::nullopt) == "{\"name\": \"x\"}");
}

BOOST_AUTO_TEST_CASE(ANumberIsWrittenAsAPersonWritesIt)
{
	const edt::manifest_patch_result added = edt::set_manifest_number("{\"name\": \"x\"}", "bloom", 0.3f);
	BOOST_TEST(added.text == "{\"name\": \"x\", \"bloom\": 0.3}");
	BOOST_TEST(edt::set_manifest_number(added.text, "bloom", 0.f).text == "{\"name\": \"x\", \"bloom\": 0}");
	BOOST_TEST(edt::set_manifest_number(added.text, "bloom", std::nullopt).text == "{\"name\": \"x\"}");
}

BOOST_AUTO_TEST_CASE(ATextThatIsNoObject_IsRefused)
{
	BOOST_TEST(!edt::set_manifest_string("[1]", "a", "b").error.empty());
	BOOST_TEST(!edt::set_manifest_string("{", "a", "b").error.empty());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(EdtProjectSettings, settings_fixture)

BOOST_AUTO_TEST_CASE(TheStartLevel_IsWrittenAndApplied_UnlessItIsBadOrTheFileChanged)
{
	files.insert("res://levels/menu.desc");
	write(manifest());
	model settings(make_ports());
	settings.open();

	BOOST_TEST(settings.set_start_level("res://levels/gone.desc") != "");
	BOOST_TEST(read() == manifest());
	BOOST_TEST(settings.set_start_level("res://levels/menu.desc") == "");
	BOOST_TEST(read() == manifest(",\n\t\"start_scene\": \"res://levels/menu.desc\""));
	BOOST_TEST(started == "res://levels/menu.desc");
	BOOST_TEST(settings.view().start_level == "res://levels/menu.desc");

	files.insert("res://levels/other.desc");
	write(manifest());
	BOOST_TEST(settings.set_start_level("res://levels/other.desc") != "");
	BOOST_TEST(read() == manifest());
}

BOOST_AUTO_TEST_CASE(TheVersionOfTheGame_IsWritten_AndTakenOut_AndAWrongOneIsNot)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST(settings.view().game_version == "");

	BOOST_TEST(settings.set_game_version("1.2") != "");
	BOOST_TEST(read() == manifest());
	BOOST_TEST(settings.set_game_version("1.2.0") == "");
	BOOST_TEST(read() == manifest(",\n\t\"package\": {\"version\":\"1.2.0\"}"));
	BOOST_TEST(settings.view().game_version == "1.2.0");
	settings.reload();
	BOOST_TEST(settings.view().game_version == "1.2.0");
	BOOST_TEST(settings.set_game_version("") == "");
	BOOST_TEST(read() == manifest());

	write(manifest(", \"package\": { \"version\": \"one\" }"));
	settings.follow_disk();
	BOOST_TEST(settings.view().game_version == "");
	BOOST_TEST(settings.view().game_version_wrong);
	BOOST_TEST(settings.set_game_version("2.0.0") == "");
	BOOST_TEST(!settings.view().game_version_wrong);
	BOOST_TEST(read() == manifest(", \"package\": { \"version\": \"2.0.0\" }"));
}

BOOST_AUTO_TEST_CASE(AChoiceIsWrittenAndApplied_AndRevertPutsTheFirstOneBack)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST((settings.view().choice == lighting::classic));
	BOOST_TEST(!settings.can_revert());

	BOOST_TEST(settings.choose(lighting::linear) == "");
	BOOST_TEST((settings.view().choice == lighting::linear));
	BOOST_TEST(read() == manifest(std::string(",\n\t\"default_pipeline\": \"") + std::string(k_linear_pipeline) + "\""));
	BOOST_TEST(settings.can_revert());

	BOOST_TEST(settings.revert() == "");
	BOOST_TEST(read() == manifest());
	BOOST_TEST((applied == std::vector<std::string>{ std::string(k_linear_pipeline), "" }));
}

BOOST_AUTO_TEST_CASE(WithoutTheLinearPipeline_LinearIsNotOffered)
{
	files.erase(std::string(k_linear_pipeline));
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST(!settings.view().linear_available);
	BOOST_TEST(settings.choose(lighting::linear) != "");
	BOOST_TEST(read() == manifest());
}

// #2042: the pipeline the window names is one the engine ships.
BOOST_AUTO_TEST_CASE(WithTheEnginesFiles_LinearIsOfferedAndTaken)
{
	test_util::null_engine_fixture engine;
	auto& resources = engine.storage.require<res::resource_system>();
	write(manifest());
	ports to = make_ports();
	to.exists = [&resources](const std::string& tag) { return resources.exists(res::tag{ tag }); };
	model settings(std::move(to));
	settings.open();
	BOOST_TEST(settings.view().linear_available);
	BOOST_TEST(settings.choose(lighting::linear) == "");
	BOOST_TEST((settings.view().choice == lighting::linear));
	const auto pipeline = resources.require_sync<rnd::pipeline_desc>(res::tag{ applied.at(0) }).get_sync();
	BOOST_REQUIRE(pipeline);
	BOOST_TEST((pipeline->color == rnd::pipeline_color::linear));
}

BOOST_AUTO_TEST_CASE(APipelineThatIsGone_IsShownAsCustomAndMissing_AndStays)
{
	const std::string before = manifest(",\n\t\"default_pipeline\": \"res://gone.pipeline.desc\"");
	write(before);
	model settings(make_ports());
	settings.open();
	BOOST_TEST((settings.view().choice == lighting::custom));
	BOOST_TEST(settings.view().missing);
	BOOST_TEST(settings.view().pipeline == "res://gone.pipeline.desc");
	BOOST_TEST(read() == before);
}

BOOST_AUTO_TEST_CASE(TheEnginesDefaultPipeline_IsClassic)
{
	write(manifest(std::string(",\n\t\"default_pipeline\": \"") + std::string(k_engine_pipeline) + "\""));
	model settings(make_ports());
	settings.open();
	BOOST_TEST((settings.view().choice == lighting::classic));
}

BOOST_AUTO_TEST_CASE(AFileChangedOnDisk_IsReadAgainAndNotWrittenOver)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	const std::string outside = manifest(",\n\t\"start_scene\": \"res://a.level.desc\"");
	write(outside);

	BOOST_TEST(settings.choose(lighting::linear) != "");
	BOOST_TEST(read() == outside);
	BOOST_TEST(applied.empty());

	BOOST_TEST(settings.choose(lighting::linear) == "");
	BOOST_TEST(read().find("start_scene") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AChoiceMadeOutside_IsDrawn_UnlessTheLaunchParameterWins)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST(applied.empty());

	write(manifest(std::string(",\n\t\"default_pipeline\": \"") + k_own + "\""));
	settings.follow_disk();
	settings.follow_disk();
	BOOST_TEST((applied == std::vector<std::string>{ k_own }));

	forced = true;
	write(manifest());
	settings.follow_disk();
	BOOST_TEST((applied == std::vector<std::string>{ k_own }));
}

BOOST_AUTO_TEST_CASE(NothingIsWritten_ForABadPath_ALaunchParameter_OrABlockedProject)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST(settings.choose(lighting::custom, "engine://pipelines/x.pipeline.desc") != "");
	BOOST_TEST(settings.choose(lighting::custom, "res://nowhere.pipeline.desc") != "");

	blocker = "migrating";
	BOOST_TEST(settings.choose(lighting::custom, k_own) == "migrating");
	blocker.reset();

	forced = true;
	BOOST_TEST(settings.choose(lighting::custom, k_own) != "");
	BOOST_TEST(read() == manifest());
	BOOST_TEST(applied.empty());
}

// #2045: dragging draws, letting go writes.
BOOST_AUTO_TEST_CASE(TheBloom_IsPreviewedWithoutWriting_ThenWritten_AndReverted)
{
	const std::string linear = manifest(std::string(",\n\t\"default_pipeline\": \"") + std::string(k_linear_pipeline) + "\"");
	write(linear);
	drawn = std::string(k_linear_pipeline);
	model settings(make_ports());
	settings.open();
	BOOST_REQUIRE(settings.view().takes_bloom.has_value());
	BOOST_TEST(!settings.view().bloom.has_value());

	settings.preview_bloom(0.5f);
	BOOST_TEST(read() == linear);
	BOOST_TEST(!settings.can_revert());
	BOOST_TEST(settings.set_bloom(0.5f) == "");
	BOOST_TEST(read().find("\"bloom\": 0.5") != std::string::npos);
	BOOST_TEST((blooms.back() == std::optional<float>(0.5f)));
	BOOST_TEST(applied.empty(), "the pipeline is the same");
	BOOST_TEST(settings.can_revert());
	BOOST_TEST(settings.revert() == "");
	BOOST_TEST(read() == linear);
	BOOST_TEST(!blooms.back().has_value());
}

BOOST_AUTO_TEST_CASE(ABloomAPersonWrote_StaysAsItIs_WhenTheLightingChanges)
{
	for (const char* written : { "0.50", "\"much\"" }) {
		BOOST_TEST_CONTEXT(written) {
			const std::string bloom = std::string(",\n\t\"bloom\": ") + written;
			write(manifest(bloom));
			model settings(make_ports());
			settings.open();
			BOOST_TEST(settings.choose(lighting::linear) == "");
			BOOST_TEST(read() == manifest(bloom + ",\n\t\"default_pipeline\": \"" + std::string(k_linear_pipeline) + "\""));
			BOOST_TEST(settings.revert() == "");
			BOOST_TEST(read() == manifest(bloom));
		}
	}
}

BOOST_AUTO_TEST_CASE(TheBloom_IsSetAndReverted_UnderAPipelineOfTheLaunch)
{
	write(manifest(std::string(",\n\t\"default_pipeline\": \"") + std::string(k_linear_pipeline) + "\""));
	drawn = std::string(k_linear_pipeline);
	forced = true;
	model settings(make_ports());
	settings.open();
	BOOST_TEST(settings.set_bloom(0.5f) == "");
	BOOST_TEST(settings.can_revert());
	BOOST_TEST(settings.revert() == "");
	BOOST_TEST(applied.empty());
}

BOOST_AUTO_TEST_CASE(TheBloom_IsNotWritten_OutsideItsRange_WithoutAPipelineThatHasIt_OrOverALaunchParameter)
{
	write(manifest());
	model settings(make_ports());
	settings.open();
	BOOST_TEST(settings.set_bloom(0.5f) != "");
	BOOST_TEST(settings.choose(lighting::linear) == "");
	const std::string linear = read();
	BOOST_TEST(settings.set_bloom(2.f) != "");
	bloom_forced = true;
	BOOST_TEST(settings.set_bloom(0.5f) != "");
	bloom_forced = false;
	blocker = "migrating";
	settings.preview_bloom(0.5f);
	BOOST_TEST(settings.set_bloom(0.5f) == "migrating");
	BOOST_TEST(!blooms.back().has_value(), "the preview is taken back");
	BOOST_TEST(read() == linear);
}

BOOST_AUTO_TEST_CASE(ABrokenManifest_SaysWhy_AndIsNotTouched)
{
	write("{ \"name\": ");
	model settings(make_ports());
	settings.open();
	BOOST_TEST(!settings.view().error.empty());
	BOOST_TEST(settings.choose(lighting::classic) != "");
	BOOST_TEST(read() == "{ \"name\": ");
}

BOOST_AUTO_TEST_SUITE_END()
