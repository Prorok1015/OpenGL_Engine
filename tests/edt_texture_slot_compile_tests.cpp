#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_material_window_model.h"
#include "edt_texture_slot_model.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #1441 on the engine (null driver): a texture set into a slot of the material window is read by the program the material
// compiles to, and a cleared one is not.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

struct slot_compile_fixture : test_util::null_engine_fixture
{
	slot_compile_fixture()
		: null_engine_fixture(false)
	{
		fs::create_directories(res_root);
		resources().unregistrate_resolver(res::tag::default_protocol());
		resources().registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ SNK_CORE_RES_DIR, res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		services.base_descs = &storage.require<desc::desc_system>();
		services.base_resources = &resources();
	}

	~slot_compile_fixture() { resources().unregistrate_resolver(res::tag::default_protocol()); }

	res::resource_system& resources() { return storage.require<res::resource_system>(); }
	rnd::render_system& render() { return storage.require<rnd::render_system>(); }

	edt::desc_file_layout layout() const
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ SNK_CORE_RES_DIR, res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	res::tag put(std::string_view name, std::string_view content) const
	{
		std::ofstream out(res_root / std::string(name), std::ios::binary);
		out << content;
		return res::tag{ "res://" + std::string(name) };
	}

	// The program of the material file as the renderer compiles it.
	std::shared_ptr<rnd::compiled_material> compiled(const res::tag& tag)
	{
		resources().signal_changed(tag);
		const auto handle = resources().require_sync<rnd::material_desc>(tag);
		test_util::pump(tasks);
		const auto material = handle.get_sync();
		BOOST_REQUIRE(material);
		// The renderer compiles again while the shader is loading; here it is compiled once.
		BOOST_REQUIRE(material->shader.get_sync());
		return rnd::build_compiled_material(*render().get_material_compiler(), variants, render().get_texture_manager(), material, false);
	}

	// How many stages of the program get `define`.
	std::size_t stages_with(const rnd::compiled_material& material, std::string_view define)
	{
		const auto source = rnd::shader_config::load(variants.resolve(material.base), resources(), render().get_driver()->bindings());
		BOOST_REQUIRE_MESSAGE(source.ok(), source.error);
		return static_cast<std::size_t>(std::ranges::count_if(source.headers, [&](const rnd::driver::shader_header& stage) {
			return stage.body.find("#define " + std::string(define)) != std::string::npos;
		}));
	}

	test_util::temp_dir dir{ "edt_texture_slot_compile" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
	rnd::shader_config_cache variants;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtTextureSlotCompileTests, slot_compile_fixture)

BOOST_AUTO_TEST_CASE(ATextureSetInTheWindow_IsReadByTheCompiledMaterial_AndAClearedOneIsNot)
{
	const std::vector<std::byte> png = test_util::small_png();
	put("red.png", std::string_view(reinterpret_cast<const char*>(png.data()), png.size()));
	put("red.txm.desc", R"({"__type":"texture_2d_desc","__parent":"res://base_texture.desc","data":"res://red.png"})");
	const res::tag tag = put("cube.mat.desc", R"({"__type":"material_desc","__version":3,"__parent":"res://base_material.desc"})");
	BOOST_TEST(stages_with(*compiled(tag), "USE_TXM_AS_DIFFUSE") == 0u);

	edt::data_document data(services, layout());
	const edt::open_result opened = data.open(tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	edt::material_window_model window(data, services);
	edt::texture_slot_model slots(data, [&](std::string_view define) { return window.shader_tests(define); });
	const edt::texture_slot diffuse = edt::material_texture_slots(nullptr, boost::json::value{})[0];

	BOOST_REQUIRE(slots.set(diffuse, json::string("res://red.txm.desc")));
	const edt::save_result set = data.save();
	BOOST_REQUIRE_MESSAGE(set.saved, set.error);
	const auto textured = compiled(tag);
	BOOST_REQUIRE(textured->runtime.samplers.size() == 1u);
	BOOST_TEST(textured->runtime.samplers[0].is_valid());
	BOOST_TEST(stages_with(*textured, "USE_TXM_AS_DIFFUSE") > 0u);

	BOOST_REQUIRE(slots.clear(diffuse));
	const edt::save_result cleared = data.save();
	BOOST_REQUIRE_MESSAGE(cleared.saved, cleared.error);
	const auto plain = compiled(tag);
	BOOST_TEST(plain->runtime.samplers.empty());
	BOOST_TEST(stages_with(*plain, "USE_TXM_AS_DIFFUSE") == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
