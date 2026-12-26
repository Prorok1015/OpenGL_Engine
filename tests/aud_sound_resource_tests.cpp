#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/audio/aud_sound_resource.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// `*.sound.desc` and the files it names through the resource system (EPIC-75 section 6, #1971).

namespace {

std::vector<std::byte> fixture(std::string_view name)
{
	const auto path = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/audio" / name;
	std::ifstream file(path, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(file.good(), "no fixture " << path.string());
	const std::vector<char> text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	std::vector<std::byte> data(text.size());
	std::memcpy(data.data(), text.data(), text.size());
	return data;
}

struct sound_env : test_util::ram_res_env
{
	sound_env()
	{
		descs = std::make_unique<desc::desc_system>(*rs);
		aud::register_sound_descs(*descs);
		rs->registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO, std::ref(*rs), std::ref(*descs));
		aud::register_sound_support(*rs, *descs);
		rs->store(mono, fixture("tone_mono.ogg"));
		rs->store(stereo, fixture("tone_stereo.ogg"));
	}

	~sound_env()
	{
		aud::unregister_sound_support(*rs);
		rs->unregistrate_adapter(core::desc::desc_adapter_t::INFO);
		aud::unregister_sound_descs(*descs);
		descs.reset();
		rs.reset();
	}

	res::tag sound_at(std::string_view name, std::string_view fields)
	{
		return put(name, std::format(R"({{"__type":"sound_desc","__version":1{}{}}})", fields.empty() ? "" : ",", fields));
	}

	std::shared_ptr<const aud::sound_resource> sound(const res::tag& tag)
	{
		auto handle = require_loaded<aud::sound_resource>(tag);
		return handle.is_ready() && !handle.has_error() ? handle.get() : nullptr;
	}

	bool fails_at(const res::tag& tag, std::string_view kind, std::string_view path)
	{
		const auto handle = require_loaded<aud::sound_resource>(tag);
		if (!handle.has_error()) return false;
		res::diagnostics_collector collector;
		collector.collect(handle.get_control_block());
		return std::ranges::any_of(collector.items(), [&](const res::diagnostic& d) { return d.kind == kind && d.json_path == path; });
	}

	std::unique_ptr<desc::desc_system> descs;
	res::tag mono{ "memory://t/mono.ogg" };
	res::tag stereo{ "memory://t/stereo.ogg" };
};

}

BOOST_FIXTURE_TEST_SUITE(AudSoundResource, sound_env)

