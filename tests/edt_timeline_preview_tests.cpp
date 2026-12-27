#include <boost/test/unit_test.hpp>
#include "test_import_record.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_imported_clip.h"
#include "edt_clip_choice.h"
#include "edt_level_controller.h"
#include "gizmo/edt_transform_gizmo.hpp"
#include "edt_timeline_window_panel.h"
#include "edt_data_document.h"
#include "edt_node_patch.h"
#include "edt_scene_commands.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_timeline_node_preview.h"
#include "edt_timeline_targets.h"
#include "edt_timeline_edit.h"
#include "edt_world_controller.h"
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <snk/desc/desc_float_text.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_timeline_fields.h>
#include <snk/common/eng_transform_3d.hpp>
#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// timeline.preview (#1539): the editor's preview of a node's timeline player is a switch of the live world only. It is
// refused in Play, makes no undo step, leaves the level clean, and the level file never holds it.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr std::uint64_t k_card = 0xa3;
constexpr std::uint64_t k_crate = 0xa2;

struct turning
{
	glm::quat turn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
};
BOOST_DESCRIBE_STRUCT(turning, (), (turn))

struct world_setting
{
	float strength = 2.0f;
};
BOOST_DESCRIBE_STRUCT(world_setting, (), (strength))

// The node object with this "__id" anywhere in a level file, null when there is none.
const json::object* node_in(const json::value& value, std::string_view id)
{
	if (const json::object* object = value.if_object()) {
		if (const json::value* own = object->if_contains("__id"); own && own->is_string() && own->as_string() == id) return object;
		for (const auto& entry : *object) {
			if (const json::object* found = node_in(entry.value(), id)) return found;
		}
	} else if (const json::array* array = value.if_array()) {
		for (const json::value& item : *array) {
			if (const json::object* found = node_in(item, id)) return found;
		}
	}
	return nullptr;
}

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

struct preview_fixture : test_util::scene_env
{
	preview_fixture()
	{
		fs::create_directories(content);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ content },
			res::mount_access::read_write, res::write_policy::allow_all());
		std::ofstream(content / "flip.anim.desc", std::ios::binary) << R"({"__type":"timeline_desc","duration":1.0,"wrap":"once","tracks":[
			{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})";
		std::ofstream(content / "marked.anim.desc", std::ios::binary) << R"({"__type":"timeline_desc","duration":1.0,"wrap":"loop","tracks":[
			{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}],
			"events":[{"time":0.0,"name":"start"},{"time":0.5,"name":"half"},{"time":1.0,"name":"end"}]})";

		hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
		mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
		services.ctx_manager = mgr;
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		services.base_sfactory = &sf;
		state.set_save_handlers([this] { return level_ctrl.quick_save_level(); }, [this](const res::tag& to) {
			return level_ctrl.save_level_as(std::string(to.relative()));
		});
		registrations = edt::register_scene_commands(commands, { documents, selection, services, nullptr });
		catalog.emplace();
		scn::register_engine_components(*catalog);
	}

	~preview_fixture()
	{
		registrations.clear();
		documents.shutdown();
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	// A level with the card's player (the clip moves the card along x) and a crate without one, saved as levels/a.desc.
	// The world runs scn::timeline unless `timeline` is false; `instance` adds a node instancing a prefab whose node has a
	// player of its own. The systems are not registered here: the frames are run by hand.
	void open_level(bool timeline = true, bool instance = false, std::string_view card_children = {})
	{
		std::ofstream(content / "card.prefab.desc", std::ios::binary) << R"({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000c1","name":"Face","components":{"player":{"__type":"timeline_player_desc","clip":"res://flip.anim.desc"}}},
			{"__id":"00000000000000c2","name":"Back"}]})";
		std::string text = R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
			{"__type":"world_desc","__version":5,"name":"w0","systems":SYSTEMS,"children":[
				{"__id":"00000000000000a2","name":"Crate"},
				{"__id":"00000000000000a3","name":"Card","components":{"player":{"__type":"timeline_player_desc","clip":"res://flip.anim.desc"}}}INSTANCE]}]})";
		const std::string systems = timeline ? R"(["scn::timeline","scn::timeline_trs"])" : "[]";
		text.replace(text.find("SYSTEMS"), 7, systems);
		const std::string inst = instance
			? R"(,{"__id":"00000000000000a4","name":"Inst","components":{"inst":{"__type":"prefab_desc","__parent":"res://card.prefab.desc"}}})"
			: "";
		text.replace(text.find("INSTANCE"), 8, inst);
		if (!card_children.empty()) {
			const std::string_view card = R"("name":"Card",)";
			text.insert(text.find(card) + card.size(), R"("children":[)" + std::string(card_children) + "],");
		}
		const res::tag tag = put("lv.desc", text);
		state.editor_tag = tag;
		auto handle = rs->require_sync<scn::level_desc>(tag);
		BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
		BOOST_REQUIRE(state.has_active_world());
		clip = rs->require_sync<scn::timeline_desc>(res::tag::make("flip.anim.desc"));
		BOOST_REQUIRE(clip.is_ready());
		state.commit("edit", edt::commit_mode::state_only);
		BOOST_REQUIRE(level_ctrl.save_level_as("levels/a.desc"));
		BOOST_REQUIRE(!state.is_dirty());
		// A world of a game layer has the layer's services; attach() would swap them for the base ones.
		if (!mgr->game_layer()) attach();
	}

	// What "+ Track" offers is read from the game layer's catalog; before open_level, whose worlds are the layer's.
	void use_game_layer()
	{
		scn::register_engine_components(mgr->catalog());
		mgr->set_game_layer(&mgr->create_layer());
	}

	void attach()
	{
		scn::attach_timeline_services(world(), { &*catalog, rs.get(), descs.get(), nullptr });
	}

	entt::registry& world() { return mgr->level_set().get("w0").state(); }
	entt::entity entity(std::uint64_t id) { return scn::node_index::get(world()).find(std::vector<std::uint64_t>{ id }); }

	// One frame of the players in Edit.
	void frame(float dt = 0.25f)
	{
		scn::timeline_frame step;
		step.dt = dt;
		step.unscaled_dt = dt;
		step.editing = true;
		scn::timeline_frame_output out;
		scn::update_timeline_players(world(), step, out);
		BOOST_TEST(out.events.empty());
	}

	cmd::result preview(std::uint64_t id, bool on, cmd::origin from = cmd::origin::agent("s1"))
	{
		return preview_path({ id }, on, from);
	}

	cmd::result preview_path(const std::vector<std::uint64_t>& path, bool on, cmd::origin from = cmd::origin::agent("s1"))
	{
		std::string ids;
		for (const std::uint64_t id : path) ids += (ids.empty() ? "\"" : ",\"") + desc::format_node_id(id) + "\"";
		const std::string args = std::string(R"({"ref":{"context":"w0","path":[)") + ids + R"(]},"on":)" + (on ? "true" : "false") + "}";
		return commands.invoke("timeline.preview", json::parse(args), from);
	}

	cmd::result preview_clip(std::uint64_t id, std::string_view tag, bool on = true)
	{
		const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(id) + R"("]},"on":)"
			+ (on ? "true" : "false") + R"(,"clip":")" + std::string(tag) + R"("})";
		return commands.invoke("timeline.preview", json::parse(args), cmd::origin::agent("s1"));
	}

	// One frame in Edit, and what it sent: a held preview sends no event and no finish.
	scn::timeline_frame_output frame_out(float dt = 0.25f)
	{
		scn::timeline_frame step;
		step.dt = dt;
		step.unscaled_dt = dt;
		step.editing = true;
		scn::timeline_frame_output out;
		scn::update_timeline_players(world(), step, out);
		return out;
	}

	cmd::result preview_at(std::uint64_t id, double time)
	{
		const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(id) + R"("]},"on":true,"time":)"
			+ std::to_string(time) + "}";
		return commands.invoke("timeline.preview", json::parse(args), cmd::origin::agent("s1"));
	}

	float held_x(std::uint64_t id)
	{
		BOOST_REQUIRE(world().all_of<scn::animated_trs>(entity(id)));
		return world().get<scn::animated_trs>(entity(id)).position.x;
	}

	// The frames run without pumping loads: the clip is held loaded here, as open_level holds flip.anim.desc.
	void use_clip(std::uint64_t id, std::string_view clip)
	{
		other_clip = rs->require_sync<scn::timeline_desc>(res::tag::make(clip));
		BOOST_REQUIRE(other_clip.is_ready());
		world().patch<scn::timeline_player>(entity(id), [&](scn::timeline_player& player) { player.clip = other_clip.get_tag(); });
	}

	std::size_t end_finished() { return edt::end_finished_previews(mgr->level_set()); }

	std::string saved() const { return read_file(content / "levels" / "a.desc"); }

	// What Save writes now, from a dirty document as a person's Save would.
	std::string save_again()
	{
		state.commit("edit", edt::commit_mode::state_only);
		BOOST_REQUIRE(state.save().saved);
		return saved();
	}

	test_util::temp_dir dir{ "edt_timeline_preview" };
	const fs::path content = dir.path() / "content";
	// Before the worlds: a player that goes when its world does may put back what it wrote through the catalog.
	std::optional<scn::component_catalog> catalog;
	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory sf;
	std::shared_ptr<scn::context_manager> mgr;
	edt::editor_services services;
	edt::editor_events events;
	edt::scene_document state;
	edt::scene_editor scene_ed{ state, services };
	edt::world_controller world_ctrl{ state, services };
	edt::level_controller level_ctrl{ state, services, scene_ed, world_ctrl };
	edt::document_manager documents{ state, events };
	edt::selection_service selection{ events };
	cmd::command_registry commands;
	std::vector<edt::registration> registrations;
	res::res_handle<scn::timeline_desc> clip;
	res::res_handle<scn::timeline_desc> other_clip;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtTimelinePreview, preview_fixture)

