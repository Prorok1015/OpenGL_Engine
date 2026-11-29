#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// #1461 PR 2 on the engine: the material compiler takes each value by name or the default, the alpha test follows the cutoff
// the block gets, and the instance cache lists the values that do not fit.

namespace json = boost::json;

namespace {

struct material_compile_fixture : test_util::null_engine_fixture
{
	rnd::render_system& render() { return storage.require<rnd::render_system>(); }

	rnd::shader_config compile(const rnd::material_desc& material, const std::shared_ptr<rnd::shader_desc>& shader)
	{
		rnd::material_compiler_interface* compiler = render().get_material_compiler();
		BOOST_REQUIRE(compiler);
		return compiler->compile(material,
			rnd::material_compile_context{ &render().get_texture_manager(), false, rnd::material_shader_state{ shader, false } });
	}

	static std::shared_ptr<rnd::shader_desc> scene_shader(std::vector<rnd::shader_parameter> parameters = {})
	{
		auto shader = std::make_shared<rnd::shader_desc>();
		shader->vertex = res::tag::make("shaders/scene.vert");
		shader->fragment = res::tag::make("shaders/scene.frag");
		shader->parameters = std::move(parameters);
		return shader;
	}

	template<class T>
	static T read_at(const std::vector<std::byte>& bytes, std::size_t offset)
	{
		T value{};
		BOOST_REQUIRE(offset + sizeof(T) <= bytes.size());
		std::memcpy(&value, bytes.data() + offset, sizeof(T));
		return value;
	}
};

bool has_define(const rnd::shader_config::constant_data& cdata, std::string_view define)
{
	return std::ranges::find(cdata.defines, define) != cdata.defines.end();
}

}

BOOST_FIXTURE_TEST_SUITE(RndMaterialUniformsCompileTests, material_compile_fixture)

// A shader without parameters gets the phong block: each phong name from the material when it is of the phong type, else
// phong's default.
BOOST_AUTO_TEST_CASE(ThePhongBlockTakesEachValueByName_OrPhongsDefault)
{
	rnd::material_desc material;
	material.set_uniform("albedo", json::value(json::array{ 0.25, 0.5, 0.75, 1 }));
	material.set_uniform("shininess", json::value(json::array{ 1, 2 }));
	material.set_uniform("glow", json::value(3));

	const auto config = compile(material, scene_shader());
	const auto& bytes = config.rdata.material_params;
	BOOST_REQUIRE_EQUAL(bytes.size(), sizeof(rnd::material_params));
	BOOST_TEST((read_at<glm::vec4>(bytes, offsetof(rnd::material_params, diffuse_color)) == glm::vec4{ 0.25f, 0.5f, 0.75f, 1.f }));
	BOOST_TEST((read_at<glm::vec4>(bytes, offsetof(rnd::material_params, emissive_color)) == glm::vec4{ 0.f }));
	BOOST_TEST(read_at<float>(bytes, offsetof(rnd::material_params, shininess)) == 32.f);
	BOOST_TEST(read_at<float>(bytes, offsetof(rnd::material_params, alpha_cutoff)) == 1.f);
}

// The alpha test follows the cutoff the block gets: the material's, else the declared default.
BOOST_AUTO_TEST_CASE(TheAlphaTestFollowsTheMaterialsCutoff_ElseTheDeclaredDefault)
{
	rnd::material_compiler_interface* compiler = render().get_material_compiler();
	BOOST_REQUIRE(compiler);
	rnd::shader_config_cache variants;
	const auto defines_of = [&](const std::shared_ptr<rnd::material_desc>& material, const std::shared_ptr<rnd::shader_desc>& shader) {
		const auto compiled = rnd::build_compiled_material(*compiler, variants, render().get_texture_manager(), material, false,
			rnd::material_shader_state{ shader, false });
		return variants.resolve(compiled->base);
	};
	const auto declared = scene_shader({ { "alpha_cutoff", rnd::param_type::f32, false, { 0.0f }, {}, {}, {}, true } });

	auto material = std::make_shared<rnd::material_desc>();
	BOOST_TEST(!has_define(defines_of(material, declared), rnd::k_alpha_test_define));	// the declared 0
	BOOST_TEST(has_define(defines_of(material, scene_shader()), rnd::k_alpha_test_define));	// phong's 1
	material->set_uniform("alpha_cutoff", json::value(0.5));
	BOOST_TEST(has_define(defines_of(material, declared), rnd::k_alpha_test_define));
	material->set_uniform("alpha_cutoff", json::value(0));
	BOOST_TEST(!has_define(defines_of(material, scene_shader()), rnd::k_alpha_test_define));
}

// The instance cache lists what does not fit as "material/params" rows of the material, and drops them when the values fit.
BOOST_AUTO_TEST_CASE(TheInstanceCacheListsTheValuesThatDoNotFit)
{
	rnd::shader_config_cache variants;
	rnd::material_instance_cache cache(variants, render().get_texture_manager(), nullptr);
	auto material = std::make_shared<rnd::material_desc>();
	material->shader = storage.require<res::resource_system>().require_sync<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
	BOOST_REQUIRE(material->shader.is_ready());
	material->set_uniform("glow", json::value(1));
	material->set_uniform("shininess", json::value(json::array{ 1, 2 }));

	cache.begin_frame(render().get_material_compiler());
	cache.acquire(material, false, false);
	const auto rows_of = [&] {
		std::vector<rnd::shader_problem> rows;
		for (const rnd::shader_problem& problem : cache.problems()) {
			if (problem.code == rnd::material_instance_cache::material_params_code) rows.push_back(problem);
		}
		return rows;
	};
	const auto rows = rows_of();
	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST(rows[0].message.find("glow") != std::string::npos);
	BOOST_TEST(rows[1].message.find("shininess") != std::string::npos);
	const std::uint64_t listed = cache.problems_generation();

	material->set_uniform("glow", json::value());
	material->set_uniform("shininess", json::value(16));
	cache.begin_frame(render().get_material_compiler());
	cache.acquire(material, false, true);
	BOOST_TEST(rows_of().empty());
	BOOST_TEST(cache.problems_generation() > listed);
}

BOOST_AUTO_TEST_SUITE_END()
