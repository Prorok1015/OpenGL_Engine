#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "sky_scene.hpp"
#include <snk/common/eng_frame_metrics.h>
#include <snk/render/rnd_color_space.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/rnd_light_data.hpp>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_sky_light.h>
#include <snk/render/rnd_sky_mirror.h>
#include <snk/render/rnd_render_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/scene/level/scn_view_problems.h>

#include <glm/gtc/color_space.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <memory_resource>
#include <span>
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

// The faces of a sky that is dark but for the half of `lit` where s (axis 0) or t (axis 1) is below 0.
struct half_lit_sky
{
	half_lit_sky(std::size_t lit, int axis, int size) : dark(static_cast<std::size_t>(size) * size, k_dark), half(dark)
	{
		const auto row = static_cast<std::size_t>(size);
		for (std::size_t y = 0; y < row; ++y) {
			for (std::size_t x = 0; x < row; ++x) {
				if ((axis == 0 ? x : y) < row / 2) half[y * row + x] = k_bright;
			}
		}
		for (std::size_t face = 0; face < faces.size(); ++face) faces[face] = { face == lit ? half.data() : dark.data(), size, 1 };
	}

	std::vector<unsigned char> dark;
	std::vector<unsigned char> half;
	std::array<rnd::sky_face, 6> faces;
};

struct mirror_texel
{
	int level;
	std::size_t face;
	int x;
	int y;
};

int red_of(const rnd::sky_mirror& mirror, const mirror_texel& at)
{
	return mirror.face(at.level, at.face)[(static_cast<std::size_t>(at.y) * (rnd::sky_mirror::side >> at.level) + static_cast<std::size_t>(at.x)) * 4];
}

// Where a cubemap is read for the point (s, t) of a face: read_at the other way round.
glm::vec3 way_to(std::size_t face, float s, float t)
{
	const std::array<glm::vec3, 6> ways{ { { 1.f, -t, -s }, { -1.f, -t, s }, { s, 1.f, t }, { s, -1.f, -t }, { s, -t, 1.f }, { -s, -t, -1.f } } };
	return ways[face];
}

glm::vec3 way_to(const mirror_texel& at)
{
	const auto side = static_cast<float>(rnd::sky_mirror::side >> at.level);
	return way_to(at.face, (static_cast<float>(at.x) + 0.5f) / side * 2.f - 1.f, (static_cast<float>(at.y) + 0.5f) / side * 2.f - 1.f);
}

// What a GGX surface of `roughness` looked at along its normal mirrors around `way` of half_lit_sky, summed over directions.
float mirrored_light(const glm::vec3& way, float roughness, std::size_t lit, int axis)
{
	constexpr int k_directions = 20000;
	const float dark = rnd::linear_of(glm::vec3{ k_dark / 255.f }).x;
	const float bright = rnd::linear_of(glm::vec3{ k_bright / 255.f }).x;
	const float alpha2 = roughness * roughness * roughness * roughness;
	const glm::vec3 normal = glm::normalize(way);
	double sum = 0.0;
	double weights = 0.0;
	for (int i = 0; i < k_directions; ++i) {
		const float z = 1.f - (2.f * static_cast<float>(i) + 1.f) / k_directions;
		const float turn = static_cast<float>(std::fmod(i * 2.399963229728653, 6.283185307179586));
		const float around = std::sqrt(1.f - z * z);
		const glm::vec3 from{ around * std::cos(turn), around * std::sin(turn), z };
		const float cosine = glm::dot(normal, from);
		if (cosine <= 0.f) continue;
		// Half of the angle between them.
		const float spread = (1.f + cosine) * 0.5f * (alpha2 - 1.f) + 1.f;
		const double weight = static_cast<double>(cosine) / (static_cast<double>(spread) * spread);
		const cubemap_point read = read_at(from);
		sum += weight * (read.face == lit && read.st[axis] < 0.f ? bright : dark);
		weights += weight;
	}
	return static_cast<float>(sum / weights);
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
			rnd::driver::texture_handle mirror{};
			float reflection = 0.f;
		};
		std::map<int, sky_of_packet> by_layer;
		rnd::sky_mirrors* mirrors = nullptr;

		void extract(rnd::frame_context& context) override
		{
			by_layer.clear();
			mirrors = context.mirrors;
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				by_layer[packet.camera.render_priority] = { packet.lights.sky, packet.lights.sky_ambient, packet.lights.sky_mirror, packet.lights.sky_reflection };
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

	void set_reflection(scn::world_context& world, entt::entity sky, float reflection)
	{
		world.state().patch<scn::sky_component>(sky, [reflection](scn::sky_component& changed) { changed.reflection = reflection; });
	}

	rnd::driver::texture_handle mirror_of(int layer) { return reader->by_layer.at(layer).mirror; }
	bool is_alive(rnd::driver::texture_handle texture) { return storage.require<rnd::render_system>().get_driver()->is_alive(texture); }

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
				const rnd::sky_light light = rnd::sky_light_of(half_lit_sky{ lit, axis, size }.faces);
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

	world.state().patch<scn::sky_component>(sky, [](scn::sky_component& changed) { changed.ambient = 0.f; changed.reflection = 1.f; });
	settle();
	const auto& rows = world.state().ctx().get<scn::view_problems>().rows;
	BOOST_TEST(std::ranges::count_if(rows, [](const std::string& row) { return row.find("its reflection shows nothing") != std::string::npos; }) == 1);
	BOOST_TEST(!mirror_of(1));
}