// The list of a model's clips beside the Preview toggle (#2017): a choice is the editor's own and reaches the live
// player through timeline.preview.
BOOST_AUTO_TEST_CASE(AModelsClipList_PlaysTheChosenClip_AndChangesNothingOfTheLevel)
{
	open_level();
	const std::string before = saved();
	const auto load = [this](std::string_view file) { return rs->require_sync<scn::timeline_desc>(res::tag::make(file)); };
	world().emplace<scn::animation_collection_component>(entity(0xa3), scn::animation_collection_component{
		{ { "Idle", load("flip.anim.desc") }, { "Broken", {} }, { "Walk", load("marked.anim.desc") } } });

	const std::vector<edt::model_clip> clips = edt::model_clips(world(), entity(0xa3));
	BOOST_REQUIRE(clips.size() == 3u);
	BOOST_TEST(clips[0].name == "Idle");
	BOOST_TEST(clips[1].name == "Broken");
	BOOST_TEST(!clips[1].file.is_valid());
	BOOST_TEST(clips[2].name == "Walk");
	BOOST_TEST(edt::model_clips(world(), entity(0xa2)).empty());

	const std::vector<std::uint64_t> path{ 0xa3 };
	const res::tag own = world().get<scn::timeline_player>(entity(0xa3)).clip;
	edt::clip_choice choice;
	BOOST_TEST(choice.chosen("w0", path, clips, own) == nullptr);
	BOOST_TEST(edt::listed_clip(clips, nullptr, {}, own) == &clips[0]);
	choice.choose("w0", path, "Broken", own);
	BOOST_TEST(choice.chosen("w0", path, clips, own) == nullptr);
	choice.choose("w0", path, "Walk", own);
	BOOST_REQUIRE(choice.chosen("w0", path, clips, own) == &clips[2]);
	BOOST_TEST(choice.chosen("w0", std::vector<std::uint64_t>{ 0xa2 }, clips, own) == nullptr);
	BOOST_TEST(edt::listed_clip(clips, &clips[2], {}, own) == &clips[2]);

	const auto toggle = [&](bool on, const res::tag& file) {
		return commands.invoke("timeline.preview", edt::timeline_preview_args("w0", path, on, file), cmd::origin::ui());
	};
	const auto playing = [&] { return world().get<scn::timeline_player>(entity(0xa3)).clip; };
	const cmd::result on = toggle(true, choice.chosen("w0", path, clips, own)->file);
	BOOST_REQUIRE_MESSAGE(on.ok, on.error);
	BOOST_TEST(playing().view() == "res://marked.anim.desc");
	BOOST_REQUIRE(toggle(true, clips[0].file).ok);
	BOOST_TEST(playing().view() == "res://flip.anim.desc");
	BOOST_TEST(edt::listed_clip(clips, &clips[2], playing(), own) == &clips[0]);
	BOOST_REQUIRE(toggle(true, clips[2].file).ok);
	BOOST_REQUIRE(toggle(false, clips[2].file).ok);
	BOOST_TEST(playing() == own);
	BOOST_TEST(!state.is_dirty());
	BOOST_TEST(save_again() == before);
}

BOOST_AUTO_TEST_CASE(AModelsClipChoice_NamesANamelessClip_AndIsForgottenWithItsLevelOrItsClip)
{
	const std::vector<edt::model_clip> clips{ { "", res::tag{ "res://a.anim.desc" } }, { "Walk", res::tag{ "res://b.anim.desc" } } };
	BOOST_TEST(edt::clip_label(clips[0]) == "(no name)");
	BOOST_TEST(edt::clip_label(clips[1]) == "Walk");

	const std::vector<std::uint64_t> path{ 0xa3 };
	const res::tag own{ "res://a.anim.desc" };
	edt::clip_choice choice;
	choice.level_is("res://a.desc");
	choice.choose("w0", path, "", own);
	BOOST_TEST(choice.chosen("w0", path, clips, own) == &clips[0]);
	choice.choose("w0", path, "Walk", own);
	choice.level_is("res://a.desc");
	BOOST_TEST(choice.chosen("w0", path, clips, own) == &clips[1]);
	choice.level_is("res://b.desc");
	BOOST_TEST(choice.chosen("w0", path, clips, own) == nullptr);

	choice.choose("w0", path, "Walk", own);
	BOOST_TEST(choice.chosen("w0", path, {}, own) == nullptr);
	BOOST_TEST(choice.chosen("w0", path, clips, own) == &clips[1]);
	BOOST_TEST(choice.chosen("w0", path, std::span{ clips }.first(1), own) == nullptr);
	BOOST_TEST(choice.chosen("w0", path, clips, own) == nullptr);

	choice.choose("w0", path, "Walk", own);
	BOOST_TEST(choice.chosen("w0", path, clips, res::tag{ "res://a~copy.anim.desc" }) == nullptr);
	BOOST_TEST(choice.chosen("w0", path, clips, own) == nullptr);
}

BOOST_AUTO_TEST_CASE(ALevelOpens_WithItsPlayerSpawned_AndThePreviewOff)
{
	open_level();
	const entt::entity card = entity(k_card);
	BOOST_REQUIRE(card != entt::null);
	BOOST_REQUIRE(world().all_of<scn::timeline_player>(card));
	const auto& player = world().get<scn::timeline_player>(card);
	BOOST_TEST(player.clip.string() == "res://flip.anim.desc");
	BOOST_TEST(player.playing);
	BOOST_TEST(!player.preview);
	frame();
	BOOST_TEST(!world().all_of<scn::animated_trs>(card));
	BOOST_TEST(saved().find("preview") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(PreviewOn_PlaysInEdit_AndOff_PutsTheNodeBack)
{
	open_level();
	const entt::entity card = entity(k_card);
	world().get<scn::local_transform>(card).local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 7.f, 0.f });

	const cmd::result on = preview(k_card, true);
	BOOST_REQUIRE_MESSAGE(on.ok, on.error);
	BOOST_TEST(on.value.as_object().at("preview").as_bool());
	BOOST_TEST(world().get<scn::timeline_player>(card).preview);
	frame();
	BOOST_TEST(world().all_of<scn::animated_trs>(card));

	BOOST_REQUIRE(preview(k_card, false).ok);
	BOOST_TEST(!world().get<scn::timeline_player>(card).preview);
	frame();
	BOOST_TEST(!world().all_of<scn::animated_trs>(card));
	BOOST_TEST(world().get<scn::local_transform>(card).local[3].y == 7.f);
}

BOOST_AUTO_TEST_CASE(TheCommand_MakesNoUndoStep_AndLeavesTheLevelClean)
{
	open_level();
	const std::size_t records = state.history().size();
	const std::uint64_t generation = state.generation();
	BOOST_REQUIRE(preview(k_card, true).ok);
	BOOST_TEST(!state.is_dirty());
	BOOST_TEST(state.generation() == generation);
	BOOST_TEST(state.history().size() == records);
	BOOST_REQUIRE(preview(k_card, false, cmd::origin::ui()).ok);
	BOOST_TEST(!state.is_dirty());
	BOOST_TEST(state.generation() == generation);
	BOOST_TEST(state.history().size() == records);
}

BOOST_AUTO_TEST_CASE(InPlay_TheCommandIsRefused)
{
	open_level();
	state.set_edits_locked(true);
	const cmd::result refused = preview(k_card, true);
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.code == cmd::codes::busy);
	BOOST_TEST(refused.error.find("Edit only") != std::string::npos);
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_card)).preview);
	state.set_edits_locked(false);
}

BOOST_AUTO_TEST_CASE(ANodeWithoutAPlayer_OrNoNode_IsRefused)
{
	open_level();
	const cmd::result no_player = preview(k_crate, true);
	BOOST_TEST(!no_player.ok);
	BOOST_TEST(no_player.code == cmd::codes::not_found);
	const cmd::result no_node = preview(0xbeef, true);
	BOOST_TEST(!no_node.ok);
	BOOST_TEST(no_node.code == cmd::codes::not_found);
	const cmd::result no_world = commands.invoke("timeline.preview",
		json::parse(R"({"ref":{"context":"nowhere","path":["00000000000000a3"]},"on":true})"), cmd::origin::agent("s1"));
	BOOST_TEST(!no_world.ok);
}

// `time` (PR 5 of #1472): the preview holds the pose of that moment, paused, frame after frame; a later plain start plays
// from the beginning again.
BOOST_AUTO_TEST_CASE(PreviewOnAtATime_HoldsThePoseOfThatMoment)
{
	open_level();
	const entt::entity card = entity(k_card);
	const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(k_card) + R"("]},"on":true,"time":0.5})";
	const cmd::result on = commands.invoke("timeline.preview", json::parse(args), cmd::origin::agent("s1"));
	BOOST_REQUIRE_MESSAGE(on.ok, on.error);
	for (int i = 0; i < 4; ++i) {
		frame();
		const auto& player = world().get<scn::timeline_player>(card);
		BOOST_TEST(player.preview);
		BOOST_TEST(player.paused);
		BOOST_TEST(player.time == 0.5);
		BOOST_REQUIRE(world().all_of<scn::animated_trs>(card));
		BOOST_TEST(world().get<scn::animated_trs>(card).position.x == 2.0f, boost::test_tools::tolerance(1e-5f));
	}
	BOOST_TEST(end_finished() == 0u);

	BOOST_REQUIRE(preview(k_card, true).ok);
	const auto& player = world().get<scn::timeline_player>(card);
	BOOST_TEST(!player.paused);
	BOOST_TEST(player.time == 0.0);
	frame(0.1f);
	frame(0.1f);
	BOOST_REQUIRE(world().all_of<scn::animated_trs>(card));
	BOOST_TEST(world().get<scn::animated_trs>(card).position.x < 1.0f);
	BOOST_TEST(world().get<scn::timeline_player>(card).time > 0.0);
}

// A time past the clip's end holds its end (the clip is 1 s long, x goes 0 -> 4).
BOOST_AUTO_TEST_CASE(ATimePastTheClip_HoldsItsEnd)
{
	open_level();
	const entt::entity card = entity(k_card);
	const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(k_card) + R"("]},"on":true,"time":5})";
	BOOST_REQUIRE(commands.invoke("timeline.preview", json::parse(args), cmd::origin::agent("s1")).ok);
	frame();
	frame();
	BOOST_TEST(world().get<scn::timeline_player>(card).time == 1.0);
	BOOST_REQUIRE(world().all_of<scn::animated_trs>(card));
	BOOST_TEST(world().get<scn::animated_trs>(card).position.x == 4.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(world().get<scn::timeline_player>(card).preview);
}

