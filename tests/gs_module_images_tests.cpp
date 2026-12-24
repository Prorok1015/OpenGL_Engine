#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/image/img_image.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/scn_scene_layer.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// #1825: the pictures a game module registers through gs::module_context, their tags and what they end with.
namespace {

gs::module_context* g_context = nullptr;

class picture_module final : public gs::game_module {
public:
	std::string_view name() const override { return "picture_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override { g_context = &data.require<gs::module_context>(); }
	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override { g_context = nullptr; }
};

std::vector<std::byte> png(int width, int height)
{
	const std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, std::uint8_t{ 200 });
	std::vector<std::byte> file;
	img::image::write_to_memory(img::image_type::png, rgba.data(), width, height, 4, file);
	return file;
}

struct module_images_fixture : test_util::null_engine_fixture
{
	module_images_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
		, contexts(storage.require<scn::context_manager>())
	{
		if (!storage.has_value<ds::task_system>()) {
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}
		storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(contexts, &tasks);
		loader.load(std::make_unique<picture_module>(), storage);
		BOOST_REQUIRE(g_context);
	}

	~module_images_fixture() { loader.shutdown_all_services(storage); }

	scn::context_set& play() { return contexts.create_set("play", contexts.game_layer(), { .hot_reload = false }); }

	static res::tag add(std::string_view name) { return g_context->register_pixels(name, pixel, { 1, 1 }); }

	std::uint32_t width_of(const res::tag& image) const { return textures.info(textures.id_of(image)).data.extent.width; }

	static inline const std::vector<std::uint8_t> pixel{ 1, 2, 3, 255 };
	rnd::texture_manager& textures;
	scn::context_manager& contexts;
	app::modules::module_loader loader;
};

}

BOOST_FIXTURE_TEST_SUITE(GsModuleImagesTests, module_images_fixture)

BOOST_AUTO_TEST_CASE(AnImageRegisteredByASetsCode_GoesWithTheSet)
{
	scn::context_set& set = play();
	res::tag in_play;
	{
		const scn::context_set::current_scope running(set);
		in_play = add("cards/3.png");
	}
	const res::tag of_module = add("cards/3.png");
	BOOST_TEST(in_play.view() == "memory://runtime/picture_game/play/cards/3.png");
	BOOST_TEST(of_module.view() == "memory://runtime/picture_game/%module/cards/3.png");
	BOOST_TEST(g_context->image_ready(in_play));

	contexts.destroy_set("play");
	BOOST_TEST(!g_context->image_ready(in_play));
	BOOST_TEST(textures.has_failed(textures.id_of(in_play)));
	BOOST_TEST(!g_context->release_image(in_play));
	BOOST_TEST(g_context->image_ready(of_module));

	const scn::context_set::current_scope running(play());
	BOOST_TEST(add("cards/3.png") == in_play);
	BOOST_TEST(g_context->image_ready(in_play));
}

BOOST_AUTO_TEST_CASE(AnImageOfALevel_GoesWhenTheLevelIsSwitched_AfterItsWorlds)
{
	const res::tag next{ res::tag::memory, "pictures/next.desc" };
	const std::string text = R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n0","systems":[]}]})";
	const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(next, std::vector<std::byte>(bytes, bytes + text.size())));

	scn::context_set& level = contexts.level_set();
	auto& world = contexts.create_context(level.name(), "old", scn::context_kind::level);
	res::tag image;
	{
		const scn::context_set::current_scope running(level);
		image = add("card");
	}
	const res::tag lasting = add("card");
	bool shown_to_the_end = false;
	world.state().ctx().emplace<std::shared_ptr<void>>(nullptr, [&](void*) { shown_to_the_end = g_context->image_ready(image); });

	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_REQUIRE(scn::request_level(world.state(), next));
	for (int i = 0; i < 4 && !level.has("n0"); ++i) BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_REQUIRE(level.has("n0"));
	BOOST_TEST(shown_to_the_end);
	BOOST_TEST(!g_context->image_ready(image));
	BOOST_TEST(g_context->image_ready(lasting));

	{
		const scn::context_set::current_scope running(level);
		BOOST_TEST(add("card") == image);
	}
	// Once frames run, a picture is uploaded in the next one.
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST(g_context->image_ready(image));
}