// #2181
BOOST_FIXTURE_TEST_CASE(TwoSkiesOfAWorld_AreAProblemThatNamesThem, sky_scene_fixture)
{
	scn::world_context& world = add_view("sky", 1);
	auto& reg = world.state();
	const entt::entity red = add_sky(world, "red", test_util::sky_of({ 200, 0, 0 }), 1.f);
	reg.emplace<scn::name_component>(red, scn::name_component{ "Red Sky" });
	const auto rows_of_skies = [&reg] {
		std::vector<std::string> out;
		if (const auto* problems = reg.ctx().find<scn::view_problems>()) {
			std::ranges::copy_if(problems->rows, std::back_inserter(out), [](const std::string& row) { return row.starts_with("world 'sky' has more than one sky"); });
		}
		return out;
	};
	settle();
	BOOST_TEST(rows_of_skies().empty());

	const entt::entity blue = add_sky(world, "blue", test_util::sky_of({ 0, 0, 200 }), 0.f);
	reg.emplace<scn::name_component>(blue, scn::name_component{ "Blue Sky" });
	settle();
	// The blue one gives no light.
	const bool blue_is_drawn = reader->by_layer.at(1).sky_ambient == 0.f;
	const std::vector<std::string> rows = rows_of_skies();
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0] == (blue_is_drawn ? "world 'sky' has more than one sky: Blue Sky is drawn, Red Sky left out"
		: "world 'sky' has more than one sky: Red Sky is drawn, Blue Sky left out"));

	reg.remove<scn::renderable>(red);
	settle();
	BOOST_TEST(rows_of_skies().empty());
	BOOST_TEST(reader->by_layer.at(1).sky_ambient == 0.f);
}

// ---- what metals mirror of a sky (#2185)

BOOST_AUTO_TEST_CASE(TheMirrorOfASkyOfOneColour_HasItInEveryTexel)
{
	const drawn_face face(3, 3, { 102, 153, 204 });
	std::array<rnd::sky_face, 6> faces;
	faces.fill({ face.pixels.data(), face.side, face.channels });
	const rnd::sky_mirror mirror = rnd::sky_mirror_of(faces);
	std::array<int, 3> off{};
	for (std::size_t i = 0; i < mirror.texels.size(); i += 4) {
		off[0] = std::max(off[0], std::abs(mirror.texels[i] - 102));
		off[1] = std::max(off[1], std::abs(mirror.texels[i + 1] - 153));
		off[2] = std::max(off[2], std::abs(mirror.texels[i + 2] - 204));
	}
	BOOST_TEST(std::ranges::max(off) <= 1);
	const std::span<const std::uint8_t> last = mirror.face(rnd::sky_mirror::levels - 1, 5);
	BOOST_TEST((last.data() + last.size() == mirror.texels.data() + mirror.texels.size()));
}

BOOST_AUTO_TEST_CASE(EveryLevelOfTheMirror_IsTurnedAsTheSky_AndBlurredForItsRoughness)
{
	for (const std::size_t lit : { std::size_t{ 0 }, std::size_t{ 3 } }) {
		for (const int axis : { 0, 1 }) {
			const rnd::sky_mirror mirror = rnd::sky_mirror_of(half_lit_sky{ lit, axis, 300 }.faces);
			BOOST_TEST_CONTEXT("face " << lit << ", axis " << axis) {
				const int quarter = rnd::sky_mirror::side / 4;
				const int middle = rnd::sky_mirror::side / 2;
				BOOST_TEST(red_of(mirror, { 0, lit, axis == 0 ? quarter : middle, axis == 0 ? middle : quarter }) == k_bright);
				BOOST_TEST(red_of(mirror, { 0, lit, axis == 0 ? 3 * quarter : middle, axis == 0 ? middle : 3 * quarter }) == k_dark);
				for (int level = 3; level < rnd::sky_mirror::levels; ++level) {
					const int side = rnd::sky_mirror::side >> level;
					for (std::size_t face = 0; face < 6; ++face) {
						for (const glm::ivec2 place : { glm::ivec2{ side / 4, side / 4 }, glm::ivec2{ 3 * side / 4, side / 4 }, glm::ivec2{ side / 4, 3 * side / 4 } }) {
							const mirror_texel at{ level, face, place.x, place.y };
							const float found = rnd::linear_of(glm::vec3{ static_cast<float>(red_of(mirror, at)) / 255.f }).x;
							const float expected = mirrored_light(way_to(at), rnd::sky_mirror::roughness_of(level), lit, axis);
							BOOST_TEST(std::abs(found - expected) < 0.05f, "level " << level << ", face " << face << ", " << place.x << ' ' << place.y << ": "
								<< found << ", expected " << expected);
						}
					}
				}
			}
		}
	}
}