// The held preview is a playing player on pause: the editor's end_finished_previews (it ends a preview whose player
// stopped) leaves it, and it sends nothing.
BOOST_AUTO_TEST_CASE(ATimeEqualToTheDurationOfAOnceClip_HoldsItsEnd_AndNeverFinishes)
{
	open_level();
	BOOST_REQUIRE(preview_at(k_card, 1.0).ok);
	for (int i = 0; i < 4; ++i) {
		const scn::timeline_frame_output out = frame_out();
		BOOST_TEST(out.events.empty());
		BOOST_TEST(out.finished.empty());
		BOOST_TEST(end_finished() == 0u);
	}
	const auto& player = world().get<scn::timeline_player>(entity(k_card));
	BOOST_TEST((player.playing && player.paused && player.preview));
	BOOST_TEST(player.time == 1.0);
	BOOST_TEST(held_x(k_card) == 4.0f, boost::test_tools::tolerance(1e-5f));
}

// A loop at its duration would be at its start again: past it the preview holds the end pose, not a wrapped one.
BOOST_AUTO_TEST_CASE(ATimePastALoopClip_HoldsItsEndPose_NotAWrappedOne)
{
	open_level();
	use_clip(k_card, "marked.anim.desc");
	BOOST_REQUIRE(preview_at(k_card, 3.5).ok);
	frame();
	frame();
	const auto& player = world().get<scn::timeline_player>(entity(k_card));
	BOOST_TEST(player.time < 1.0);
	BOOST_TEST(player.time > 0.999);
	BOOST_TEST(held_x(k_card) == 4.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(TimeZero_HoldsTheStartPose)
{
	open_level();
	BOOST_REQUIRE(preview_at(k_card, 0.0).ok);
	frame();
	frame();
	const auto& player = world().get<scn::timeline_player>(entity(k_card));
	BOOST_TEST((player.playing && player.paused));
	BOOST_TEST(player.time == 0.0);
	BOOST_TEST(held_x(k_card) == 0.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(ASecondPreviewAtAnotherTime_HoldsTheNewPose)
{
	open_level();
	BOOST_REQUIRE(preview_at(k_card, 0.25).ok);
	frame();
	frame();
	BOOST_TEST(held_x(k_card) == 1.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_REQUIRE(preview_at(k_card, 0.75).ok);
	frame();
	frame();
	const auto& player = world().get<scn::timeline_player>(entity(k_card));
	BOOST_TEST((player.playing && player.paused && player.preview));
	BOOST_TEST(player.time == 0.75);
	BOOST_TEST(held_x(k_card) == 3.0f, boost::test_tools::tolerance(1e-5f));
}

// A clip with markers at 0, 0.5 and 1: holding any of those times, or moving the held time across them, sends none.
BOOST_AUTO_TEST_CASE(AHeldPreview_SendsNoMarkerEvent)
{
	open_level();
	use_clip(k_card, "marked.anim.desc");
	for (const double time : { 0.0, 0.5, 0.75, 0.25, 1.0 }) {
		BOOST_REQUIRE(preview_at(k_card, time).ok);
		for (int i = 0; i < 3; ++i) {
			const scn::timeline_frame_output out = frame_out();
			BOOST_TEST(out.events.empty(), "time " << time);
			BOOST_TEST(out.finished.empty(), "time " << time);
		}
		BOOST_TEST(world().all_of<scn::animated_trs>(entity(k_card)), "time " << time);
	}
	BOOST_TEST(world().get<scn::timeline_player>(entity(k_card)).preview);
}

BOOST_AUTO_TEST_CASE(ATime_WithoutOnOrNotASecondCount_IsRefused)
{
	open_level();
	const std::string ref = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(k_card) + R"("]},)";
	for (const char* rest : { R"("on":false,"time":0.5})", R"("on":true,"time":-1})", R"("on":true,"time":"half"})" }) {
		const cmd::result refused = commands.invoke("timeline.preview", json::parse(ref + rest), cmd::origin::agent("s1"));
		BOOST_TEST(!refused.ok, rest);
		BOOST_TEST((refused.code == cmd::codes::invalid_args), rest);
	}
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_card)).preview);
}

// #1479: a once clip previewed to its end (its player stops in the live world) changes nothing of the level file.
BOOST_AUTO_TEST_CASE(APreviewPlayedToItsEnd_SavesTheSameBytes_WithNoPreviewField)
{
	open_level();
	const std::string before = saved();
	const entt::entity card = entity(k_card);
	BOOST_REQUIRE(preview(k_card, true).ok);
	frame();
	BOOST_TEST(world().all_of<scn::animated_trs>(card));
	BOOST_TEST(save_again() == before);
	for (int i = 0; i < 6; ++i) frame();
	BOOST_TEST(!world().get<scn::timeline_player>(card).playing);
	BOOST_TEST(!world().all_of<scn::animated_trs>(card));
	const std::string after = save_again();
	BOOST_TEST(after == before);
}

// The Inspector's "+ Add Component": the type is offered, the component goes into the node and the edit is committed; the
// player is in the live world, in the saved file and in the level opened again.
BOOST_AUTO_TEST_CASE(SetClipCommand_ChangesThePlayersClip_OrGivesANodeOne_AsOneStepOfUndo)
{
	open_level();
	const auto set_clip = [&](std::uint64_t id) {
		const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(id)
			+ R"("]},"clip":"res://marked.anim.desc"})";
		return commands.invoke("timeline.player.set_clip", json::parse(args), cmd::origin::ui());
	};
	const auto clip_of = [&](std::uint64_t id) { return std::string{ world().get<scn::timeline_player>(entity(id)).clip.view() }; };

	const cmd::result on_card = set_clip(k_card);
	BOOST_REQUIRE_MESSAGE(on_card.ok, on_card.error);
	BOOST_TEST(clip_of(k_card) == "res://marked.anim.desc");
	BOOST_REQUIRE(state.undo());
	BOOST_TEST(clip_of(k_card) == "res://flip.anim.desc");

	const cmd::result on_crate = set_clip(k_crate);
	BOOST_REQUIRE_MESSAGE(on_crate.ok, on_crate.error);
	BOOST_TEST(clip_of(k_crate) == "res://marked.anim.desc");
	BOOST_REQUIRE(state.undo());
	BOOST_TEST(!world().all_of<scn::timeline_player>(entity(k_crate)));
}

BOOST_AUTO_TEST_CASE(SetClipCommand_InsideAnInstance_OverridesItsPlayer_AndRefusesANodeWithoutOne)
{
	open_level(true, true);
	const auto set_clip = [&](std::uint64_t child) {
		const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(0xa4) + R"(",")"
			+ desc::format_node_id(child) + R"("]},"clip":"res://marked.anim.desc"})";
		return commands.invoke("timeline.player.set_clip", json::parse(args), cmd::origin::ui());
	};
	const cmd::result without = set_clip(0xc2);
	BOOST_TEST(!without.ok);
	BOOST_TEST(without.error == "the node has no timeline player: add one in the prefab");
	BOOST_TEST(!state.is_dirty());

	const cmd::result with = set_clip(0xc1);
	BOOST_REQUIRE_MESSAGE(with.ok, with.error);
	BOOST_TEST(state.is_dirty());
	BOOST_REQUIRE(state.undo());
	BOOST_TEST(!state.is_dirty());
}

BOOST_AUTO_TEST_CASE(APlayerAddedInEdit_IsSaved_AndThereWhenTheLevelOpensAgain)
{
	open_level();
	const auto offered = descs->get_component_type_names();
	BOOST_REQUIRE((std::find(offered.begin(), offered.end(), "timeline_player_desc") != offered.end()));

	auto& crate = state.world_descs[0].get_root().children[0];
	BOOST_REQUIRE(crate.node_id == k_crate);
	scn::prefab_desc::prefab_comp_node added;
	added.type_name = "timeline_player_desc";
	crate.components["timeline_player_desc"] = std::move(added);
	state.commit("Add component");
	BOOST_TEST(state.is_dirty());
	BOOST_REQUIRE(world().all_of<scn::timeline_player>(entity(k_crate)));
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_crate)).preview);
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(saved().find("\"timeline_player_desc\"") != std::string::npos);

	auto reopened = rs->require_sync<scn::level_desc>(res::tag::make("levels/a.desc"));
	BOOST_REQUIRE(reopened.is_ready());
	state.editor_tag = reopened.get_tag();
	BOOST_REQUIRE(level_ctrl.finish_level_load(reopened));
	const auto& again = state.world_descs[0].get_root().children[0];
	BOOST_REQUIRE(again.components.contains("timeline_player_desc"));
	BOOST_TEST(again.components.at("timeline_player_desc").type_name == "timeline_player_desc");
	BOOST_REQUIRE(world().all_of<scn::timeline_player>(entity(k_crate)));
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_card)).preview);
}

// A rebuild of the world (a structural edit) ends a preview: the new player starts with it off.
BOOST_AUTO_TEST_CASE(ARebuildOfTheWorld_EndsThePreview)
{
	open_level();
	BOOST_REQUIRE(preview(k_card, true).ok);
	BOOST_REQUIRE(scene_ed.reload_world(0));
	attach();
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_card)).preview);
}

// A once clip previewed to its end turns the preview off; the next preview plays the clip again from its start.
BOOST_AUTO_TEST_CASE(TwoPreviewsOfAOnceClipInARow_BothPlay_AndEachTurnsOffAtTheEnd)
{
	open_level();
	const entt::entity card = entity(k_card);
	for (int run = 0; run < 2; ++run) {
		BOOST_TEST_CONTEXT("preview " << run) {
			BOOST_REQUIRE(preview(k_card, true).ok);
			BOOST_TEST(world().get<scn::timeline_player>(card).time == 0.0);
			BOOST_TEST(world().get<scn::timeline_player>(card).playing);
			frame();
			BOOST_TEST(world().all_of<scn::animated_trs>(card));
			BOOST_TEST(end_finished() == 0u);
			for (int i = 0; i < 6; ++i) frame();
			BOOST_TEST(!world().get<scn::timeline_player>(card).playing);
			BOOST_TEST(!world().all_of<scn::animated_trs>(card));
			BOOST_TEST(end_finished() == 1u);
			BOOST_TEST(!world().get<scn::timeline_player>(card).preview);
		}
	}
	BOOST_TEST(!state.is_dirty());
}

