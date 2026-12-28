#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "test_asset_ids_index.hpp"
#include "test_fake_asset_catalog.hpp"
#include "edt_asset_picker.h"
#include "edt_data_document.h"
#include "edt_document_creator.h"
#include "edt_material_window_model.h"
#include "edt_texture_slot_model.h"
#include "edt_texture_viewer_host.h"
#include <snk/render/rnd_shader_desc.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The texture slots of the material window (#1205): Diffuse / Specular / Normal are /samplers/0..2 of a material_desc data
// document, each change one record of its history, the list saved as material_desc reads it; a picture dropped on a slot
// stands for the texture desc Create Texture made for it.

#ifndef SNK_CORE_RES_DIR
#error "SNK_CORE_RES_DIR must point at core/res"
#endif

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

struct slot_fixture : test_util::scene_env
{
	slot_fixture()
		: test_util::scene_env(test_util::test_descs::without)
	{
		fs::create_directories(res_root);
		fs::create_directories(lower);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ lower, res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		engine::render::register_render_descs(*descs);
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		creator = std::make_unique<edt::document_creator>(edt::document_creator::ports{
			[this] { return descs.get(); }, [this] { return rs.get(); },
			[this] { return std::vector<fs::path>{ lower, res_root }; },
			[]() -> std::optional<std::string> { return std::nullopt; } });
	}