// Filtering stops at the edge of a face: a seam would show where the texels beside it differ.
BOOST_AUTO_TEST_CASE(TheTexelsOnBothSidesOfAnEdge_AreTheSame)
{
	std::vector<drawn_face> drawn;
	std::array<rnd::sky_face, 6> faces;
	drawn.reserve(faces.size());
	for (std::size_t i = 0; i < faces.size(); ++i) {
		drawn.emplace_back(4, 3, k_six[i]);
		faces[i] = { drawn.back().pixels.data(), 4, 3 };
	}
	const rnd::sky_mirror mirror = rnd::sky_mirror_of(faces);
	int off = 0;
	for (int level = 0; level < rnd::sky_mirror::levels; ++level) {
		const int side = rnd::sky_mirror::side >> level;
		for (std::size_t face = 0; face < 6; ++face) {
			for (int i = 0; i < side; ++i) {
				const float along = (static_cast<float>(i) + 0.5f) / static_cast<float>(side) * 2.f - 1.f;
				const std::array<std::pair<mirror_texel, glm::vec3>, 4> edges{ {
					{ { level, face, 0, i }, way_to(face, -1.001f, along) }, { { level, face, side - 1, i }, way_to(face, 1.001f, along) },
					{ { level, face, i, 0 }, way_to(face, along, -1.001f) }, { { level, face, i, side - 1 }, way_to(face, along, 1.001f) } } };
				for (const auto& [here, past] : edges) {
					const cubemap_point there = read_at(past);
					const glm::ivec2 other = glm::clamp(glm::ivec2{ (there.st + 1.f) * 0.5f * static_cast<float>(side) }, 0, side - 1);
					off = std::max(off, std::abs(red_of(mirror, here) - red_of(mirror, { level, there.face, other.x, other.y })));
				}
			}
		}
	}
	BOOST_TEST(off <= 1);
}

BOOST_AUTO_TEST_CASE(TheMirrorOfALargeSky_HasItsColour)
{
	const drawn_face face(2048, 3, { 102, 153, 204 });
	std::array<rnd::sky_face, 6> faces;
	faces.fill({ face.pixels.data(), face.side, face.channels });
	const auto start = std::chrono::steady_clock::now();
	const rnd::sky_mirror mirror = rnd::sky_mirror_of(faces);
	const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
	BOOST_TEST_MESSAGE("the mirror of six faces of 2048x2048 took " << took.count() << " ms");
	BOOST_TEST(red_of(mirror, { 0, 2, 100, 100 }) == 102);
	BOOST_TEST(red_of(mirror, { rnd::sky_mirror::levels - 1, 2, 4, 4 }) == 102);
}

BOOST_FIXTURE_TEST_CASE(EveryWorld_MirrorsItsOwnSky_MadeOnce_AndNoneWithoutAReflection, sky_scene_fixture)
{
	scn::world_context& red = add_view("red", 1);
	scn::world_context& blue = add_view("blue", 2);
	const entt::entity red_sky = add_sky(red, "red", test_util::sky_of({ 200, 0, 0 }), 0.f);
	const entt::entity blue_sky = add_sky(blue, "blue", test_util::sky_of({ 0, 0, 200 }), 1.f);
	add_view("none", 3);
	settle();
	for (const int layer : { 1, 2, 3 }) BOOST_TEST(!mirror_of(layer), "layer " << layer);
	const std::size_t textures_before = null_driver().stats().textures.created;
	const auto textures_made = [&] { return null_driver().stats().textures.created - textures_before; };

	// The textures of both skies are there: their pictures load again.
	set_reflection(red, red_sky, 0.5f);
	set_reflection(blue, blue_sky, 1.f);
	settle();
	settle();
	const rnd::driver::texture_handle first = mirror_of(1);
	const rnd::driver::texture_handle second = mirror_of(2);
	BOOST_REQUIRE(static_cast<bool>(first));
	BOOST_REQUIRE(static_cast<bool>(second));
	BOOST_TEST((first != second));
	BOOST_TEST(!mirror_of(3));
	BOOST_TEST(reader->by_layer.at(1).reflection == 0.5f);
	BOOST_TEST(storage.require<rnd::render_system>().get_driver()->info(first).data.mip_levels == static_cast<std::uint32_t>(rnd::sky_mirror::levels));

	BOOST_TEST(textures_made() == 2u);
	settle();
	BOOST_TEST((mirror_of(1) == first));

	// A slider dragged over 0.
	set_reflection(red, red_sky, 0.f);
	settle();
	BOOST_TEST(!mirror_of(1));
	set_reflection(red, red_sky, 0.25f);
	settle();
	BOOST_TEST((mirror_of(1) == first));
	BOOST_TEST(textures_made() == 2u);

	set_reflection(red, red_sky, 0.f);
	settle();
	BOOST_TEST(is_alive(first));
	const std::array still_reflects{ res::tag{ "memory://sky/blue.desc" } };
	reader->mirrors->keep(still_reflects, rnd::sky_mirrors::clock::now() + rnd::sky_mirrors::kept_for + std::chrono::seconds{ 1 });
	BOOST_TEST(!is_alive(first));
	BOOST_TEST(is_alive(second));
}