// #1474: a preview shows any clip on the node; the player's own one is back when it ends, however it ends.
BOOST_AUTO_TEST_CASE(AnotherClip_IsShownWhileThePreviewLasts_AndThePlayersOwnComesBack)
{
	open_level();
	other_clip = rs->require_sync<scn::timeline_desc>(res::tag::make("marked.anim.desc"));
	BOOST_REQUIRE(other_clip.is_ready());
	const res::tag own = clip.get_tag();
	const res::tag other = other_clip.get_tag();
	const auto shown = [this] { return world().get<scn::timeline_player>(entity(k_card)).clip; };

	const cmd::result on = preview_clip(k_card, "res://marked.anim.desc");
	BOOST_REQUIRE_MESSAGE(on.ok, on.error);
	frame_out();
	BOOST_TEST((shown() == other));
	BOOST_TEST(world().all_of<scn::animated_trs>(entity(k_card)));
	BOOST_REQUIRE(preview(k_card, false).ok);
	frame();
	BOOST_TEST((shown() == own));
	BOOST_TEST(!world().all_of<scn::animated_trs>(entity(k_card)));

	BOOST_REQUIRE(preview_clip(k_card, "res://marked.anim.desc").ok);
	BOOST_REQUIRE(preview_clip(k_card, "res://marked.anim.desc").ok);
	edt::end_timeline_previews(world());
	BOOST_TEST((shown() == own));

	BOOST_REQUIRE(preview_clip(k_card, "res://marked.anim.desc").ok);
	world().get<scn::timeline_player>(entity(k_card)).playing = false;
	BOOST_TEST(end_finished() == 1u);
	BOOST_TEST((shown() == own));

	BOOST_REQUIRE(preview_clip(k_card, "res://marked.anim.desc").ok);
	BOOST_REQUIRE(preview(k_card, true).ok);
	BOOST_TEST((shown() == own));
	BOOST_TEST(!state.is_dirty());
}

BOOST_AUTO_TEST_CASE(AClipThatDoesNotLoad_OrWithoutOn_IsRefused_AndChangesNothing)
{
	open_level();
	BOOST_TEST(preview_clip(k_card, "res://marked.anim.desc", false).code == cmd::codes::invalid_args);
	BOOST_TEST(preview_clip(k_card, "marked.anim.desc").code == cmd::codes::invalid_args);
	BOOST_TEST(preview_clip(k_card, "res://none.anim.desc").code == cmd::codes::failed);
	const auto& player = world().get<scn::timeline_player>(entity(k_card));
	BOOST_TEST((player.clip == clip.get_tag()));
	BOOST_TEST(!player.preview);
}

BOOST_AUTO_TEST_CASE(AWorldWithoutTheTimelineSystem_RefusesThePreview_AndSaysWhy)
{
	open_level(false);
	const cmd::result refused = preview(k_card, true);
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.code == cmd::codes::failed);
	BOOST_TEST(refused.error.find("world 'w0' does not run scn::timeline") != std::string::npos);
	BOOST_TEST(!world().get<scn::timeline_player>(entity(k_card)).preview);
}

// The node of a prefab instance is reached by the path through the instance, as node.get names it.
BOOST_AUTO_TEST_CASE(ANodeInsideAPrefabInstance_IsPreviewed)
{
	open_level(true, true);
	const entt::entity face = scn::node_index::get(world()).find(std::vector<std::uint64_t>{ 0xa4, 0xc1 });
	BOOST_REQUIRE(face != entt::null);
	BOOST_REQUIRE(world().all_of<scn::timeline_player>(face));
	const cmd::result on = preview_path({ 0xa4, 0xc1 }, true);
	BOOST_REQUIRE_MESSAGE(on.ok, on.error);
	BOOST_TEST(world().get<scn::timeline_player>(face).preview);
	frame();
	BOOST_TEST(world().all_of<scn::animated_trs>(face));
	BOOST_REQUIRE(preview_path({ 0xa4, 0xc1 }, false).ok);
	frame();
	BOOST_TEST(!world().all_of<scn::animated_trs>(face));
	BOOST_TEST(!state.is_dirty());
}

// An edit of the previewed node's transform (an agent's transform.set) ends the preview first: the new position stays in
// the live world on the next frames and is what Save writes.
BOOST_AUTO_TEST_CASE(ATransformSetDuringAPreview_KeepsTheNewPosition_InTheWorldAndInTheFile)
{
	open_level();
	const entt::entity card = entity(k_card);
	BOOST_REQUIRE(preview(k_card, true).ok);
	frame();
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(world(), updated);
	BOOST_REQUIRE(world().all_of<scn::animated_trs>(card));

	const std::string args = std::string(R"({"ref":{"context":"w0","path":[")") + desc::format_node_id(k_card) + R"("]},"position":[0,5,0]})";
	const cmd::result moved = commands.invoke("transform.set", json::parse(args), cmd::origin::agent("s1"));
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	const entt::entity moved_card = entity(k_card);
	BOOST_REQUIRE(moved_card != entt::null);
	BOOST_TEST(!world().get<scn::timeline_player>(moved_card).preview);
	for (int i = 0; i < 3; ++i) {
		frame();
		scn::finish_transforms(world(), updated);
	}
	BOOST_TEST(!world().all_of<scn::animated_trs>(moved_card));
	BOOST_TEST(world().get<scn::local_transform>(moved_card).local[3].y == 5.f);
	BOOST_TEST(world().get<scn::local_transform>(moved_card).local[3].x == 0.f);

	BOOST_REQUIRE(state.save().saved);
	const json::value file = json::parse(saved());
	const json::object* node = node_in(file, "00000000000000a3");
	BOOST_REQUIRE(node);
	const auto& position = node->at("transform").at("position").as_array();
	BOOST_TEST(position[0].to_number<double>() == 0.0);
	BOOST_TEST(position[1].to_number<double>() == 5.0);
}

// The preview of a clip as a window holds it, unsaved (#1990).
namespace {

std::vector<std::byte> clip_bytes(double to_x, std::string_view extra_track = {})
{
	const std::string text = R"({"__type":"timeline_desc","duration":1.0,"wrap":"once","tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,)" + std::to_string(to_x)
		+ ",0,0]}" + std::string(extra_track) + "]}";
	const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
	return { first, first + text.size() };
}

std::size_t mirrors(const test_util::ram_resolver& ram)
{
	return static_cast<std::size_t>(std::ranges::count_if(ram.files, [](const auto& entry) {
		return entry.first.view().starts_with(edt::k_timeline_mirror_prefix);
	}));
}

const edt::timeline_node_preview::target k_on_card{ "w0", { k_card } };
const edt::timeline_node_preview::target k_on_crate{ "w0", { k_crate } };

}

BOOST_AUTO_TEST_CASE(AnUnsavedClip_IsShownOnTheNode_AndEveryVersionReplacesIt)
{
	open_level();
	const std::string before = saved();
	edt::timeline_node_preview live(services, [this] { return state.edits_locked(); });

	BOOST_TEST(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	frame(0.0f);
	BOOST_TEST(held_x(k_card) == 4.0f);
	live.publish(1, clip_bytes(2.0));
	frame(0.0f);
	BOOST_TEST(held_x(k_card) == 1.0f);
	live.seek(1, 1.0f);
	frame(0.0f);
	BOOST_TEST(held_x(k_card) == 2.0f);
	BOOST_TEST(live.status_of(1).active);
	live.publish(1, clip_bytes(2.0));
	// The current version and the one before it.
	BOOST_TEST(mirrors(*ram) == 2u);

	live.stop(1);
	BOOST_TEST(mirrors(*ram) == 0u);
	frame(0.0f);
	BOOST_TEST(!world().all_of<scn::animated_trs>(entity(k_card)));
	BOOST_TEST((world().get<scn::timeline_player>(entity(k_card)).clip == res::tag::make("flip.anim.desc")));
	BOOST_TEST(!state.is_dirty());
	BOOST_TEST(save_again() == before);
}

BOOST_AUTO_TEST_CASE(AVersionThatDoesNotLoad_KeepsTheLastOne_AndSaysWhy)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_TEST(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	frame(0.0f);
	const std::string broken = "{ not a clip";
	const std::byte* first = reinterpret_cast<const std::byte*>(broken.data());
	live.publish(1, { first, first + broken.size() });
	frame(0.0f);
	BOOST_TEST(held_x(k_card) == 4.0f);
	BOOST_TEST(live.status_of(1).active);
	BOOST_TEST(!live.status_of(1).reason.empty());
}

BOOST_AUTO_TEST_CASE(ANodeWithoutAPlayer_HasOneOnlyWhileThePreviewLasts)
{
	open_level();
	const auto player_of_crate = [this] { return world().all_of<scn::timeline_player>(entity(k_crate)); };
	edt::timeline_node_preview live(services, [this] { return state.edits_locked(); });
	const auto begin = [&] {
		BOOST_REQUIRE(live.start(1, k_on_crate, clip_bytes(8.0), 0.5f) == "");
		BOOST_REQUIRE(player_of_crate());
		frame(0.0f);
	};

	begin();
	live.stop(1);
	BOOST_TEST(!player_of_crate());

	begin();
	live.end_all("Play started");
	BOOST_TEST(!player_of_crate());

	begin();
	edt::end_timeline_previews(world());
	live.tick();
	BOOST_TEST(!player_of_crate());
	BOOST_TEST(!live.status_of(1).active);

	begin();
	state.set_edits_locked(true);
	live.tick();
	BOOST_TEST(!player_of_crate());
	BOOST_TEST(live.start(1, k_on_crate, clip_bytes(8.0), 0.0f) != "");
	state.set_edits_locked(false);
}

BOOST_AUTO_TEST_CASE(ASecondWindowOnTheSameNode_TakesThePreview)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_TEST(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	BOOST_TEST(live.start(2, k_on_card, clip_bytes(2.0), 0.5f) == "");
	frame(0.0f);
	BOOST_TEST(!live.status_of(1).active);
	BOOST_TEST(!live.status_of(1).reason.empty());
	BOOST_TEST(live.status_of(2).active);
	BOOST_TEST(held_x(k_card) == 1.0f);
}

BOOST_AUTO_TEST_CASE(TracksTheNodeHasNothingFor_AreCounted_AndTheOthersPlay)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	const char* missing = R"(,{"target":["00000000000000ff"],"component":"transform","path":"/position","type":"vec3","times":[0.0],"values":[1,1,1]})";
	BOOST_TEST(live.start(1, k_on_card, clip_bytes(8.0, missing), 0.5f) == "");
	frame(0.0f);
	BOOST_TEST(held_x(k_card) == 4.0f);
	// Counted on the second tick, once the player is bound.
	live.tick();
	live.tick();
	BOOST_TEST(live.status_of(1).unbound == 1u);
}

