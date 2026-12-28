#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "sky_scene.hpp"
#include <snk/render/rnd_color_space.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/rnd_light_data.hpp>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_sky_light.h>
#include <snk/scene/level/scn_view_problems.h>

#include <glm/gtc/color_space.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <memory_resource>
#include <string>
#include <utility>
#include <vector>

// The light a sky gives (#2043): the colours made of its faces, and which packets get them. The picture is in the GL tests.

namespace {

using test_util::sky_color;

struct drawn_face
{
	drawn_face(int side, int channels, const sky_color& color) : side(side), channels(channels)
	{
		pixels.reserve(static_cast<std::size_t>(side) * side * channels);
		for (int i = 0; i < side * side; ++i) {
			for (int channel = 0; channel < channels; ++channel) pixels.push_back(channel < 3 ? color[static_cast<std::size_t>(channel)] : 7);
		}
	}

	std::vector<unsigned char> pixels;
	int side;
	int channels;
};

rnd::sky_light light_of(const test_util::sky_colors& colors, int side, int channels = 3)
{
	std::vector<drawn_face> drawn;
	std::array<rnd::sky_face, 6> faces;
	drawn.reserve(faces.size());
	for (std::size_t i = 0; i < faces.size(); ++i) {
		drawn.emplace_back(side, channels, colors[i]);
		faces[i] = { drawn.back().pixels.data(), side, channels };
	}
	return rnd::sky_light_of(faces);
}

glm::vec3 screen(const sky_color& color)
{
	return glm::vec3{ color[0], color[1], color[2] } / 255.f;
}

void check_color(const glm::vec3& found, const glm::vec3& expected)
{
	const glm::vec3 off = glm::abs(found - expected);
	BOOST_TEST(std::max({ off.x, off.y, off.z }) < 0.004f, found.x << ' ' << found.y << ' ' << found.z << ", expected " << expected.x << ' '
		<< expected.y << ' ' << expected.z);
}

struct cubemap_point
{
	std::size_t face;
	glm::vec2 st;
};

// Where the GL specification reads a cubemap for a direction (table 8.19 of 4.5); s and t from -1 to 1.
cubemap_point read_at(const glm::vec3& way)
{
	const glm::vec3 size = glm::abs(way);
	if (size.x >= size.y && size.x >= size.z) return { way.x > 0.f ? 0u : 1u, glm::vec2{ way.x > 0.f ? -way.z : way.z, -way.y } / size.x };
	if (size.y >= size.z) return { way.y > 0.f ? 2u : 3u, glm::vec2{ way.x, way.y > 0.f ? way.z : -way.z } / size.y };
	return { way.z > 0.f ? 4u : 5u, glm::vec2{ way.z > 0.f ? way.x : -way.x, -way.y } / size.z };
}

constexpr unsigned char k_dark = 30;
constexpr unsigned char k_bright = 230;

// The light of a sky that is dark but for the half of `face` where s (axis 0) or t (axis 1) is below 0, summed over directions.
std::array<glm::vec3, 6> summed_light(std::size_t face, int axis)
{
	constexpr int k_directions = 50000;
	const float dark = rnd::linear_of(glm::vec3{ k_dark / 255.f }).x;
	const float bright = rnd::linear_of(glm::vec3{ k_bright / 255.f }).x;
	std::array<double, 6> sums{};
	std::array<double, 6> weights{};
	for (int i = 0; i < k_directions; ++i) {
		const float z = 1.f - (2.f * static_cast<float>(i) + 1.f) / k_directions;
		const float turn = static_cast<float>(std::fmod(i * 2.399963229728653, 6.283185307179586));
		const float around = std::sqrt(1.f - z * z);
		const glm::vec3 seen_at{ around * std::cos(turn), around * std::sin(turn), z };
		const cubemap_point read = read_at(-seen_at);
		const float light = read.face == face && read.st[axis] < 0.f ? bright : dark;
		for (std::size_t side = 0; side < 6; ++side) {
			const float along = seen_at[static_cast<glm::length_t>(side / 2)] * (side % 2 == 0 ? 1.f : -1.f);
			if (along <= 0.f) continue;
			sums[side] += static_cast<double>(light) * along;
			weights[side] += along;
		}
	}
	std::array<glm::vec3, 6> out;
	for (std::size_t side = 0; side < 6; ++side) out[side] = glm::convertLinearToSRGB(glm::vec3{ static_cast<float>(sums[side] / weights[side]) });
	return out;
}

constexpr test_util::sky_colors k_six{ { { 200, 40, 40 }, { 40, 200, 40 }, { 40, 40, 200 }, { 200, 200, 40 }, { 40, 200, 200 }, { 200, 40, 200 } } };

struct sky_scene_fixture : test_util::pipeline_call_fixture
{
	struct light_reader final : rnd::extractor_interface
	{
		struct sky_of_packet
		{
			std::array<glm::vec3, 6> sky{};
			float sky_ambient = 0.f;
		};
		std::map<int, sky_of_packet> by_layer;