BOOST_AUTO_TEST_CASE(AnImageFromAContinuationOfASetsTask_BelongsToThatSet)
{
	res::tag made;
	{
		const scn::context_set::current_scope running(play());
		g_context->run(ds::lane::compute, ds::task_desc{ .name = "game.generate" }, [](ds::task_context&) {})
			.then_main([&made](ds::task_result<void>&) { made = add("generated"); });
	}
	test_util::pump(tasks);
	BOOST_TEST(made.view() == "memory://runtime/picture_game/play/generated");
	BOOST_TEST(g_context->image_ready(made));

	contexts.destroy_set("play");
	BOOST_TEST(!g_context->image_ready(made));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
}

BOOST_AUTO_TEST_CASE(AGeneratorThatFinishedItsWorkBeforeStop_ShowsNothingAfterIt)
{
	bool worked = false;
	bool delivered = false;
	{
		const scn::context_set::current_scope running(play());
		g_context->run(ds::lane::compute, ds::task_desc{ .name = "game.generate" }, [&worked](ds::task_context&) { worked = true; })
			.then_main([&delivered](ds::task_result<void>&) {
				delivered = true;
				add("late");
			});
	}
	while (tasks.run_one(ds::lane::compute)) {}
	BOOST_REQUIRE(worked);
	contexts.destroy_set("play");
	test_util::pump(tasks);
	BOOST_TEST(!delivered);
	BOOST_TEST(!textures.id_of(res::tag{ "memory://runtime/picture_game/play/late" }).is_valid());
	BOOST_TEST(!textures.id_of(res::tag{ "memory://runtime/picture_game/%module/late" }).is_valid());
}

BOOST_AUTO_TEST_CASE(StopDuringADecode_DropsItsResult)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	res::tag image;
	{
		const scn::context_set::current_scope running(play());
		image = g_context->register_image("decoding.png", png(2, 2));
	}
	BOOST_REQUIRE(image.is_valid());
	BOOST_TEST(!g_context->image_ready(image));
	BOOST_TEST(!g_context->image_failed(image));
	contexts.destroy_set("play");
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(!textures.is_ready(textures.id_of(image)));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
}

// The order of two decodes in flight is the texture manager's: RndRuntimeImageTests, TheLastRegistrationWins_OverADecodeInFlight.
BOOST_AUTO_TEST_CASE(TheSameNameAgain_WhileTheFirstDecodes_ShowsTheLast)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const res::tag first = g_context->register_image("race.png", png(2, 2));
	const res::tag second = g_context->register_image("race.png", png(5, 5));
	BOOST_TEST(first == second);
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(g_context->image_ready(second));
	BOOST_TEST(width_of(second) == 5u);
}

BOOST_AUTO_TEST_CASE(ABadName_GivesNoTag)
{
	const std::string control{ "a\nb" };
	for (const std::string_view name : { std::string_view{}, std::string_view{ "../x" }, std::string_view{ "a/../../x" }, std::string_view{ "a//b" },
			std::string_view{ "/a" }, std::string_view{ "a/" }, std::string_view{ "a\\..\\b" }, std::string_view{ "res://a" },
			std::string_view{ "a.png?max=64" }, std::string_view{ control } }) {
		BOOST_TEST_INFO("name: " << name);
		BOOST_TEST(!add(name).is_valid());
	}
	BOOST_TEST(!add(std::string(2000, 'a')).is_valid());
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
}

BOOST_AUTO_TEST_CASE(AThreadOfTheModule_IsRefusedByEveryCall)
{
	const res::tag image = add("mine");
	res::tag pixels_from_thread;
	res::tag file_from_thread;
	bool released = true;
	bool ready = true;
	bool failed = true;
	const std::vector<std::byte> file = png(1, 1);
	std::thread([&] {
		pixels_from_thread = add("theirs");
		file_from_thread = g_context->register_image("theirs", file);
		released = g_context->release_image(image);
		ready = g_context->image_ready(image);
		failed = g_context->image_failed(image);
	}).join();
	BOOST_TEST(!pixels_from_thread.is_valid());
	BOOST_TEST(!file_from_thread.is_valid());
	BOOST_TEST(!released);
	BOOST_TEST(!ready);
	BOOST_TEST(!failed);
	BOOST_TEST(g_context->image_ready(image));
}