// A tag of a tag track is read the same from the mirror as from the file: nothing of it depends on where the clip is.
BOOST_AUTO_TEST_CASE(TagTracks_ReadTheSameFromTheMirrorAsFromTheFile)
{
	open_level();
	const std::string text = R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":[],"component":"player","path":"/clip","type":"tag","times":[0.0,0.5,1.0],
			"tags":["res://flip.anim.desc","marked.anim.desc","engine://shapes/box.geom.desc"]}]})";
	std::ofstream(content / "refs.anim.desc", std::ios::binary) << text;
	const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
	const res::tag mirror{ std::string(edt::k_timeline_mirror_prefix) + "refs.anim.desc" };
	BOOST_REQUIRE(rs->store_sync(mirror, std::vector<std::byte>(first, first + text.size())));

	const auto from_file = rs->require_sync<scn::timeline_desc>(res::tag::make("refs.anim.desc"));
	const auto from_mirror = rs->require_sync<scn::timeline_desc>(mirror);
	BOOST_REQUIRE((from_file.get() != nullptr) == (from_mirror.get() != nullptr));
	if (from_file.get()) {
		BOOST_REQUIRE(from_file.get()->tracks.size() == from_mirror.get()->tracks.size());
		const auto& file_tags = from_file.get()->tracks[0].tags;
		const auto& mirror_tags = from_mirror.get()->tracks[0].tags;
		BOOST_REQUIRE(file_tags.size() == mirror_tags.size());
		for (std::size_t i = 0; i < file_tags.size(); ++i) BOOST_TEST(file_tags[i].view() == mirror_tags[i].view());
	}
}

// A report, not a limit: what a new version of a large clip costs, the player bound again (65 bones of 3 tracks of 300 keys).
BOOST_AUTO_TEST_CASE(ALargeClip_ReportsTheCostOfANewVersion)
{
	std::string nodes;
	std::string tracks;
	std::string times;
	std::string values;
	for (int i = 0; i < 300; ++i) {
		times += (i ? "," : "") + std::to_string(i / 300.0);
		values += i ? ",1,1,1" : "1,1,1";
	}
	for (int bone = 0; bone < 65; ++bone) {
		const std::string id = desc::format_node_id(0x1000 + static_cast<std::uint64_t>(bone));
		nodes += std::string(bone ? "," : "") + R"({"__id":")" + id + R"(","name":"Bone"})";
		for (const char* path : { "/position", "/scale", "/rotation" }) {
			const bool quat = std::string_view(path) == "/rotation";
			std::string held = values;
			if (quat) {
				held.clear();
				for (int i = 0; i < 300; ++i) held += i ? ",1,0,0,0" : "1,0,0,0";
			}
			tracks += std::string(tracks.empty() ? "" : ",") + R"({"target":[")" + id + R"("],"component":"transform","path":")" + path
				+ R"(","type":")" + (quat ? "quat" : "vec3") + R"(","times":[)" + times + R"(],"values":[)" + held + "]}";
		}
	}
	open_level(true, false, nodes);
	const std::string text = R"({"__type":"timeline_desc","duration":1.0,"tracks":[)" + tracks + "]}";
	const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
	const std::vector<std::byte> bytes(first, first + text.size());

	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, bytes, 0.5f) == "");
	frame(0.0f);
	live.tick();
	live.tick();
	BOOST_TEST(live.status_of(1).unbound == 0u);
	const auto before = std::chrono::steady_clock::now();
	for (int i = 0; i < 10; ++i) {
		live.publish(1, bytes);
		frame(0.0f);
	}
	const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - before;
	BOOST_TEST_MESSAGE("timeline preview, a new version of a 65 x 3 x 300 clip: " << spent.count() / 10.0 << " ms");
}

namespace {

std::vector<std::byte> bytes_of_text(const std::string& text)
{
	const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
	return { first, first + text.size() };
}

std::vector<std::byte> looping_clip(std::string_view wrap)
{
	return bytes_of_text(R"({"__type":"timeline_desc","duration":1.0,"wrap":")" + std::string(wrap) + R"(","tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
}

// An ImGui context of its own, one window over the whole display.
struct frames_of_imgui
{
	frames_of_imgui()
	{
		context = ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}
	~frames_of_imgui() { ImGui::DestroyContext(context); }
	ImGuiContext* context = nullptr;
};

}

BOOST_AUTO_TEST_CASE(TakingAGizmoHandle_EndsThePreviewBeforeTheDrag)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, clip_bytes(0.5), 0.5f) == "");
	frame(0.0f);
	const entt::entity card = entity(k_card);
	// The transform phase writes the pose into local_transform, what the gizmo reads and commits.
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(world(), updated);
	BOOST_REQUIRE(world().get<scn::local_transform>(card).local[3].x == 0.25f);

	const glm::mat4 identity(1.f);
	glm::mat4 at = world().get<scn::local_transform>(card).local;
	if (const auto* placed = world().try_get<scn::world_transform>(card)) at = placed->world;
	ImVec2 origin;
	BOOST_REQUIRE(edt::world_to_screen(glm::vec3(at[3]), identity, 0.f, 0.f, 800.f, 600.f, origin));

	frames_of_imgui imgui;
	edt::rotate_gizmo_state rotate;
	const auto gizmo_frame = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
		ImGui::SetNextWindowSize(ImVec2(800.f, 600.f));
		ImGui::Begin("viewport");
		edt::draw_transform_gizmo(world(), card, identity, identity, 0.f, 0.f, 800.f, 600.f, 0, rotate, nullptr,
			[this] { edt::end_timeline_previews(world()); });
		ImGui::End();
		ImGui::EndFrame();
	};
	gizmo_frame();
	ImGui::GetIO().AddMousePosEvent(origin.x + edt::GIZMO_ARROW_PX, origin.y);
	gizmo_frame();
	gizmo_frame();
	BOOST_TEST(world().get<scn::timeline_player>(card).preview);
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	gizmo_frame();
	BOOST_TEST(!world().get<scn::timeline_player>(card).preview);
	BOOST_TEST(!world().all_of<scn::animated_trs>(card));
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	gizmo_frame();

	// What the viewport commits when the handle is let go.
	const eng::transform3d held{ world().get<scn::local_transform>(card).local };
	const std::uint64_t path[]{ k_card };
	scene_ed.on_transform_committed(path, held.get_pos(), held.get_angles_degrees(), held.get_scale());
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[1].position.x == 0.0f);
}

BOOST_AUTO_TEST_CASE(APlayerOfTheLevelThatTookTheTemporaryOnesPlace_IsNotRemoved)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_crate, clip_bytes(8.0), 0.5f) == "");
	const entt::entity crate = entity(k_crate);
	// As a component of the level assembled over the node.
	scn::timeline_player real;
	real.clip = res::tag::make("flip.anim.desc");
	world().emplace_or_replace<scn::timeline_player>(crate, real);
	live.tick();
	BOOST_TEST(!live.status_of(1).active);
	BOOST_TEST(world().all_of<scn::timeline_player>(crate));

	BOOST_REQUIRE(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	live.stop(1);
	BOOST_TEST(world().all_of<scn::timeline_player>(crate));
}

BOOST_AUTO_TEST_CASE(PlayAndPause_MoveTheClock_AndALoopGivesThePlaceInTheClip)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	for (const char* wrap : { "loop", "ping_pong" }) {
		BOOST_REQUIRE(live.start(1, k_on_card, looping_clip(wrap), 0.5f) == "");
		frame(0.0f);
		live.set_playing(1, true);
		frame(0.25f);
		BOOST_TEST(live.status_of(1).time == 0.75f, boost::test_tools::tolerance(1e-3f));
		for (int i = 0; i < 3; ++i) frame(0.25f);
		BOOST_TEST(live.status_of(1).time <= 1.0f);
		live.set_playing(1, false);
		const float held = live.status_of(1).time;
		frame(0.25f);
		BOOST_TEST(live.status_of(1).time == held);
		live.stop(1);
	}
}

BOOST_AUTO_TEST_CASE(AOnceClipHeldAtItsEnd_PlaysFromTheStart_AndOneThatRanOutEndsThePreview)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, clip_bytes(8.0), 1.0f) == "");
	frame(0.0f);
	live.set_playing(1, true);
	frame(0.25f);
	BOOST_TEST(live.status_of(1).time == 0.25f, boost::test_tools::tolerance(1e-3f));
	for (int i = 0; i < 6; ++i) frame(0.25f);
	end_finished();
	live.tick();
	BOOST_TEST(!live.status_of(1).active);
	BOOST_TEST(!live.status_of(1).reason.empty());
}

BOOST_AUTO_TEST_CASE(AnAgentsPreviewOfAnotherClip_TakesTheNode)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	BOOST_REQUIRE(preview_clip(k_card, "res://marked.anim.desc").ok);
	live.tick();
	BOOST_TEST(!live.status_of(1).active);
	BOOST_TEST(world().get<scn::timeline_player>(entity(k_card)).preview);
}

BOOST_AUTO_TEST_CASE(AnAgentsPreviewIsRefused_WhileAPersonHoldsAGesture)
{
	open_level();
	bool held = true;
	registrations.clear();
	registrations = edt::register_scene_commands(commands, { documents, selection, services, [&held] { return held; } });
	BOOST_TEST(preview(k_card, true).code == cmd::codes::busy);
	held = false;
	BOOST_TEST(preview(k_card, true).ok);
}

BOOST_AUTO_TEST_CASE(AnAgentsClipOnTheTemporaryPlayer_GoesOnWhenTheWindowStops)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_crate, clip_bytes(8.0), 0.5f) == "");
	BOOST_REQUIRE(preview_clip(k_crate, "res://marked.anim.desc").ok);
	live.stop(1);
	BOOST_REQUIRE(world().all_of<scn::timeline_player>(entity(k_crate)));
	BOOST_TEST(world().get<scn::timeline_player>(entity(k_crate)).preview);
	BOOST_REQUIRE(preview(k_crate, false).ok);
	BOOST_TEST(!world().all_of<scn::timeline_player>(entity(k_crate)));
}