		void extract(rnd::frame_context& context) override
		{
			by_layer.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				by_layer[packet.camera.render_priority] = { packet.lights.sky, packet.lights.sky_ambient };
			}
		}
	};

	sky_scene_fixture() { storage.require<rnd::frame_assembler>().add_extractor(reader); }

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	scn::world_context& add_view(std::string_view name, int layer)
	{
		scn::world_context& world = add_world(name);
		add_camera(world, layer, { 0, 0, 64, 64 });
		return world;
	}

	entt::entity add_sky(scn::world_context& world, std::string_view name, const test_util::sky_colors& colors, float ambient)
	{
		const res::tag material = test_util::store_sky(resources(), name, colors);
		BOOST_REQUIRE(material.is_valid());
		return test_util::add_sky(world, resources(), material, ambient);
	}

	void settle()
	{
		constexpr int frames = 8;
		BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
	}

	std::shared_ptr<light_reader> reader = std::make_shared<light_reader>();
};

std::size_t dark_sky_rows(const scn::world_context& world)
{
	const auto* problems = world.state().ctx().find<scn::view_problems>();
	if (!problems) return 0;
	return static_cast<std::size_t>(std::ranges::count_if(problems->rows, [](const std::string& row) {
		return row.find("its ambient gives no light") != std::string::npos;
	}));
}

}

BOOST_AUTO_TEST_SUITE(RndSkyLightTests)

BOOST_AUTO_TEST_CASE(ASkyOfOneColour_LightsEverySideWithIt)
{
	const sky_color color{ 102, 153, 204 };
	for (const int channels : { 3, 4 }) {
		for (const glm::vec3& side : light_of(test_util::sky_of(color), 5, channels).colors) check_color(side, screen(color));
	}
	for (const glm::vec3& side : light_of(test_util::sky_of(color), 5, 1).colors) check_color(side, glm::vec3{ 0.4f });
}

// One looks at the opposite of where the cubemap is read, so what is over the head is the face "top", the -Y one of the cubemap. A
// face right before a surface gives 0.554 of its light, each of the four beside it 0.111 (the form factors of a cube).
BOOST_AUTO_TEST_CASE(EverySide_IsLitMostByWhatOneSeesThere)
{
	constexpr std::array<std::size_t, 6> k_seen_face{ 1, 0, 3, 2, 5, 4 };
	const rnd::sky_light light = light_of(k_six, 64);
	for (std::size_t side = 0; side < 6; ++side) {
		BOOST_TEST_CONTEXT("side " << side) {
			const std::size_t before = k_seen_face[side];
			glm::vec3 expected = rnd::linear_of(screen(k_six[before])) * 0.5541f;
			for (std::size_t face = 0; face < 6; ++face) {
				if (face / 2 != before / 2) expected += rnd::linear_of(screen(k_six[face])) * 0.1115f;
			}
			check_color(light.colors[side], glm::convertLinearToSRGB(expected));
		}
	}
}