BOOST_AUTO_TEST_CASE(ASound_LoadsWithItsFilesAndSettings)
{
	const auto loaded = sound(sound_at("step.sound.desc", R"("clips":["memory://t/mono.ogg","memory://t/stereo.ogg"],
		"category":"music","volume":0.5,"pitch":2,"volume_jitter":0.25,"pitch_jitter":0.1,"loop":true,"load":"stream","max_instances":3)"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST_REQUIRE(loaded->clips().size() == 2u);
	BOOST_TEST(loaded->clips()[0]->info().frames == 24000u);
	BOOST_TEST(loaded->clips()[1]->info().channels == 2u);
	BOOST_TEST((loaded->settings().category == aud::category::music));
	BOOST_TEST((loaded->settings().load == aud::sound_load::stream));
	BOOST_TEST(loaded->settings().volume == 0.5f);
	BOOST_TEST(loaded->settings().pitch == 2.f);
	BOOST_TEST(loaded->settings().loop);
	BOOST_TEST(loaded->settings().max_instances == 3);

	const auto decoded = aud::decode_sound(loaded->clips()[0]->file(), std::size_t{ 1 } << 20);
	BOOST_REQUIRE(decoded.pcm);
	BOOST_TEST(decoded.pcm->frames() == 24000u);
}

BOOST_AUTO_TEST_CASE(ASoundOfOneFile_TakesTheDefaults)
{
	const auto loaded = sound(sound_at("plain.sound.desc", R"("clips":["memory://t/mono.ogg"])"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST((loaded->settings().category == aud::category::sfx));
	BOOST_TEST((loaded->settings().load == aud::sound_load::automatic));
	BOOST_TEST(loaded->settings().volume == 1.f);
	BOOST_TEST(!loaded->settings().loop);
}

BOOST_AUTO_TEST_CASE(TheLoadIsWrittenAsAuto)
{
	const auto loaded = sound(sound_at("auto.sound.desc", R"("clips":["memory://t/mono.ogg"],"load":"auto")"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST((loaded->settings().load == aud::sound_load::automatic));
}

// The editor draws a list of choices only for an enumeration the registry knows.
BOOST_AUTO_TEST_CASE(TheValuesOfItsEnumerations_AreInTheSchema)
{
	const desc::type_schema* schema = descs->find_schema("sound_desc");
	BOOST_REQUIRE(schema);
	const auto values_of = [&](std::string_view key) {
		std::vector<std::string> names;
		const auto field = std::ranges::find(schema->fields, key, &desc::field_schema::key);
		BOOST_REQUIRE((field != schema->fields.end()));
		const desc::enum_schema* values = descs->schemas().find_enum(field->ref_type);
		BOOST_REQUIRE(values);
		for (const desc::enum_item& item : values->items) names.push_back(item.name);
		return names;
	};
	BOOST_TEST((values_of("/category") == std::vector<std::string>{ "music", "sfx", "ui", "voice" }));
	BOOST_TEST((values_of("/load") == std::vector<std::string>{ "auto", "memory", "stream" }));
}

BOOST_AUTO_TEST_CASE(TwoSoundsOfOneFile_ShareIt)
{
	const auto first = sound(sound_at("first.sound.desc", R"("clips":["memory://t/mono.ogg"])"));
	const auto second = sound(sound_at("second.sound.desc", R"("clips":["memory://t/mono.ogg"],"volume":0.1)"));
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(second);
	BOOST_TEST((first->clips()[0] == second->clips()[0]));
}

BOOST_AUTO_TEST_CASE(AChildWithoutClips_TakesThoseOfItsParent)
{
	sound_at("parent.sound.desc", R"("clips":["memory://t/stereo.ogg"],"volume":0.5,"loop":true)");
	const auto child = sound(put("child.sound.desc",
		R"({"__type":"sound_desc","__version":1,"__parent":"memory://t/parent.sound.desc","volume":0.75})"));
	BOOST_REQUIRE(child);
	BOOST_TEST_REQUIRE(child->clips().size() == 1u);
	BOOST_TEST(child->clips()[0]->info().channels == 2u);
	BOOST_TEST(child->settings().volume == 0.75f);
	BOOST_TEST(child->settings().loop);
}

BOOST_AUTO_TEST_CASE(AChangedFile_LoadsTheSoundAgain)
{
	const res::tag tag = sound_at("again.sound.desc", R"("clips":["memory://t/mono.ogg"])");
	const auto before = sound(tag);
	BOOST_REQUIRE(before);
	rs->store(mono, fixture("tone_stereo.ogg"));
	rs->signal_changed(mono);
	pump();
	const auto after = sound(tag);
	BOOST_REQUIRE(after);
	BOOST_TEST(after->clips()[0]->info().channels == 2u);
	BOOST_TEST(before->clips()[0]->info().channels == 1u);
}

BOOST_AUTO_TEST_CASE(AMissingOrBrokenFile_FailsAtItsPlace_AndLoadsOnceItIsRight)
{
	const res::tag tag = sound_at("late.sound.desc", R"("clips":["memory://t/mono.ogg","memory://t/late.ogg"])");
	BOOST_TEST(fails_at(tag, "load", "/clips/1"));

	const res::tag late{ "memory://t/late.ogg" };
	rs->store(late, std::vector<std::byte>(500, std::byte{ 0x5A }));
	rs->signal_changed(late);
	pump();
	BOOST_TEST(fails_at(tag, "load", "/clips/1"));

	rs->store(late, fixture("tone_mono.ogg"));
	rs->signal_changed(late);
	pump();
	BOOST_TEST((sound(tag) != nullptr));
}

BOOST_AUTO_TEST_CASE(AWrongField_FailsWithItsPlace)
{
	struct refusal
	{
		const char* fields;
		const char* path;
	};
	const std::string clip = R"("clips":["memory://t/mono.ogg"],)";
	const refusal refusals[] = {
		{ R"("volume":5)", "/volume" },
		{ R"("volume":-1)", "/volume" },
		{ R"("pitch":0)", "/pitch" },
		{ R"("volume_jitter":2)", "/volume_jitter" },
		{ R"("pitch_jitter":0.9)", "/pitch_jitter" },
		{ R"("max_instances":0)", "/max_instances" },
		{ R"("max_instances":65)", "/max_instances" },
	};
	int number = 0;
	for (const refusal& wrong : refusals) {
		BOOST_TEST(fails_at(sound_at(std::format("wrong{}.sound.desc", ++number), clip + wrong.fields), "schema", wrong.path), wrong.fields);
	}
	BOOST_TEST(fails_at(sound_at("none.sound.desc", R"("volume":1)"), "schema", "/clips"));
	BOOST_TEST(fails_at(sound_at("empty.sound.desc", R"("clips":[])"), "schema", "/clips"));
	BOOST_TEST(fails_at(sound_at("blank.sound.desc", R"("clips":[""])"), "schema", "/clips/0"));

	std::string many = R"("clips":[)";
	for (std::size_t i = 0; i <= aud::k_max_sound_clips; ++i) many += std::format("{}\"memory://t/mono.ogg\"", i == 0 ? "" : ",");
	BOOST_TEST(fails_at(sound_at("many.sound.desc", many + "]"), "schema", "/clips"));
}

BOOST_AUTO_TEST_SUITE_END()