// #2181
BOOST_FIXTURE_TEST_CASE(TheMirrorsOfTheSkies_AreInTheMemoryReport, sky_scene_fixture)
{
	const auto reflections = [this] {
		ds::frame_metrics metrics;
		const auto render = metrics.memory().add("render", [this](ds::memory_rows& rows) { storage.require<rnd::render_system>().report_memory(rows); });
		metrics.watch();
		metrics.begin_frame();
		const ds::memory_snapshot memory = *metrics.memory().snapshot();
		const auto row = std::ranges::find(memory.video, std::string{ "sky reflections" }, &ds::memory_row::what);
		BOOST_REQUIRE(row != memory.video.end());
		return *row;
	};
	scn::world_context& world = add_view("sky", 1);
	const entt::entity sky = add_sky(world, "mirrored", test_util::sky_of({ 100, 100, 100 }), 0.f);
	settle();
	BOOST_TEST(reflections().count == 0u);
	BOOST_TEST(reflections().bytes.value() == 0u);

	set_reflection(world, sky, 1.f);
	settle();
	settle();
	BOOST_REQUIRE(static_cast<bool>(mirror_of(1)));
	BOOST_TEST(reflections().count == 1u);
	BOOST_TEST(reflections().bytes.value() == rnd::sky_mirror::bytes());
	BOOST_TEST(rnd::sky_mirror::bytes() == 2096640u);
}

BOOST_FIXTURE_TEST_CASE(ASkyWhosePicturesDoNotLoadAgain_SaysThatItMirrorsNothing, sky_scene_fixture)
{
	scn::world_context& world = add_view("sky", 1);
	const entt::entity sky = add_sky(world, "lost", test_util::sky_of({ 100, 100, 100 }), 0.f);
	settle();
	// Not told: the texture made of it stays.
	BOOST_REQUIRE(test_util::store_text(resources(), res::tag{ "memory://sky/lost.desc" }, "{"));
	set_reflection(world, sky, 1.f);
	settle();
	settle();
	BOOST_TEST(!mirror_of(1));
	const auto& rows = world.state().ctx().get<scn::view_problems>().rows;
	BOOST_TEST(std::ranges::count_if(rows, [](const std::string& row) { return row.find("its reflection shows nothing") != std::string::npos; }) == 1);
}

BOOST_FIXTURE_TEST_CASE(APictureOfTheSkyThatChanges_ChangesItsMirror, sky_scene_fixture)
{
	scn::world_context& world = add_view("sky", 1);
	set_reflection(world, add_sky(world, "mirrored", test_util::sky_of({ 100, 100, 100 }), 0.f), 1.f);
	settle();
	const rnd::driver::texture_handle before = mirror_of(1);
	BOOST_REQUIRE(static_cast<bool>(before));

	for (std::size_t face = 0; face < 6; ++face) {
		BOOST_REQUIRE(test_util::store_sky_face(resources(), "mirrored", face, { 200, 200, 200 }));
		resources().signal_changed(test_util::sky_face_tag("mirrored", face));
	}
	settle();
	BOOST_TEST(static_cast<bool>(mirror_of(1)));
	BOOST_TEST((mirror_of(1) != before));
	BOOST_TEST(!is_alive(before));
}

BOOST_AUTO_TEST_CASE(TheStrengthOfTheReflection_IsLeftToThePassThatBindsTheMirror)
{
	rnd::scene_lights_t lights;
	lights.sky_reflection = 0.5f;
	lights.sky_mirror = rnd::driver::texture_handle{ 1, 1 };
	BOOST_TEST(lights.to_gpu_params().sky[0].w == 0.f);
	BOOST_TEST(lights.to_gpu_params(true).sky[0].w == 0.f);
}

BOOST_AUTO_TEST_SUITE_END()