BOOST_AUTO_TEST_CASE(ANodeThatIsGone_EndsItsPreview_AndASaveRightAfterStopIsTheLevel)
{
	open_level();
	const std::string before = saved();
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, clip_bytes(8.0), 0.5f) == "");
	frame(0.0f);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(world(), updated);
	BOOST_REQUIRE(world().get<scn::local_transform>(entity(k_card)).local[3].x == 4.0f);
	live.stop(1);
	BOOST_TEST(save_again() == before);

	BOOST_REQUIRE(live.start(1, k_on_crate, clip_bytes(8.0), 0.5f) == "");
	world().destroy(entity(k_crate));
	live.tick();
	BOOST_TEST(!live.status_of(1).active);
}

BOOST_AUTO_TEST_CASE(TagTracks_ShownThroughThePreview_ReadAsFromTheFile)
{
	open_level();
	const std::string text = R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":[],"component":"player","path":"/clip","type":"tag","times":[0.0,0.5],
			"tags":["res://flip.anim.desc","res://marked.anim.desc"]}]})";
	std::ofstream(content / "refs.anim.desc", std::ios::binary) << text;
	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, bytes_of_text(text), 0.0f) == "");
	res::tag mirror;
	for (const auto& [tag, held] : ram->files) {
		if (tag.view().starts_with(edt::k_timeline_mirror_prefix)) mirror = tag;
	}
	BOOST_REQUIRE(mirror.is_valid());
	const auto from_file = rs->require_sync<scn::timeline_desc>(res::tag::make("refs.anim.desc"));
	const auto from_mirror = rs->require_sync<scn::timeline_desc>(mirror);
	BOOST_REQUIRE(from_file.get() != nullptr);
	BOOST_REQUIRE(from_mirror.get() != nullptr);
	BOOST_TEST((from_file.get()->tracks[0].tags == from_mirror.get()->tracks[0].tags));
}

BOOST_AUTO_TEST_CASE(TheWindow_PublishesAtMostSoOftenDuringADrag_AndSpaceTogglesOnce)
{
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::data_document document(services, layout);
	BOOST_REQUIRE(document.open(res::tag::make("flip.anim.desc")).opened);
	edt::timeline_node_preview live(services, {});
	edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
	const auto bytes = [&document] { return bytes_of_text(json::serialize(document.own())); };
	panel.set_preview_port({ &live, [] { return std::optional{ k_on_card }; }, bytes, {} });
	const auto version = [this] {
		std::string found;
		for (const auto& [tag, held] : ram->files) {
			if (tag.view().starts_with(edt::k_timeline_mirror_prefix)) found = std::max(found, std::string{ tag.view() });
		}
		return found;
	};

	frames_of_imgui imgui;
	const auto draw = [&](int count) {
		for (int i = 0; i < count; ++i) {
			ImGui::NewFrame();
			panel.render();
			ImGui::EndFrame();
		}
	};
	draw(1);
	ImGui::SetWindowPos(panel.get_title().c_str(), ImVec2(0.f, 0.f));
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(800.f, 600.f));
	draw(3);
	BOOST_REQUIRE(live.start(7, k_on_card, bytes(), 0.0f) == "");
	draw(3);

	const auto ruler = panel.ruler_position(0.5f);
	BOOST_REQUIRE(ruler.has_value());
	ImGui::GetIO().AddMousePosEvent(ruler->x, ruler->y);
	draw(2);
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	draw(8);
	const auto change = [&](double duration) {
		BOOST_REQUIRE(document.edit([duration](json::value& shown) {
			shown.as_object()["duration"] = duration;
			return true;
		}));
	};
	change(2.0);
	draw(1);
	const std::string first = version();
	change(3.0);
	draw(1);
	BOOST_TEST(version() == first);
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	draw(3);
	BOOST_TEST(version() != first);

	BOOST_TEST(!live.status_of(7).playing);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Space, true);
	draw(30);
	BOOST_TEST(live.status_of(7).playing);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Space, false);
	draw(2);
}

// What "+ Track" offers is what a bind takes (#1991).
BOOST_AUTO_TEST_CASE(EveryOfferedFieldOfANode_BindsAsATrack_AndATakenOneIsRefused)
{
	use_game_layer();
	open_level();
	scn::timeline_desc empty;
	const auto nodes = edt::timeline_targets(services, "w0", { k_card }, empty);
	BOOST_REQUIRE(nodes.size() == 1u);
	BOOST_TEST(nodes[0].target.empty());
	const auto field = [&](std::string_view component, std::string_view path) -> const edt::timeline_target_field* {
		for (const auto& held : nodes[0].fields) {
			if (held.component == component && held.path == path) return &held;
		}
		return nullptr;
	};
	BOOST_REQUIRE(field("transform", "/position") != nullptr);
	BOOST_REQUIRE(field("transform", "/rotation") != nullptr);

	json::object clip = json::parse(R"({"__type":"timeline_desc","duration":1.0,"tracks":[]})").as_object();
	std::size_t offered = 0;
	for (const auto& held : nodes[0].fields) {
		if (!held.refused.empty()) continue;
		const auto added = edt::timeline_edit::add_track(clip, { nodes[0].target, held.component, held.path }, held.type, 0.0f, held.value);
		BOOST_REQUIRE_MESSAGE(added, held.component << held.path << ": " << added.error);
		++offered;
	}
	BOOST_TEST(offered >= 3u);

	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, bytes_of_text(json::serialize(clip)), 0.0f) == "");
	frame(0.0f);
	for (const scn::timeline_player_problem& problem : scn::timeline_player_problems(world())) {
		BOOST_TEST_MESSAGE(problem.pointer << ": " << problem.reason);
		BOOST_TEST(problem.warning);
	}

	scn::timeline_desc taken;
	taken.tracks.push_back({});
	taken.tracks.back().component = "transform";
	taken.tracks.back().path = "/position";
	const auto again = edt::timeline_targets(services, "w0", { k_card }, taken);
	BOOST_REQUIRE(again.size() == 1u);
	BOOST_TEST(!again[0].fields.front().refused.empty());
}

BOOST_AUTO_TEST_CASE(AColourTrackOfAMaterial_StartsFromWhatIsDrawnNow)
{
	std::ofstream(content / "red.desc", std::ios::binary) << R"({"__type":"material_desc","__version":2,"uniforms":{"albedo":[1,0,0,1]}})";
	use_game_layer();
	open_level();
	const auto red = rs->require_sync<scn::material_desc>(res::tag::make("red.desc"));
	BOOST_REQUIRE(red.is_ready());
	scn::material_desc_component drawn;
	drawn.mlt_desc = red;
	world().emplace_or_replace<scn::material_desc_component>(entity(k_card), drawn);

	const auto nodes = edt::timeline_targets(services, "w0", { k_card }, scn::timeline_desc{});
	BOOST_REQUIRE(nodes.size() == 1u);
	const auto albedo = std::ranges::find_if(nodes[0].fields, [](const edt::timeline_target_field& held) {
		return held.component == "material" && held.path == "/uniforms/albedo";
	});
	BOOST_REQUIRE(albedo != nodes[0].fields.end());
	BOOST_REQUIRE_MESSAGE(albedo->refused.empty(), albedo->refused);
	BOOST_TEST(json::serialize(albedo->value) == json::serialize(json::array{ desc::float_json_number(1.0f), desc::float_json_number(0.0f),
		desc::float_json_number(0.0f), desc::float_json_number(1.0f) }));
}

