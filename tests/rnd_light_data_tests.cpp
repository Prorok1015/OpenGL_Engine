#include <boost/test/unit_test.hpp>
#include <snk/render/rnd_light_data.hpp>
#include <cstring>
#include <cstddef>

BOOST_AUTO_TEST_SUITE(RndLightDataTests)

BOOST_AUTO_TEST_CASE(ToGpuParams_EmptyLights) {
	rnd::scene_lights_t lights;
	auto params = lights.to_gpu_params();
	// All directional_lights should be zero-initialized
	BOOST_TEST(params.directional_lights[0].direction.x == 0.0f);
	BOOST_TEST(params.directional_lights[0].diffuse.x == 0.0f);
}

BOOST_AUTO_TEST_CASE(ToGpuParams_SingleLight) {
	rnd::scene_lights_t lights;
	lights.directional.push_back({
		glm::vec4(0.0f, -1.0f, 0.0f, 0.0f),
		glm::vec4(1.0f, 1.0f, 1.0f, 1.0f),
		glm::vec4(0.2f, 0.2f, 0.2f, 1.0f),
		glm::vec4(0.5f, 0.5f, 0.5f, 1.0f)
	});
	auto params = lights.to_gpu_params();
	BOOST_TEST(params.directional_lights[0].direction.y == -1.0f);
	BOOST_TEST(params.directional_lights[0].diffuse.x == 1.0f);
	BOOST_TEST(params.directional_lights[0].ambient.x == 0.2f);
	BOOST_TEST(params.directional_lights[0].specular.x == 0.5f);
}

BOOST_AUTO_TEST_CASE(ToGpuParams_MultipleLights) {
	rnd::scene_lights_t lights;
	for (int i = 0; i < 3; ++i) {
		lights.directional.push_back({
			glm::vec4(float(i), 0.0f, 0.0f, 0.0f),
			glm::vec4(1.0f),
			glm::vec4(0.1f),
			glm::vec4(0.5f)
		});
	}
	auto params = lights.to_gpu_params();
	BOOST_TEST(params.directional_lights[0].direction.x == 0.0f);
	BOOST_TEST(params.directional_lights[1].direction.x == 1.0f);
	BOOST_TEST(params.directional_lights[2].direction.x == 2.0f);
}

BOOST_AUTO_TEST_CASE(ToGpuParams_ClampsToMaxLightCount) {
	rnd::scene_lights_t lights;
	for (int i = 0; i < rnd::lights_params::MAX_LIGHT_COUNT + 5; ++i) {
		lights.directional.push_back({
			glm::vec4(float(i), 0.0f, 0.0f, 0.0f),
			glm::vec4(1.0f),
			glm::vec4(0.1f),
			glm::vec4(0.5f)
		});
	}
	auto params = lights.to_gpu_params();
	// Last valid light should be at MAX_LIGHT_COUNT - 1
	BOOST_TEST(params.directional_lights[rnd::lights_params::MAX_LIGHT_COUNT - 1].direction.x ==
		float(rnd::lights_params::MAX_LIGHT_COUNT - 1));
}

// #2042: decoded with the intensity in it, 0.5 at 4 would be a light of 5.
BOOST_AUTO_TEST_CASE(ToGpuParams_OfALinearView_DecodesTheColourAndNotTheIntensity) {
	rnd::scene_lights_t lights;
	lights.directional.push_back({ glm::vec4(0.0f), glm::vec4(0.5f), glm::vec4(0.5f), glm::vec4(0.5f) });
	rnd::scene_lights_t::point_light_t lamp;
	lamp.range = 0.5f;
	lamp.color = glm::vec3(0.5f);
	lamp.intensity = 4.0f;
	lights.points.push_back(lamp);
	for (const bool linear : { false, true }) {
		const auto params = lights.to_gpu_params(linear);
		const float half = linear ? 0.21404f : 0.5f;
		BOOST_TEST_CONTEXT((linear ? "linear" : "display")) {
			BOOST_TEST(params.directional_lights[0].diffuse.x == half, boost::test_tools::tolerance(1e-3f));
			BOOST_TEST(params.directional_lights[0].ambient.y == half, boost::test_tools::tolerance(1e-3f));
			BOOST_TEST(params.directional_lights[0].specular.z == half, boost::test_tools::tolerance(1e-3f));
			BOOST_TEST(params.directional_lights[0].diffuse.w == 0.5f);
			BOOST_TEST(params.point_lights[0].color.x == half * 4.0f, boost::test_tools::tolerance(1e-3f));
			BOOST_TEST(params.point_lights[0].range == 0.5f);
		}
	}
}

BOOST_AUTO_TEST_CASE(Std140_BytesAtOffsets) {
	rnd::scene_lights_t lights;
	for (int i = 0; i < 2; ++i) {
		lights.directional.push_back({
			glm::vec4(float(i), 0, 0, 0), glm::vec4(float(i) + 10, 0, 0, 0),
			glm::vec4(0), glm::vec4(0)
		});
	}
	for (int i = 0; i < 3; ++i) {
		const float n = float(i);
		lights.points.push_back({ glm::vec3(n + 100, 0, 0), n + 200, glm::vec3(n + 300, 0, 0), n + 400, glm::vec3(n + 500, 0, 0), n + 600 });
	}
	auto params = lights.to_gpu_params();

	auto read_f = [&](std::size_t off) {
		float v;
		std::memcpy(&v, reinterpret_cast<const std::byte*>(&params) + off, sizeof(v));
		return v;
	};
	auto read_i = [&](std::size_t off) {
		int v;
		std::memcpy(&v, reinterpret_cast<const std::byte*>(&params) + off, sizeof(v));
		return v;
	};

	// std140: DirectionalLight stride 64, PointLight stride 48, counts right after the arrays
	BOOST_TEST(read_f(1 * 64) == 1.0f);
	BOOST_TEST(read_f(1 * 64 + 16) == 11.0f);
	for (int field = 0; field < 3; ++field) {
		BOOST_TEST(read_f(768 + 2 * 48 + field * 16) == float(102 + field * 200));
		BOOST_TEST(read_f(768 + 2 * 48 + field * 16 + 12) == float(202 + field * 200));
	}
	BOOST_TEST(read_i(1344) == 2);
	BOOST_TEST(read_i(1348) == 3);
}

BOOST_AUTO_TEST_SUITE_END()