	~slot_fixture()
	{
		document.reset();
		creator.reset();
		engine::render::unregister_render_descs(*descs);
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	edt::desc_file_layout layout() const
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ lower, res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	static res::tag write(const fs::path& root, std::string_view name, std::string_view content)
	{
		fs::create_directories((root / std::string(name)).parent_path());
		std::ofstream out(root / std::string(name), std::ios::binary);
		out << content;
		return res::tag{ "res://" + std::string(name) };
	}

	res::tag put(std::string_view name, std::string_view content) const { return write(res_root, name, content); }

	edt::data_document& open(const res::tag& tag)
	{
		document.emplace(services, layout());
		const edt::open_result opened = document->open(tag);
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
		return *document;
	}

	static json::value own_samplers(const edt::data_document& data)
	{
		const json::value* field = data.own().if_contains("samplers");
		return field ? *field : json::value{};
	}

	static json::value own_rects(const edt::data_document& data)
	{
		const json::value* field = data.own().if_contains("sampler_uv_rects");
		return field ? *field : json::value{};
	}

	static json::value own_defines(const edt::data_document& data)
	{
		const json::value* field = data.own().if_contains("defines");
		return field ? *field : json::value{};
	}

	// The shaders as the engine ships them, so a define renamed there is seen here.
	void use_engine_shaders() const
	{
		fs::copy(fs::path(SNK_CORE_RES_DIR) / "shaders", lower / "shaders", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
	}

	static edt::texture_slot slot(std::size_t index) { return edt::material_texture_slots(nullptr, json::value{})[index]; }

	res::tag texture_of(const res::tag& picture) const
	{
		return edt::existing_picture_texture(*creator, *rs, *descs, layout(), picture);
	}

	test_util::temp_dir dir{ "edt_texture_slot_model" };
	const fs::path res_root = dir.path() / "res";
	const fs::path lower = dir.path() / "lower";
	edt::editor_services services;
	std::unique_ptr<edt::document_creator> creator;
	std::optional<edt::data_document> document;
};

constexpr const char* k_scene_material = R"({"__type":"material_desc","__version":3,"shader":"res://shaders/scene.shader.desc"})";

// The slots as the material window wires them.
struct window_slots
{
	window_slots(edt::data_document& data, edt::editor_services& services)
		: window(data, services)
		, slots(data, [this](std::string_view define) { return window.shader_tests(define); })
	{
		BOOST_REQUIRE_MESSAGE(window.shader().error.empty(), window.shader().error);
	}

	edt::material_window_model window;
	edt::texture_slot_model slots;
};

constexpr const char* k_plain_material = R"({"__type":"material_desc","__version":3,"queue":"opaque"})";

json::value list(std::initializer_list<json::value> items)
{
	json::array out;
	for (const json::value& item : items) out.push_back(item);
	return out;
}

json::value slotted(const json::value& samplers, std::size_t index, json::value value)
{
	return edt::with_slot(samplers, index, std::move(value));
}

}

BOOST_FIXTURE_TEST_SUITE(EdtTextureSlotModelTests, slot_fixture)

BOOST_AUTO_TEST_CASE(TheSlots_AreDiffuseSpecularNormal_AtTheirPlacesInSamplers)
{
	BOOST_REQUIRE(edt::material_texture_slots(nullptr, json::value{}).size() == 3u);
	BOOST_TEST(slot(0).name == "Diffuse");
	BOOST_TEST(slot(1).name == "Specular");
	BOOST_TEST(slot(2).name == "Normal");
	for (std::size_t i = 0; i < 3; ++i) BOOST_TEST(slot(i).index == i);
}

// #1461 PR 3: a shader that declares "samplers" names the slots: only the declared ones are shown, by their label (else the
// name); a texture of a slot it does not declare is a row of its own, not lost; without a declaration the slots are Diffuse,
// Specular, Normal.
BOOST_AUTO_TEST_CASE(TheShadersSamplers_NameTheSlots_AndAnUndeclaredFilledSlotStaysARow)
{
	const auto names = [](const std::vector<edt::texture_slot>& slots) {
		std::vector<std::string> out;
		for (const edt::texture_slot& s : slots) out.push_back(std::to_string(s.index) + ":" + s.name + (s.declared ? "" : "!"));
		return out;
	};
	BOOST_TEST((names(edt::material_texture_slots(nullptr, json::value{})) == std::vector<std::string>{ "0:Diffuse", "1:Specular", "2:Normal" }));

	rnd::shader_desc plain;
	BOOST_TEST((names(edt::material_texture_slots(&plain, list({ "res://a.txm.desc" })))
		== std::vector<std::string>{ "0:Diffuse", "1:Specular", "2:Normal" }));

	rnd::shader_desc sky;
	sky.samplers.push_back({ .slot = 0, .name = "sky", .label = "Sky cubemap", .type = rnd::sampler_type::texture_cube });
	BOOST_TEST((names(edt::material_texture_slots(&sky, json::value{})) == std::vector<std::string>{ "0:Sky cubemap" }));
	// #1553: the slot carries the sampler's type; the slots without a declaration are 2D.
	BOOST_TEST((edt::material_texture_slots(&sky, json::value{}).front().type == rnd::sampler_type::texture_cube));
	BOOST_TEST((edt::material_texture_slots(&sky, list({ "res://s.txm.desc", nullptr, "res://n.txm.desc" })).back().type == rnd::sampler_type::texture_2d));
	BOOST_TEST((edt::material_texture_slots(nullptr, json::value{}).front().type == rnd::sampler_type::texture_2d));
	BOOST_TEST((names(edt::material_texture_slots(&sky, list({ "res://s.txm.desc", nullptr, "res://n.txm.desc" })))
		== std::vector<std::string>{ "0:Sky cubemap", "2:Slot 2!" }));

	rnd::shader_desc masked;
	masked.samplers.push_back({ .slot = 2, .name = "mask" });
	rnd::shader_sampler unusable{ .slot = 1, .name = "bad" };
	unusable.usable = false;
	masked.samplers.push_back(unusable);
	BOOST_TEST((names(edt::material_texture_slots(&masked, list({ nullptr, "res://b.txm.desc" })))
		== std::vector<std::string>{ "1:Slot 1!", "2:mask" }));
}

BOOST_AUTO_TEST_CASE(WithSlot_FillsAGapWithNull_AndTrimsTheEmptySlotsAtTheEnd)
{
	BOOST_TEST((slotted(json::value{}, 2, "n") == list({ nullptr, nullptr, "n" })));
	BOOST_TEST((slotted(list({ nullptr, nullptr, "n" }), 0, "d") == list({ "d", nullptr, "n" })));
	BOOST_TEST((slotted(list({ "d", nullptr, "n" }), 2, nullptr) == list({ "d" })));
	BOOST_TEST((slotted(list({ "d", nullptr, "n" }), 0, nullptr) == list({ nullptr, nullptr, "n" })));
	BOOST_TEST(edt::with_slot(list({ "d" }), 0, nullptr).empty());
	BOOST_TEST((slotted(list({ "d", nullptr, "n", "x" }), 1, "s") == list({ "d", "s", "n", "x" })));
}

// A picture stands for its texture desc only when Create Texture's desc beside it is there and names it.
BOOST_AUTO_TEST_CASE(APicture_IsTakenAsTheTextureDescThatNamesIt_ElseCreateTextureFirst)
{
	put("pictures/rock.png", "not decoded here");
	put("pictures/rock.txm.desc", R"({"__type":"texture_2d_desc","__parent":"res://base_texture.desc","data":"res://pictures/rock.png"})");
	put("pictures/moss.png", "not decoded here");
	put("pictures/moss.txm.desc", R"({"__type":"texture_2d_desc","__parent":"res://base_texture.desc","data":"res://pictures/rock.png"})");
	put("pictures/bare.png", "not decoded here");

	BOOST_TEST(texture_of(res::tag{ "res://pictures/rock.png" }).view() == "res://pictures/rock.txm.desc");
	BOOST_TEST(!texture_of(res::tag{ "res://pictures/moss.png" }).is_valid());
	BOOST_TEST(!texture_of(res::tag{ "res://pictures/bare.png" }).is_valid());

	test_util::fake_catalog source;
	source.add("pictures/rock.png", 2, "texture");
	source.add("pictures/rock.txm.desc", 2, "desc", "texture_2d_desc");
	source.add("pictures/moss.png", 2, "texture");
	source.add("pictures/bare.png", 2, "texture");
	const auto lookup = [this](const res::tag& picture) { return texture_of(picture); };

	const edt::picker::texture_choice rock = edt::picker::choose_texture("pictures/rock.png", &source, lookup);
	BOOST_TEST(rock.answer.fits());
	BOOST_TEST((rock.value == json::value("res://pictures/rock.txm.desc")));
	for (const char* refused : { "pictures/moss.png", "pictures/bare.png" }) {
		BOOST_TEST_CONTEXT(refused) {
			const edt::picker::texture_choice choice = edt::picker::choose_texture(refused, &source, lookup);
			BOOST_TEST((choice.answer.outcome == edt::picker::verdict::result::rejected));
			BOOST_TEST(choice.answer.reason == "Create Texture first");
		}
	}
	// The picker wrote nothing.
	BOOST_TEST(!fs::exists(res_root / "pictures" / "bare.txm.desc"));
}

BOOST_AUTO_TEST_CASE(ADescOfAnotherTypeBesideThePicture_IsNotItsTexture)
{
	put("pictures/leaf.png", "not decoded here");
	put("pictures/leaf.txm.desc", R"({"__type":"material_desc","__version":3,"data":"res://pictures/leaf.png"})");
	BOOST_TEST(!texture_of(res::tag{ "res://pictures/leaf.png" }).is_valid());
}

// A failed thumbnail load is not tried again (each try logs an error) until the slot names another texture or the asset
// list moves.
BOOST_AUTO_TEST_CASE(AFailedThumbnail_IsNotTriedAgain_UntilTheTextOrTheRevisionChanges)
{
	edt::thumbnail_attempts attempts;
	BOOST_TEST(attempts.may_try(0, "res://broken.txm.desc", 1));
	attempts.fail(0, "res://broken.txm.desc", 1);
	BOOST_TEST(!attempts.may_try(0, "res://broken.txm.desc", 1));
	BOOST_TEST(!attempts.may_try(0, "res://broken.txm.desc", 1));
	BOOST_TEST(attempts.may_try(1, "res://broken.txm.desc", 1));
	BOOST_TEST(attempts.may_try(0, "res://other.txm.desc", 1));
	BOOST_TEST(attempts.may_try(0, "res://broken.txm.desc", 2));
	attempts.fail(0, "res://broken.txm.desc", 2);
	BOOST_TEST(!attempts.may_try(0, "res://broken.txm.desc", 2));
}

BOOST_AUTO_TEST_CASE(ASlot_IsWrittenAtItsPlace_UndoneAsOneRecord_AndSavedAsMaterialDescReadsIt)
{
	put("textures/spec.txm.desc", R"({"__type":"texture_2d_desc","__parent":"res://base_texture.desc"})");
	const res::tag tag = put("m.desc", k_plain_material);
	edt::data_document& data = open(tag);
	edt::texture_slot_model slots(data);
	BOOST_TEST(slots.state(slot(1)).value.is_null());

	BOOST_REQUIRE(slots.set(slot(1), json::string("res://textures/spec.txm.desc")));
	BOOST_TEST((own_samplers(data) == list({ nullptr, "res://textures/spec.txm.desc" })));
	BOOST_TEST(!data.has_pending_edit());
	const std::optional<edt::history_entry> entry = data.next_undo_entry();
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(entry->label == "Set Specular texture");
	const edt::texture_slot_state state = slots.state(slot(1));
	BOOST_TEST(state.text == "res://textures/spec.txm.desc");
	BOOST_TEST(!state.inherited);
	// The same texture again changes nothing.
	BOOST_TEST(!slots.set(slot(1), json::string("res://textures/spec.txm.desc")));

	BOOST_REQUIRE(data.undo());
	BOOST_TEST(own_samplers(data).is_null());
	BOOST_TEST(!data.is_dirty());
	BOOST_REQUIRE(data.redo());
	BOOST_TEST((own_samplers(data) == list({ nullptr, "res://textures/spec.txm.desc" })));

	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const std::shared_ptr<scn::material_desc> material = load<scn::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_REQUIRE(material->samplers_textures.size() == 2u);
	BOOST_TEST(!material->samplers_textures[0].is_valid());
	BOOST_TEST(material->samplers_textures[1].view() == "res://textures/spec.txm.desc");
}

// #1929: the picker gives a file with an ID as {guid, path}; such a material could not be saved.
BOOST_AUTO_TEST_CASE(ATexturePickedInTheWindow_IsSaved_AndReadAgain)
{
	constexpr std::string_view guid = "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f";
	constexpr std::string_view path = "res://textures/checker.png.txm.desc";
	put("textures/checker.png.txm.desc", R"({"__type":"texture_2d_desc","__parent":"res://base_texture.desc"})");
	const res::tag tag = put("cube.mat.desc", k_plain_material);
	const auto index = std::make_shared<test_util::asset_ids_index>();
	index->hold(guid, path);
	const test_util::asset_index_scope ids(*rs, index);
	test_util::fake_catalog catalog;
	catalog.add("textures/checker.png.txm.desc", 1, "texture", "texture_2d_desc");
	catalog.records.back().id = res::asset_id_from_text(guid);

	{
		edt::data_document& data = open(tag);
		edt::texture_slot_model slots(data);
		const json::value picked = edt::picker::reference_value(catalog.records.back());
		BOOST_REQUIRE(picked.is_object());
		BOOST_REQUIRE(slots.set(slot(0), picked));
		const edt::save_result saved = data.save();
		BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
		BOOST_TEST(!data.is_dirty());
	}

	edt::data_document& again = open(tag);
	const edt::texture_slot_state state = edt::texture_slot_model(again).state(slot(0));
	BOOST_TEST(state.text == path);
	BOOST_REQUIRE(state.value.is_object());
	BOOST_TEST(std::string_view(state.value.as_object().at("guid").as_string()) == guid);
	const std::shared_ptr<scn::material_desc> material = load<scn::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_REQUIRE(material->samplers_textures.size() == 1u);
	BOOST_TEST(material->samplers_textures[0].view() == path);
}

BOOST_AUTO_TEST_CASE(AHoleStaysNull_TheEmptyEndIsTrimmed_AndClearingTheLastSlotLeavesAValidMaterial)
{
	const res::tag tag = put("m.desc", k_plain_material);
	edt::data_document& data = open(tag);
	edt::texture_slot_model slots(data);

	BOOST_REQUIRE(slots.set(slot(2), json::string("res://n.txm.desc")));
	BOOST_TEST((own_samplers(data) == list({ nullptr, nullptr, "res://n.txm.desc" })));
	BOOST_REQUIRE(slots.set(slot(0), json::string("res://d.txm.desc")));
	BOOST_TEST((own_samplers(data) == list({ "res://d.txm.desc", nullptr, "res://n.txm.desc" })));

	BOOST_REQUIRE(slots.clear(slot(2)));
	BOOST_TEST((own_samplers(data) == list({ "res://d.txm.desc" })));
	BOOST_REQUIRE(data.next_undo_entry().has_value());
	BOOST_TEST(data.next_undo_entry()->label == "Clear Normal texture");
	BOOST_TEST(!slots.clear(slot(2)));

	BOOST_REQUIRE(slots.clear(slot(0)));
	const json::value left = own_samplers(data);
	BOOST_TEST((left.is_null() || left == json::value(json::array{})));
	BOOST_TEST(data.next_undo_entry()->label == "Clear Diffuse texture");

	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const std::shared_ptr<scn::material_desc> material = load<scn::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_TEST(material->samplers_textures.empty());
}

// An inherited list shows as inherited; a change writes the material's own list, also when it empties a slot.
BOOST_AUTO_TEST_CASE(AParentsSlots_AreInherited_AndAClearWritesTheOwnList)
{
	write(lower, "parent.desc", R"({"__type":"material_desc","__version":3,"samplers":["res://p.txm.desc"]})");
	edt::data_document& data = open(put("child.desc", R"({"__type":"material_desc","__version":3,"__parent":"res://parent.desc"})"));
	edt::texture_slot_model slots(data);
	const edt::texture_slot_state inherited = slots.state(slot(0));
	BOOST_TEST(inherited.text == "res://p.txm.desc");
	BOOST_TEST(inherited.inherited);

	BOOST_REQUIRE(slots.clear(slot(0)));
	BOOST_TEST((own_samplers(data) == json::value(json::array{})));
	BOOST_TEST(slots.state(slot(0)).value.is_null());
	BOOST_TEST(!slots.state(slot(0)).inherited);

	// Undoing the clear brings the parent's list back: no own list.
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(own_samplers(data).is_null());
	BOOST_TEST(slots.state(slot(0)).inherited);
	BOOST_REQUIRE(data.redo());
	BOOST_TEST((own_samplers(data) == json::value(json::array{})));

	// Setting it back to the parent's list leaves no own list.
	BOOST_REQUIRE(slots.set(slot(0), json::string("res://p.txm.desc")));
	BOOST_TEST(own_samplers(data).is_null());
}

// #1623: the uv rects are parallel to the slots, so a change of the list changes them with it.
BOOST_AUTO_TEST_CASE(UvRectsAfterClear_ResetTheSlots_AndLeaveNonePastTheList)
{
	const json::value rects = json::parse("[[0,0,0.5,0.5],[0.5,0,0.5,0.5],[0,0.5,0.5,0.5]]");
	const auto after = [&](std::size_t index, std::size_t slots) { return json::value(edt::uv_rects_after_clear(rects, index, slots)); };
	BOOST_TEST(desc::json_equal(after(1, 3), json::parse("[[0,0,0.5,0.5],[0,0,1,1],[0,0.5,0.5,0.5]]")));
	BOOST_TEST(desc::json_equal(after(2, 2), json::parse("[[0,0,0.5,0.5],[0.5,0,0.5,0.5]]")));
	// The cut goes past a hole the clear left at the end.
	BOOST_TEST(desc::json_equal(after(2, 1), json::parse("[[0,0,0.5,0.5]]")));
	BOOST_TEST(edt::uv_rects_after_clear(rects, 0, 0).empty());
	BOOST_TEST(edt::uv_rects_after_clear(json::parse("[[0,0,0.5,0.5]]"), 0, 2).empty());
	BOOST_TEST(edt::uv_rects_after_clear(json::value{}, 0, 2).empty());
}

BOOST_AUTO_TEST_CASE(ClearingASlot_ClearsItsUvRect_InTheSameRecord_AndAnotherTextureKeepsIt)
{
	const res::tag tag = put("m.desc", R"({"__type":"material_desc","__version":3,
		"samplers":["res://d.txm.desc","res://s.txm.desc","res://n.txm.desc"],
		"sampler_uv_rects":[[0,0,0.5,0.5],[0.5,0,0.5,0.5],[0,0.5,0.5,0.5]]})");
	edt::data_document& data = open(tag);
	edt::texture_slot_model slots(data);
	const json::value before = own_rects(data);

	BOOST_REQUIRE(slots.set(slot(1), json::string("res://other.txm.desc")));
	BOOST_TEST(own_rects(data) == before);

	BOOST_REQUIRE(slots.clear(slot(1)));
	BOOST_TEST(desc::json_equal(own_rects(data), json::parse("[[0,0,0.5,0.5],[0,0,1,1],[0,0.5,0.5,0.5]]")));
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(own_rects(data) == before);
	BOOST_REQUIRE(data.redo());

	// Slot 1 is a hole: clearing the last slot cuts both lists to the first.
	BOOST_REQUIRE(slots.clear(slot(2)));
	BOOST_TEST((own_samplers(data) == list({ "res://d.txm.desc" })));
	BOOST_TEST(desc::json_equal(own_rects(data), json::parse("[[0,0,0.5,0.5]]")));

	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const std::shared_ptr<scn::material_desc> material = load<scn::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_TEST(material->samplers_textures.size() == 1u);
	BOOST_TEST(material->sampler_uv_rects.size() == 1u);

	BOOST_REQUIRE(slots.clear(slot(0)));
	BOOST_TEST(!data.own().contains("sampler_uv_rects"));
}

// A rect written by hand for a slot without a texture: Clear takes it away though the list of textures stays as it was.
BOOST_AUTO_TEST_CASE(ClearingAnEmptySlot_ClearsTheRectLeftThere)
{
	edt::data_document& data = open(put("m.desc", R"({"__type":"material_desc","__version":3,
		"samplers":["res://d.txm.desc",null,"res://n.txm.desc"],"sampler_uv_rects":[[0,0,0.5,0.5],[0.5,0,0.5,0.5]]})"));
	edt::texture_slot_model slots(data);
	const json::value textures = own_samplers(data);

	BOOST_REQUIRE(slots.clear(slot(1)));
	BOOST_TEST(own_samplers(data) == textures);
	BOOST_TEST(desc::json_equal(own_rects(data), json::parse("[[0,0,0.5,0.5]]")));
	BOOST_TEST(!slots.clear(slot(1)));
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(desc::json_equal(own_rects(data), json::parse("[[0,0,0.5,0.5],[0.5,0,0.5,0.5]]")));
}

// The fields above the slots show both lists as JSON: a save refuses what the loader would, and the file stays.
BOOST_AUTO_TEST_CASE(ASave_RefusesMoreUvRectsThanSamplers_AlsoTheParents)
{
	write(lower, "atlas.desc", R"({"__type":"material_desc","__version":3,"samplers":["res://p.txm.desc","res://q.txm.desc"],
		"sampler_uv_rects":[[0,0,0.5,1],[0.5,0,0.5,1]]})");
	const res::tag tag = put("child.desc", R"({"__type":"material_desc","__version":3,"__parent":"res://atlas.desc"})");
	edt::data_document& data = open(tag);
	const auto set = [&](const char* key, const char* text) {
		BOOST_REQUIRE(data.edit([&](json::value& shown) {
			shown.as_object()[key] = json::parse(text);
			return true;
		}));
	};
	set("samplers", R"(["res://p.txm.desc"])");
	const edt::save_result inherited = data.save();
	BOOST_TEST(!inherited.saved);
	BOOST_TEST(inherited.error.find("the parent 'res://atlas.desc' gives 2 uv rects") != std::string::npos, inherited.error);
	BOOST_TEST(load<scn::material_desc>(tag)->samplers_textures.size() == 2u);

	set("sampler_uv_rects", "[[0,0,0.5,1],[0,0,0.25,1]]");
	const edt::save_result own = data.save();
	BOOST_TEST(!own.saved);
	BOOST_TEST(own.error.find("2 uv rects for 1 samplers") != std::string::npos, own.error);

	set("sampler_uv_rects", "[[0,0,0.5,1]]");
	const edt::save_result saved = data.save();
	BOOST_TEST(saved.saved, saved.error);
}

// Over a parent with rects the child says it has none, or the parent's would be longer than its list.
BOOST_AUTO_TEST_CASE(ClearingAnInheritedSlot_TakesTheParentsUvRectsAway_AndTheMaterialLoads)
{
	write(lower, "atlas.desc", R"({"__type":"material_desc","__version":3,"samplers":["res://p.txm.desc"],"sampler_uv_rects":[[0.5,0,0.5,1]]})");
	const res::tag tag = put("child.desc", R"({"__type":"material_desc","__version":3,"__parent":"res://atlas.desc"})");
	edt::data_document& data = open(tag);
	edt::texture_slot_model slots(data);

	BOOST_REQUIRE(slots.clear(slot(0)));
	BOOST_REQUIRE(data.own().contains("sampler_uv_rects"));
	BOOST_TEST(own_rects(data).is_null());

	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const std::shared_ptr<scn::material_desc> material = load<scn::material_desc>(tag);
	BOOST_REQUIRE(material);
	BOOST_TEST(material->samplers_textures.empty());
	BOOST_TEST(material->sampler_uv_rects.empty());

	// The parent's texture again: its list and its rects are inherited again.
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(!data.own().contains("sampler_uv_rects"));
	BOOST_TEST(!data.own().contains("samplers"));
}

// #1441: without the define the scene shader does not read the map, and the texture "is there but not drawn".
BOOST_AUTO_TEST_CASE(ATextureSetIntoASlot_TurnsItsDefineOnOnce_AndAnUndoTakesBothBack)
{
	use_engine_shaders();
	edt::data_document& data = open(put("lit.desc", k_scene_material));
	window_slots material(data, services);

	BOOST_REQUIRE(material.slots.set(slot(0), json::string("res://d.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "USE_TXM_AS_DIFFUSE" })));
	BOOST_REQUIRE(data.next_undo_entry().has_value());
	BOOST_TEST(data.next_undo_entry()->label == "Set Diffuse texture");
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(own_defines(data).is_null());
	BOOST_TEST(own_samplers(data).is_null());
	BOOST_TEST(!data.is_dirty());
	BOOST_REQUIRE(data.redo());

	// Another texture in the slot: the define is there once.
	BOOST_REQUIRE(material.slots.set(slot(0), json::string("res://other.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "USE_TXM_AS_DIFFUSE" })));
	BOOST_REQUIRE(material.slots.set(slot(1), json::string("res://s.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "USE_TXM_AS_DIFFUSE", "USE_SPECULAR_MAP" })));

	BOOST_REQUIRE(material.slots.clear(slot(0)));
	BOOST_TEST((own_defines(data) == list({ "USE_SPECULAR_MAP" })));
	BOOST_REQUIRE(data.undo());
	BOOST_TEST((own_defines(data) == list({ "USE_TXM_AS_DIFFUSE", "USE_SPECULAR_MAP" })));
	BOOST_TEST((own_samplers(data) == list({ "res://other.txm.desc", "res://s.txm.desc" })));

	BOOST_REQUIRE(material.slots.clear(slot(0)));
	BOOST_REQUIRE(material.slots.clear(slot(1)));
	BOOST_TEST(own_defines(data).is_null());
}

// A material made before, or by hand: the texture is in the slot and the define is off. Picking the texture again shows it.
BOOST_AUTO_TEST_CASE(TheSameTexturePickedAgain_TurnsAMissingDefineOn)
{
	use_engine_shaders();
	edt::data_document& data = open(put("lit.desc",
		R"({"__type":"material_desc","__version":3,"shader":"res://shaders/scene.shader.desc","samplers":["res://d.txm.desc"],"defines":["LIGHTS_ENABLED"]})"));
	window_slots material(data, services);

	BOOST_REQUIRE(material.slots.set(slot(0), json::string("res://d.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE" })));
	BOOST_TEST(!material.slots.set(slot(0), json::string("res://d.txm.desc")));
}

// A mesh without tangents has no normal under USE_NORMAL_MAP, and the material does not know its meshes.
BOOST_AUTO_TEST_CASE(TheNormalSlot_LeavesItsDefineToThePerson)
{
	use_engine_shaders();
	edt::data_document& data = open(put("lit.desc", k_scene_material));
	window_slots material(data, services);
	BOOST_REQUIRE(material.window.shader_tests("USE_NORMAL_MAP"));

	BOOST_REQUIRE(material.slots.set(slot(2), json::string("res://n.txm.desc")));
	BOOST_TEST(own_defines(data).is_null());
	BOOST_REQUIRE(material.window.toggle("USE_NORMAL_MAP"));
	BOOST_REQUIRE(material.slots.clear(slot(2)));
	BOOST_TEST((own_defines(data) == list({ "USE_NORMAL_MAP" })));
}

BOOST_AUTO_TEST_CASE(ADefineOfTheParent_IsNotWrittenAgain_AndAClearedSlotOverridesIt)
{
	use_engine_shaders();
	write(lower, "parent.desc", R"({"__type":"material_desc","__version":3,"shader":"res://shaders/scene.shader.desc",
		"samplers":["res://p.txm.desc"],"defines":["USE_TXM_AS_DIFFUSE","LIGHTS_ENABLED"]})");
	const res::tag tag = put("child.desc", R"({"__type":"material_desc","__version":3,"__parent":"res://parent.desc"})");
	edt::data_document& data = open(tag);
	window_slots material(data, services);

	BOOST_REQUIRE(material.slots.set(slot(0), json::string("res://own.txm.desc")));
	BOOST_TEST(!data.own().contains("defines"));

	// The empty slot would be drawn as a placeholder: the child's own list leaves the parent's define out, as the Defines table does.
	BOOST_REQUIRE(material.slots.clear(slot(0)));
	BOOST_TEST((own_defines(data) == list({ "LIGHTS_ENABLED" })));
	const std::vector<edt::define_row> rows = material.window.rows();
	const auto row = std::ranges::find(rows, std::string{ "USE_TXM_AS_DIFFUSE" }, &edt::define_row::name);
	BOOST_REQUIRE(row != rows.end());
	BOOST_TEST((row->state == edt::define_state::off));
	BOOST_TEST(row->inherited);

	// A texture again: the define comes from the parent again.
	BOOST_REQUIRE(material.slots.set(slot(0), json::string("res://own.txm.desc")));
	BOOST_TEST(!data.own().contains("defines"));
	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const std::shared_ptr<scn::material_desc> loaded = load<scn::material_desc>(tag);
	BOOST_REQUIRE(loaded);
	BOOST_TEST((loaded->defines == std::vector<std::string>{ "USE_TXM_AS_DIFFUSE", "LIGHTS_ENABLED" }));
}

BOOST_AUTO_TEST_CASE(AShaderThatDoesNotTestTheDefines_GetsNone)
{
	put("shaders/own.vert", "#version 450\nvoid main() {}\n");
	put("shaders/own.frag", "#version 450\n// #ifdef USE_TXM_AS_DIFFUSE\nvoid main() {}\n");
	put("shaders/own.shader.desc", R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/own.vert",
		"fragment":"res://shaders/own.frag","samplers":[{"slot":0,"name":"mask"}]})");
	edt::data_document& data = open(put("own.desc",
		R"({"__type":"material_desc","__version":3,"shader":"res://shaders/own.shader.desc","defines":["USE_SPECULAR_MAP"]})"));
	window_slots material(data, services);
	const std::vector<edt::texture_slot> slots = material.slots.slots(material.window.program().get());
	BOOST_REQUIRE(slots.size() == 1u);
	BOOST_TEST(slots.front().name == "mask");

	BOOST_REQUIRE(material.slots.set(slots.front(), json::string("res://m.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "USE_SPECULAR_MAP" })));
	BOOST_REQUIRE(material.slots.clear(slots.front()));
	BOOST_TEST((own_defines(data) == list({ "USE_SPECULAR_MAP" })));
}

// #2044: the define of a slot is the one its shader declares; the rest of the material's defines stay.
BOOST_AUTO_TEST_CASE(ADefineTheShaderDeclares_FollowsItsSlot)
{
	put("shaders/own.vert", "#version 450\nvoid main() {}\n");
	put("shaders/own.frag", "#version 450\n#ifdef USE_GLOW_MAP\n#endif\n#ifdef USE_TXM_AS_DIFFUSE\n#endif\nvoid main() {}\n");
	put("shaders/own.shader.desc", R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/own.vert",
		"fragment":"res://shaders/own.frag","samplers":[{"slot":0,"name":"base"},{"slot":4,"name":"glow","define":"USE_GLOW_MAP"}]})");
	edt::data_document& data = open(put("own.desc",
		R"({"__type":"material_desc","__version":3,"shader":"res://shaders/own.shader.desc","defines":["LIGHTS_ENABLED"]})"));
	window_slots material(data, services);
	const std::vector<edt::texture_slot> slots = material.slots.slots(material.window.program().get());
	BOOST_REQUIRE(slots.size() == 2u);
	BOOST_TEST(slots[1].index == 4u);

	BOOST_REQUIRE(material.slots.set(slots[1], json::string("res://g.txm.desc")));
	BOOST_TEST((own_samplers(data) == list({ nullptr, nullptr, nullptr, nullptr, "res://g.txm.desc" })));
	BOOST_TEST((own_defines(data) == list({ "LIGHTS_ENABLED", "USE_GLOW_MAP" })));
	BOOST_REQUIRE(material.slots.clear(slots[1]));
	BOOST_TEST((own_defines(data) == list({ "LIGHTS_ENABLED" })));
	// A sampler that names none has the one it had before the key.
	BOOST_REQUIRE(material.slots.set(slots[0], json::string("res://b.txm.desc")));
	BOOST_TEST((own_defines(data) == list({ "LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE" })));
}

// A field edit still pending (a widget let go of later) is a record of its own, before the slot's.
BOOST_AUTO_TEST_CASE(APendingFieldEdit_AndASlotClick_AreTwoRecords)
{
	edt::data_document& data = open(put("m.desc", k_plain_material));
	edt::texture_slot_model slots(data);
	BOOST_REQUIRE(data.edit([](json::value& shown) {
		shown.as_object()["queue"] = "transparent";
		return true;
	}));
	BOOST_REQUIRE(data.has_pending_edit());
	BOOST_REQUIRE(slots.set(slot(0), json::string("res://d.txm.desc")));
	BOOST_REQUIRE(data.next_undo_entry().has_value());
	BOOST_TEST(data.next_undo_entry()->label == "Set Diffuse texture");
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(own_samplers(data).is_null());
	BOOST_TEST((data.own().at("queue") == json::value("transparent")));
	BOOST_REQUIRE(data.next_undo_entry().has_value());
	BOOST_TEST(data.next_undo_entry()->label != "Set Diffuse texture");
	BOOST_REQUIRE(data.undo());
	BOOST_TEST(!data.is_dirty());
}

// #2044: the metal/rough shader reads the base colour map under another name than phong.
BOOST_AUTO_TEST_CASE(AChangedShader_ReadsTheMapsTheMaterialHolds_InTheSameRecord)
{
	use_engine_shaders();
	edt::data_document& data = open(put("m.desc",
		R"({"__type":"material_desc","__version":3,"shader":"res://shaders/scene.shader.desc","samplers":["res://d.txm.desc"],"defines":["USE_TXM_AS_DIFFUSE","USE_NORMAL_MAP"]})"));
	edt::material_window_model window(data, services);
	const auto use_shader = [&](const char* shader) {
		BOOST_REQUIRE(data.edit([shader](json::value& shown) {
			shown.as_object()["shader"] = shader;
			return true;
		}));
		data.commit_pending();
	};
	const auto defines = [&] {
		const json::value shown = data.shown();
		std::vector<std::string> names;
		for (const json::value& name : shown.as_object().at("defines").as_array()) names.emplace_back(name.as_string());
		std::ranges::sort(names);
		return names;
	};

	use_shader("res://shaders/pbr.shader.desc");
	BOOST_TEST((defines() == std::vector<std::string>{ "USE_BASE_COLOR_MAP", "USE_NORMAL_MAP" }));
	BOOST_REQUIRE(data.undo());
	BOOST_TEST((defines() == std::vector<std::string>{ "USE_NORMAL_MAP", "USE_TXM_AS_DIFFUSE" }));
	BOOST_TEST(!data.is_dirty());

	BOOST_REQUIRE(data.redo());
	use_shader("res://shaders/scene.shader.desc");
	BOOST_TEST((defines() == std::vector<std::string>{ "USE_NORMAL_MAP", "USE_TXM_AS_DIFFUSE" }));
}

BOOST_AUTO_TEST_SUITE_END()