// The main rule of "+ Track": a first key holds what the object shows, so a new track changes nothing on screen.
BOOST_AUTO_TEST_CASE(TracksOfEveryOfferedField_ChangeNoValue_OfAnyKind)
{
	// The material's emissive is short of a color, and its albedo a tint of the map: what is drawn is not what it says.
	std::ofstream(content / "glow.shader.desc", std::ios::binary) << R"({"__type":"shader_desc","vertex":"res://shaders/scene.vert",
		"fragment":"res://shaders/scene.frag","parameters":[{"name":"emissive","type":"color","default":[0.5,0,0,1]},
		{"name":"albedo","type":"color","default":[1,1,1,1]},{"name":"heat","type":"float","default":0.25}]})";
	std::ofstream(content / "textured.desc", std::ios::binary) << R"({"__type":"material_desc","__version":2,"shader":"res://glow.shader.desc",
		"defines":["USE_TXM_AS_DIFFUSE"],"uniforms":{"albedo":[1,0,0,1],"emissive":[0,1,0],"shininess":8}})";
	use_game_layer();
	// shader_desc is a render desc, which the scene environment does not register.
	struct render_descs
	{
		explicit render_descs(desc::desc_system& system) : descs(system) { engine::render::register_render_descs(descs); }
		~render_descs() { engine::render::unregister_render_descs(descs); }
		render_descs(const render_descs&) = delete;
		render_descs& operator=(const render_descs&) = delete;

		desc::desc_system& descs;
	};
	const render_descs render{ *descs };
	open_level();
	desc::schema_registry resolve;
	const auto binding = desc::bind_runtime(desc::parse_type_schema(json::parse(R"json({
		"name": "mod.glow", "kind": "component",
		"fields": [ { "name": "power", "kind": "f32", "default": 3 }, { "name": "offset", "kind": "vec3" },
			{ "name": "turn", "kind": "quat" }, { "name": "tint", "kind": "color" }, { "name": "on", "kind": "bool", "default": true },
			{ "name": "icon", "kind": "res_tag", "default": "res://icons/a.png" } ]
	})json").as_object()), resolve);
	BOOST_REQUIRE(catalog->add_schema_component("mod.glow", binding));
	BOOST_REQUIRE(mgr->game_layer()->catalog().add_schema_component("mod.glow", binding));
	const entt::entity card = entity(k_card);
	const entt::id_type glow = scn::schema_component_id("mod.glow");
	desc::dyn_blob blob = desc::make_blob(*binding);
	const glm::quat turned = glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f)));
	{
		desc::dyn_ref ref{ &blob, 0 };
		desc::read_context context;
		desc::deserialize(*binding, &ref, json::object{ { "turn", json::array{ turned.x, turned.y, turned.z, turned.w } },
			{ "offset", json::array{ 1.0, 2.0, 3.0 } } }, context);
	}
	scn::emplace_schema_component(world(), card, glow, blob);
	for (scn::component_catalog* into : { &*catalog, &mgr->game_layer()->catalog() }) {
		BOOST_REQUIRE(into->add<turning>("test.turning", desc::bind_described<turning>("test.turning", 1, desc::schema_kind::component)));
		BOOST_REQUIRE(into->add_ctx<world_setting>("test.world_setting",
			desc::bind_described<world_setting>("test.world_setting", 1, desc::schema_kind::component)));
	}
	world().emplace<turning>(card, turning{ turned });
	world().ctx().emplace<world_setting>();
	scn::text_component text;
	text.size = 21.0f;
	text.font = res::tag::make("font.ttf");
	text.color = { 0.25f, 0.5f, 0.75f, 1.0f };
	text.align_h = scn::text_align_h::right;
	text.box = { 30.0f, 10.0f };
	text.wrap = scn::text_wrap::character;
	text.pixel_snap = false;
	world().emplace_or_replace<scn::text_component>(card, text);
	scn::directional_light light{};
	light.direction = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
	light.diffuse = glm::vec4(0.9f, 0.1f, 0.2f, 1.0f);
	light.ambient = glm::vec4(0.1f, 0.2f, 0.3f, 1.0f);
	light.specular = glm::vec4(0.4f, 0.5f, 0.6f, 1.0f);
	world().emplace_or_replace<scn::directional_light>(card, light);
	// A material does not wait for its shader, and nothing pumps here: the fields are offered once it is loaded.
	const auto shader = rs->require_sync<rnd::shader_desc>(res::tag::make("glow.shader.desc"));
	BOOST_REQUIRE(shader.is_ready());
	const auto material = rs->require_sync<scn::material_desc>(res::tag::make("textured.desc"));
	BOOST_REQUIRE(material.is_ready());
	scn::material_desc_component drawn;
	drawn.mlt_desc = material;
	world().emplace_or_replace<scn::material_desc_component>(card, drawn);
	// A mirrored and turned node: the pose a bind reads keeps the mirror.
	const glm::mat4 mirrored = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)) * glm::mat4_cast(turned)
		* glm::scale(glm::mat4(1.0f), glm::vec3(-1.0f, 2.0f, 1.0f));
	world().replace<scn::local_transform>(card, scn::local_transform{ mirrored });

	const auto nodes = edt::timeline_targets(services, "w0", { k_card }, scn::timeline_desc{});
	BOOST_REQUIRE(nodes.size() == 1u);
	json::object made = json::parse(R"({"__type":"timeline_desc","duration":1.0,"tracks":[]})").as_object();
	std::set<std::string> offered;
	for (const auto& held : nodes[0].fields) {
		// The player that shows the preview is not written by it.
		if (!held.refused.empty() || held.component == "scn.timeline_player") continue;
		const auto added = edt::timeline_edit::add_track(made, { nodes[0].target, held.component, held.path }, held.type, 0.0f, held.value);
		BOOST_REQUIRE_MESSAGE(added, held.component << held.path << ": " << added.error);
		offered.insert(held.component + held.path);
	}
	for (const char* name : { "transform/rotation", "mod.glow/turn", "mod.glow/tint", "mod.glow/on", "mod.glow/icon", "test.turning/turn",
			"scn.text/size", "scn.text/color", "scn.text/align_h", "scn.text/font", "scn.text/box", "scn.text/pixel_snap",
			"scn.directional_light/diffuse", "material/uniforms/albedo", "material/uniforms/emissive", "material/uniforms/heat" }) {
		BOOST_TEST(offered.contains(name), name);
	}
	BOOST_TEST(!offered.contains("test.world_setting/strength"));
	// The shader does not declare it.
	BOOST_TEST(!offered.contains("material/uniforms/shininess"));

	const auto snapshot = [&] {
		std::vector<float> out;
		const auto put = [&out](const auto& values) {
			for (int i = 0; i < values.length(); ++i) out.push_back(values[i]);
		};
		const glm::mat4& local = world().get<scn::local_transform>(card).local;
		for (int column = 0; column < 4; ++column) put(local[column]);
		for (const char* name : { "emissive", "albedo", "heat" }) {
			for (const float value : scn::timeline_material_now(world(), card, name)) out.push_back(value);
		}
		const auto& lit = world().get<scn::directional_light>(card);
		put(lit.direction);
		put(lit.diffuse);
		put(lit.ambient);
		put(lit.specular);
		const auto& written = world().get<scn::text_component>(card);
		put(written.color);
		put(written.box);
		out.insert(out.end(), { written.size, static_cast<float>(written.align_h), static_cast<float>(written.wrap),
			written.pixel_snap ? 1.0f : 0.0f, written.font == res::tag::make("font.ttf") ? 1.0f : 0.0f });
		const glm::quat& turn = world().get<turning>(card).turn;
		out.insert(out.end(), { turn.x, turn.y, turn.z, turn.w });
		return out;
	};
	const auto module_values = [&] {
		desc::dyn_ref ref{ const_cast<desc::dyn_blob*>(scn::find_schema_component(world(), card, glow)), 0 };
		json::object out;
		desc::serialize(*binding, &ref, out);
		return json::serialize(out);
	};
	const std::vector<float> before = snapshot();
	const std::string module_before = module_values();

	// Everything changes after the values were taken: only a track that writes brings them back.
	world().replace<scn::local_transform>(card, scn::local_transform{ glm::mat4(1.0f) });
	scn::material_params_override own;
	own.block = std::make_shared<const rnd::material_block>(rnd::layout_material_block({ { "emissive", rnd::param_type::vec4 },
		{ "albedo", rnd::param_type::vec4 }, { "heat", rnd::param_type::f32 } }));
	own.mask = 7u;
	for (glm::vec4& value : own.values) value = glm::vec4(0.125f);
	world().emplace_or_replace<scn::material_params_override>(card, own);
	world().replace<scn::directional_light>(card, scn::directional_light{});
	world().replace<scn::text_component>(card, scn::text_component{});
	world().replace<turning>(card);
	scn::emplace_schema_component(world(), card, glow, desc::make_blob(*binding));
	BOOST_TEST(module_values() != module_before);

	edt::timeline_node_preview live(services, {});
	BOOST_REQUIRE(live.start(1, k_on_card, bytes_of_text(json::serialize(made)), 0.0f) == "");
	BOOST_REQUIRE(mgr->game_layer()->resources()
		.require<scn::timeline_desc>(world().get<scn::timeline_player>(card).clip).is_ready());
	frame(0.0f);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(world(), updated);
	BOOST_REQUIRE(world().get<scn::timeline_player>(card).preview);
	BOOST_REQUIRE(world().get<scn::timeline_player>(card).runtime);
	for (const scn::timeline_player_problem& problem : scn::timeline_player_problems(world())) {
		BOOST_CHECK_MESSAGE(problem.warning, problem.pointer << ": " << problem.reason);
	}
	const std::vector<float> after = snapshot();
	BOOST_REQUIRE(after.size() == before.size());
	for (std::size_t i = 0; i < after.size(); ++i) {
		BOOST_TEST(std::abs(after[i] - before[i]) < 1e-4f, "value " << i << ": " << before[i] << " became " << after[i]);
	}
	BOOST_TEST(module_values() == module_before);
}

BOOST_AUTO_TEST_CASE(TheOffer_IsOfTheObjectThatPlays_AndRefusedInPlayAndUnderAnotherPreview)
{
	use_game_layer();
	open_level(true, false, R"({"__id":"00000000000000b1","name":""})");
	bool playing = false;
	edt::timeline_node_preview live(services, [&playing] { return playing; });
	const res::tag flip = res::tag::make("flip.anim.desc");
	const edt::timeline_node_preview::target child{ "w0", { k_card, 0xb1 } };

	const auto under = edt::timeline_offer_of(services, live, 1, flip, child, scn::timeline_desc{});
	BOOST_REQUIRE_MESSAGE(under.refused.empty(), under.refused);
	BOOST_REQUIRE(under.nodes.size() == 2u);
	BOOST_TEST((under.nodes[0].path == k_on_card.path));
	// The assembler names a nameless node itself.
	BOOST_TEST(under.nodes[1].name == "unnamed_child");
	BOOST_TEST(!edt::timeline_offer_of(services, live, 1, flip, k_on_crate, scn::timeline_desc{}).refused.empty());

	BOOST_REQUIRE(live.start(1, k_on_crate, clip_bytes(1.0), 0.0f) == "");
	const auto previewed = edt::timeline_offer_of(services, live, 1, flip, child, scn::timeline_desc{});
	BOOST_REQUIRE(previewed.nodes.size() == 1u);
	BOOST_TEST((previewed.nodes[0].path == k_on_crate.path));
	live.stop(1);

	BOOST_REQUIRE(live.start(2, k_on_card, clip_bytes(1.0), 0.0f) == "");
	BOOST_TEST(!edt::timeline_offer_of(services, live, 1, flip, child, scn::timeline_desc{}).refused.empty());
	live.stop(2);
	playing = true;
	BOOST_TEST(!edt::timeline_offer_of(services, live, 1, flip, child, scn::timeline_desc{}).refused.empty());

	BOOST_TEST(edt::is_component_shown_as("scn.directional_light", "directional_light_desc"));
	BOOST_TEST(edt::is_component_shown_as("mod.glow", "mod.glow"));
	BOOST_TEST(!edt::is_component_shown_as("scn.text_effects", "text_desc"));
}

// What the window's "+ Track" does with a field of its offer.
BOOST_AUTO_TEST_CASE(TheWindowsAddTrack_PutsTheOfferedFieldIntoTheClip_AsOneStepOfUndo)
{
	use_game_layer();
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::data_document document(services, layout);
	BOOST_REQUIRE(document.open(res::tag::make("flip.anim.desc")).opened);
	edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
	const auto nodes = edt::timeline_targets(services, "w0", { k_card }, scn::timeline_desc{});
	BOOST_REQUIRE(nodes.size() == 1u);
	const auto scale = std::ranges::find_if(nodes[0].fields, [](const edt::timeline_target_field& held) {
		return held.component == "transform" && held.path == "/scale";
	});
	BOOST_REQUIRE(scale != nodes[0].fields.end());

	BOOST_REQUIRE_MESSAGE(panel.add_track(nodes[0], *scale), panel.refusal());
	document.commit_pending();
	BOOST_TEST(document.own().at("tracks").as_array().size() == 2u);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(document.own().at("tracks").as_array().size() == 1u);
}