BOOST_AUTO_TEST_CASE(AHalfOfAFace_LightsTheSidesOnItsOwnSide)
{
	for (std::size_t lit = 0; lit < 6; ++lit) {
		for (const int axis : { 0, 1 }) {
			const std::array<glm::vec3, 6> expected = summed_light(lit, axis);
			for (const int size : { 2, 64, 300 }) {
				const std::size_t row = static_cast<std::size_t>(size);
				const std::vector<unsigned char> dark(row * row, k_dark);
				std::vector<unsigned char> half = dark;
				for (std::size_t y = 0; y < row; ++y) {
					for (std::size_t x = 0; x < row; ++x) {
						if ((axis == 0 ? x : y) < row / 2) half[y * row + x] = k_bright;
					}
				}
				std::array<rnd::sky_face, 6> faces;
				for (std::size_t face = 0; face < faces.size(); ++face) faces[face] = { face == lit ? half.data() : dark.data(), size, 1 };
				const rnd::sky_light light = rnd::sky_light_of(faces);
				for (std::size_t side = 0; side < 6; ++side) {
					BOOST_TEST_CONTEXT("face " << lit << ", axis " << axis << ", size " << size << ", side " << side) {
						check_color(light.colors[side], expected[side]);
					}
				}
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(TheSizeOfTheFaces_DoesNotChangeTheLight)
{
	constexpr std::array<unsigned char, 6> k_greys{ 20, 60, 100, 140, 180, 220 };
	std::array<std::vector<unsigned char>, 6> drawn;
	std::array<rnd::sky_face, 6> faces;
	test_util::sky_colors colors{};
	for (std::size_t i = 0; i < faces.size(); ++i) {
		colors[i].fill(k_greys[i]);
		drawn[i].assign(std::size_t{ 2048 } * 2048, k_greys[i]);
		faces[i] = { drawn[i].data(), 2048, 1 };
	}
	const rnd::sky_light small = light_of(colors, 1);
	const auto start = std::chrono::steady_clock::now();
	const rnd::sky_light large = rnd::sky_light_of(faces);
	const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
	BOOST_TEST_MESSAGE("the light of six faces of 2048x2048 took " << took.count() << " ms");
	for (std::size_t side = 0; side < 6; ++side) check_color(large.colors[side], small.colors[side]);
}

BOOST_AUTO_TEST_CASE(TheStrength_IsApartFromTheColour)
{
	rnd::scene_lights_t lights;
	lights.sky.fill(glm::vec3{ 0.5f });
	BOOST_TEST(lights.to_gpu_params().sky[3].x == 0.f);
	lights.sky_ambient = 2.f;
	BOOST_TEST(lights.to_gpu_params().sky[3].x == 1.f);
	BOOST_TEST(lights.to_gpu_params(true).sky[3].x == rnd::linear_of(glm::vec3{ 0.5f }).x * 2.f);
}

BOOST_FIXTURE_TEST_CASE(EveryWorld_IsLitByItsOwnSky, sky_scene_fixture)
{
	const sky_color red{ 200, 0, 0 };
	const sky_color blue{ 0, 0, 200 };
	add_sky(add_view("red", 1), "red", test_util::sky_of(red), 0.5f);
	add_sky(add_view("blue", 2), "blue", test_util::sky_of(blue), 1.f);
	add_view("none", 3);
	scn::world_context& off = add_view("off", 4);
	const entt::entity unlit = add_sky(off, "off", test_util::sky_of(red), 0.f);
	settle();

	const auto check = [this](int layer, const glm::vec3& color, float ambient) {
		BOOST_TEST_CONTEXT("layer " << layer) {
			BOOST_REQUIRE(reader->by_layer.contains(layer));
			BOOST_TEST(reader->by_layer.at(layer).sky_ambient == ambient);
			for (const glm::vec3& side : reader->by_layer.at(layer).sky) check_color(side, color);
		}
	};
	check(1, screen(red), 0.5f);
	check(2, screen(blue), 1.f);
	check(3, glm::vec3{ 0.f }, 0.f);
	check(4, glm::vec3{ 0.f }, 0.f);

	off.state().patch<scn::sky_component>(unlit, [](scn::sky_component& sky) { sky.ambient = 0.25f; });
	settle();
	check(4, screen(red), 0.25f);
}

BOOST_FIXTURE_TEST_CASE(APictureOfTheSkyThatChanges_ChangesItsLight, sky_scene_fixture)
{
	add_sky(add_view("sky", 1), "changing", test_util::sky_of({ 100, 100, 100 }), 1.f);
	settle();
	check_color(reader->by_layer.at(1).sky[2], glm::vec3{ 100.f / 255.f });

	for (std::size_t face = 0; face < 6; ++face) {
		BOOST_REQUIRE(test_util::store_sky_face(resources(), "changing", face, { 200, 200, 200 }));
		resources().signal_changed(test_util::sky_face_tag("changing", face));
	}
	settle();
	check_color(reader->by_layer.at(1).sky[2], glm::vec3{ 200.f / 255.f });
}

BOOST_FIXTURE_TEST_CASE(ACubemapThatBreaks_TakesItsLightAlong_AndSaysSo, sky_scene_fixture)
{
	scn::world_context& world = add_view("sky", 1);
	add_sky(world, "breaking", test_util::sky_of({ 100, 100, 100 }), 1.f);
	settle();
	BOOST_TEST(reader->by_layer.at(1).sky_ambient == 1.f);
	BOOST_TEST(dark_sky_rows(world) == 0u);

	const res::tag cubemap{ "memory://sky/breaking.desc" };
	BOOST_REQUIRE(test_util::store_text(resources(), cubemap, "{"));
	resources().signal_changed(cubemap);
	settle();
	BOOST_TEST(reader->by_layer.at(1).sky_ambient == 0.f);
	BOOST_TEST(dark_sky_rows(world) == 1u);
}

BOOST_FIXTURE_TEST_CASE(ASkyWithoutACubemap_SaysThatItsAmbientGivesNoLight, sky_scene_fixture)
{
	scn::world_context& world = add_view("sky", 1);
	const res::tag material{ "memory://sky/plain.mat.desc" };
	BOOST_REQUIRE(test_util::store_text(resources(), material,
		R"({"__type":"material_desc","__version":3,"samplers":[null],"shader":"res://shaders/sky.shader.desc","queue":"opaque"})"));
	const entt::entity sky = test_util::add_sky(world, resources(), material, 0.f);
	settle();
	BOOST_TEST(dark_sky_rows(world) == 0u);

	world.state().patch<scn::sky_component>(sky, [](scn::sky_component& changed) { changed.ambient = 1.f; });
	settle();
	BOOST_TEST(dark_sky_rows(world) == 1u);
	BOOST_TEST(reader->by_layer.at(1).sky_ambient == 0.f);
}

BOOST_AUTO_TEST_SUITE_END()