BOOST_AUTO_TEST_CASE(OneNameTooMany_IsRefused_ARegisteredOneIsNot)
{
	res::tag first;
	for (int i = 0; i < 4096; ++i) {
		const res::tag image = add("n" + std::to_string(i));
		BOOST_REQUIRE(image.is_valid());
		if (i == 0) first = image;
	}
	BOOST_TEST(!add("one more").is_valid());
	BOOST_TEST(add("n0") == first);
	BOOST_TEST(g_context->release_image(first));
	BOOST_TEST(add("one more").is_valid());
}

BOOST_AUTO_TEST_CASE(BytesThatDoNotDecode_FailTheImage_AndGoodOnesBringItBack)
{
	BOOST_TEST(!g_context->register_image("answer", {}).is_valid());
	const std::vector<std::byte> junk(16, std::byte{ 7 });
	const res::tag image = g_context->register_image("answer", junk);
	BOOST_REQUIRE(image.is_valid());
	BOOST_TEST(g_context->image_failed(image));
	BOOST_TEST(!g_context->image_ready(image));

	BOOST_TEST(g_context->register_image("answer", png(2, 2)) == image);
	BOOST_TEST(!g_context->image_failed(image));
	BOOST_TEST(g_context->image_ready(image));

	BOOST_TEST(g_context->release_image(image));
	BOOST_TEST(!g_context->image_ready(image));
	BOOST_TEST(!g_context->release_image(image));
}

BOOST_AUTO_TEST_CASE(ABadFileOverAPicture_FailsAndKeepsThePicture_UntilAGoodOne)
{
	const res::tag image = g_context->register_image("answer", png(2, 2));
	BOOST_TEST(g_context->image_ready(image));
	BOOST_TEST(!g_context->image_failed(image));

	const std::vector<std::byte> junk(16, std::byte{ 7 });
	BOOST_TEST(g_context->register_image("answer", junk) == image);
	BOOST_TEST(g_context->image_ready(image));
	BOOST_TEST(g_context->image_failed(image));
	BOOST_TEST(width_of(image) == 2u);

	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	BOOST_TEST(g_context->register_image("answer", png(5, 5)) == image);
	BOOST_TEST(!g_context->image_failed(image));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(g_context->image_ready(image));
	BOOST_TEST(!g_context->image_failed(image));
	BOOST_TEST(width_of(image) == 5u);
}

BOOST_AUTO_TEST_CASE(AnImageOfNobodyOrOfTheEngine_IsNotTheModules)
{
	const res::tag engines{ "memory://runtime/engine/one" };
	BOOST_REQUIRE(textures.register_pixels(engines, pixel, { 1, 1 }).is_valid());
	BOOST_TEST(!g_context->image_ready(engines));
	BOOST_TEST(!g_context->image_failed(engines));
	BOOST_TEST(!g_context->release_image(engines));
	BOOST_TEST(textures.is_ready(textures.id_of(engines)));
}

BOOST_AUTO_TEST_CASE(TheUnloadOfTheModule_ReleasesTheImagesOfItsSetsToo)
{
	res::tag in_play;
	{
		const scn::context_set::current_scope running(play());
		in_play = add("a");
	}
	const res::tag of_module = add("b");
	loader.unload("picture_game", storage);
	BOOST_TEST(!textures.is_ready(textures.id_of(in_play)));
	BOOST_TEST(!textures.is_ready(textures.id_of(of_module)));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
}

BOOST_AUTO_TEST_CASE(TheFoldersOfTwoSets_NeverMeet)
{
	std::vector<res::tag> tags;
	for (const std::string_view name : { "preview:a/b", "preview:a%2fb", "preview:a?b", "%module" }) {
		const scn::context_set::current_scope running(contexts.create_set(name, contexts.game_layer(), { .hot_reload = false }));
		tags.push_back(add("x"));
		BOOST_TEST(tags.back().is_valid());
	}
	tags.push_back(add("x"));
	for (std::size_t i = 0; i < tags.size(); ++i) {
		for (std::size_t j = i + 1; j < tags.size(); ++j) BOOST_TEST(tags[i] != tags[j]);
	}
}

BOOST_AUTO_TEST_SUITE_END()