BOOST_AUTO_TEST_CASE(TheInspectorsAnimateItem_AddsTheTrack_UnlessTheClipIsReadOnly)
{
	std::ofstream(content / "child.anim.desc", std::ios::binary) << R"({"__type":"timeline_desc","__parent":"res://flip.anim.desc"})";
	use_game_layer();
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::timeline_node_preview live(services, {});
	world().emplace_or_replace<scn::directional_light>(entity(k_card), scn::directional_light{});

	for (const bool read_only : { false, true }) {
		edt::data_document document(services, layout);
		BOOST_REQUIRE(document.open(res::tag::make(read_only ? "child.anim.desc" : "flip.anim.desc")).opened);
		edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
		const res::tag flip = res::tag::make("flip.anim.desc");
		panel.set_preview_port({ &live, [] { return std::optional{ k_on_card }; }, {},
			[&](const scn::timeline_desc& clip) { return edt::timeline_offer_of(services, live, 7, flip, k_on_card, clip); } });

		frames_of_imgui imgui;
		bool added = false;
		ImVec2 item;
		const auto draw = [&](int count) {
			for (int i = 0; i < count; ++i) {
				ImGui::NewFrame();
				ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
				ImGui::Begin("menu");
				added |= panel.draw_animate_item(k_on_card.path, "directional_light_desc", "/direction");
				item = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
					(ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
				ImGui::End();
				ImGui::EndFrame();
			}
		};
		draw(3);
		ImGui::GetIO().AddMousePosEvent(item.x, item.y);
		draw(3);
		ImGui::GetIO().AddMouseButtonEvent(0, true);
		draw(2);
		ImGui::GetIO().AddMouseButtonEvent(0, false);
		draw(3);
		BOOST_TEST(added != read_only);
		if (!read_only) {
			BOOST_TEST(json::serialize(document.own()).find("scn.directional_light") != std::string::npos);
		}
	}
}

// An imported clip takes no track, from the window's "+ Track" or the Inspector's "Animate" (#1995).
BOOST_AUTO_TEST_CASE(AnImportedClip_RefusesAddTrackAndAnimate_WithTheReason)
{
	use_game_layer();
	open_level();
	test_util::write_import_record(content, "robot.prefab.desc", { { "flip.anim.desc", std::string(64, 'b') } });
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::data_document document(services, layout);
	BOOST_REQUIRE(document.open(res::tag::make("flip.anim.desc")).opened);
	BOOST_REQUIRE(document.imported_from().is_valid());
	const std::string opened = json::serialize(document.own());
	edt::timeline_node_preview live(services, {});
	edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
	const res::tag flip = res::tag::make("flip.anim.desc");
	panel.set_preview_port({ &live, [] { return std::optional{ k_on_card }; }, {},
		[&](const scn::timeline_desc& clip) { return edt::timeline_offer_of(services, live, 7, flip, k_on_card, clip); } });
	const auto nodes = edt::timeline_targets(services, "w0", { k_card }, scn::timeline_desc{});
	BOOST_REQUIRE(nodes.size() == 1u);
	const auto scale = std::ranges::find_if(nodes[0].fields, [](const edt::timeline_target_field& held) {
		return held.component == "transform" && held.path == "/scale";
	});
	BOOST_REQUIRE(scale != nodes[0].fields.end());

	BOOST_TEST(!panel.add_track(nodes[0], *scale));
	BOOST_TEST(panel.refusal() == edt::imported_clip_reason(document.imported_from()));

	frames_of_imgui imgui;
	bool added = false;
	ImVec2 item;
	const auto draw = [&](int count) {
		for (int i = 0; i < count; ++i) {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
			ImGui::Begin("menu");
			added |= panel.draw_animate_item(k_on_card.path, "transform", "/scale");
			item = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
				(ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
			ImGui::End();
			ImGui::EndFrame();
		}
	};
	draw(3);
	ImGui::GetIO().AddMousePosEvent(item.x, item.y);
	draw(3);
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	draw(2);
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	draw(3);
	BOOST_TEST(!added);
	BOOST_TEST(json::serialize(document.own()) == opened);
}

// "Make my own copy" after its question: the copy, the player switched to it, one undo back; a taken name is left as
// it is.
BOOST_AUTO_TEST_CASE(MakeOwnClip_CopiesAndSwitchesThePlayer_AsOneUndoStep_AndOverwritesNothing)
{
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	const res::tag flip = res::tag::make("flip.anim.desc");
	const json::object clip_content = json::parse(read_file(content / "flip.anim.desc")).as_object();
	const auto clip_of_card = [&] { return std::string{ world().get<scn::timeline_player>(entity(k_card)).clip.view() }; };
	const auto make = [&] {
		return edt::make_own_clip(*rs, *descs, layout, commands, flip, clip_content, k_on_card);
	};

	const edt::clip_copy first = make();
	BOOST_REQUIRE_MESSAGE(first.error.empty() && first.switch_error.empty(), first.error << first.switch_error);
	BOOST_TEST(first.file.view() == "res://flip~copy.anim.desc");
	BOOST_TEST(clip_of_card() == first.file.view());
	BOOST_REQUIRE(state.undo());
	BOOST_TEST(clip_of_card() == "res://flip.anim.desc");
	BOOST_TEST(!state.is_dirty());

	std::ofstream(content / "flip~copy.anim.desc", std::ios::binary) << "kept";
	const edt::clip_copy second = make();
	BOOST_REQUIRE_MESSAGE(second.error.empty(), second.error);
	BOOST_TEST(second.file.view() == "res://flip~copy_2.anim.desc");
	BOOST_TEST(read_file(content / "flip~copy.anim.desc") == "kept");
	BOOST_REQUIRE(state.undo());

	layout.write_blocker = [] { return std::optional<std::string>{ "the project is read only" }; };
	const edt::clip_copy refused = make();
	BOOST_TEST(refused.error == "the project is read only");
	BOOST_TEST(clip_of_card() == "res://flip.anim.desc");
	BOOST_TEST(!state.is_dirty());
}

// A costly version is published less often during a drag (#1994); what the key was let go at arrives all the same.
BOOST_AUTO_TEST_CASE(ADragOfAClipThatIsCostlyToPublish_PublishesWhereTheKeyWasLetGo)
{
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::timeline_node_preview live(services, {});
	edt::data_document document(services, layout);
	BOOST_REQUIRE(document.open(res::tag::make("flip.anim.desc")).opened);
	edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
	std::string published;
	const auto bytes = [&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		published = json::serialize(document.own());
		return bytes_of_text(published);
	};
	panel.set_preview_port({ &live, [] { return std::optional{ k_on_card }; }, bytes, {} });
	BOOST_REQUIRE(live.start(7, k_on_card, bytes_of_text(json::serialize(document.own())), 0.0f) == "");

	frames_of_imgui imgui;
	const auto draw = [&](int count) {
		for (int i = 0; i < count; ++i) {
			ImGui::NewFrame();
			panel.render();
			ImGui::EndFrame();
		}
	};
	draw(1);
	ImGui::SetWindowPos(panel.get_title().c_str(), ImVec2(0.f, 0.f));
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(800.f, 600.f));
	panel.model().toggle_expanded("(owner)");
	draw(3);
	const auto at = panel.key_position({ 0, 1 });
	BOOST_REQUIRE(at.has_value());
	const auto move = [&](float x) {
		ImGui::GetIO().AddMousePosEvent(x, at->y);
		draw(2);
	};
	move(at->x);
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	draw(2);
	for (int step = 1; step <= 6; ++step) move(at->x - 20.0f * static_cast<float>(step));
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	draw(3);

	BOOST_TEST(panel.model().clip().tracks[0].times[1] < 1.0f);
	BOOST_TEST(published == json::serialize(document.own()));
}

// A preview shows the unsaved clip from memory:// only: nothing of the project is written, so no mirror can be in the
// usage index, a package or the recent files.
BOOST_AUTO_TEST_CASE(PreviewingAnEditedClip_WritesNoFileOfTheProject_AndClosingTheWindowFreesItsMirrors)
{
	open_level();
	edt::desc_file_layout layout;
	layout.top_layer = [this] { return content; };
	layout.layers = [this] { return std::vector<fs::path>{ content }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	edt::data_document document(services, layout);
	BOOST_REQUIRE(document.open(res::tag::make("flip.anim.desc")).opened);
	edt::timeline_node_preview live(services, {});
	edt::timeline_window_panel panel(document, services, edt::document_id{ 7 });
	const auto bytes = [&document] { return bytes_of_text(json::serialize(document.own())); };
	panel.set_preview_port({ &live, [] { return std::optional{ k_on_card }; }, bytes, {} });
	const auto files = [this] {
		std::vector<std::string> out;
		for (const fs::directory_entry& entry : fs::recursive_directory_iterator(content)) out.push_back(entry.path().generic_string());
		std::ranges::sort(out);
		return out;
	};
	const std::vector<std::string> files_before = files();
	const std::string clip_before = read_file(content / "flip.anim.desc");

	frames_of_imgui imgui;
	const auto draw = [&](int count) {
		for (int i = 0; i < count; ++i) {
			ImGui::NewFrame();
			panel.render();
			ImGui::EndFrame();
		}
	};
	draw(2);
	BOOST_REQUIRE(live.start(7, k_on_card, bytes(), 0.0f) == "");
	draw(2);
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["duration"] = 2.0;
		return true;
	}));
	draw(3);
	BOOST_TEST(mirrors(*ram) >= 1u);

	panel.set_open(false);
	draw(2);
	BOOST_TEST(!live.status_of(7).active);
	BOOST_TEST(mirrors(*ram) == 0u);
	BOOST_TEST((read_file(content / "flip.anim.desc") == clip_before));
	BOOST_TEST((files() == files_before));
}

BOOST_AUTO_TEST_CASE(ProblemsOfAPreviewMirror_AreNoRows)
{
	open_level();
	edt::timeline_node_preview live(services, {});
	const std::string clip = R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":[],"component":"no.such","path":"/x","type":"float","times":[0.0],"values":[1]}]})";
	BOOST_REQUIRE(live.start(1, k_on_card, bytes_of_text(clip), 0.0f) == "");
	frame(0.0f);
	std::vector<scn::timeline_player_problem> found = scn::timeline_player_problems(world());
	BOOST_REQUIRE(!found.empty());
	edt::drop_mirror_problems(found);
	BOOST_TEST(found.empty());
}

BOOST_AUTO_TEST_SUITE_END()
