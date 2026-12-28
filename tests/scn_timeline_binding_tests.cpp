#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_desc.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_fields.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Binding a timeline to the fields it animates (#1472 PR 2, EPIC-83 section 6): offsets of C++ members, the slot a track
// writes through (in place, or one field patched for an enum or a tag), parked tracks and when they look again, the
// pseudo-component transform.

namespace binding_test
{
	struct inner
	{
		float x = 0.0f;
		glm::vec4 c{ 0.0f };
	};

	struct probe
	{
		float a = 0.0f;
		glm::vec3 v{ 0.0f };
		inner n;
		glm::vec4 tint{ 0.0f };
	};

	struct listed
	{
		float a = 0.0f;
		std::vector<float> list;
		std::optional<float> maybe;
	};

	struct spin
	{
		float speed = 0.0f;
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		bool on = false;
	};

	struct badge
	{
		res::tag icon;
		std::optional<float> maybe;
	};

	struct late
	{
		float speed = 0.0f;
	};

	struct padded_late
	{
		float pad = 0.0f;
		float speed = 0.0f;
	};

	struct mode_inner
	{
		float x = 0.0f;
		scn::camera_projection projection = scn::camera_projection::perspective;
	};

	struct mode_holder
	{
		float pad = 0.0f;
		mode_inner inner;
	};

	BOOST_DESCRIBE_STRUCT(inner, (), (x, c))
	BOOST_DESCRIBE_STRUCT(probe, (), (a, v, n, tint))
	BOOST_DESCRIBE_STRUCT(listed, (), (a, list, maybe))
	BOOST_DESCRIBE_STRUCT(spin, (), (speed, rotation, on))
	BOOST_DESCRIBE_STRUCT(badge, (), (icon, maybe))
	BOOST_DESCRIBE_STRUCT(late, (), (speed))
	BOOST_DESCRIBE_STRUCT(padded_late, (), (pad, speed))
	BOOST_DESCRIBE_STRUCT(mode_inner, (), (x, projection))
	BOOST_DESCRIBE_STRUCT(mode_holder, (), (pad, inner))

}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<binding_test::probe> = attrs(f("n").ref("binding_test.inner"));

	template<>
	inline constexpr auto field_attrs<binding_test::mode_holder> = attrs(f("inner").ref("binding_test.mode_inner"));
}

namespace
{
	namespace json = boost::json;
	using binding_test::badge;
	using binding_test::mode_holder;
	using binding_test::spin;

	std::uint32_t offset_in(const void* object, const void* member)
	{
		return static_cast<std::uint32_t>(static_cast<const std::byte*>(member) - static_cast<const std::byte*>(object));
	}

	struct update_counter
	{
		int count = 0;
		void on_update(entt::registry&, entt::entity) { ++count; }
	};

	scn::timeline_track track_of(std::string component, std::string path, scn::timeline_value_type type, std::vector<float> times)
	{
		scn::timeline_track track;
		track.component = std::move(component);
		track.path = std::move(path);
		track.type = type;
		track.times = std::move(times);
		return track;
	}

	template<typename T>
	void add_component(scn::component_catalog& catalog, std::string_view name)
	{
		catalog.add<T>(std::string{ name }, desc::bind_described<T>(name, 1, desc::schema_kind::component));
	}

	struct binding_fixture
	{
		binding_fixture()
		{
			scn::node_index::get(reg);
			scn::register_engine_components(catalog);
			add_component<spin>(catalog, "test.spin");
			add_component<badge>(catalog, "test.badge");
			add_component<mode_holder>(catalog, "test.mode_holder");
			root = reg.create();
			reg.emplace<scn::node_id_component>(root, scn::node_id_component{ { 1 } });
			timeline->duration = 1.0f;
		}

		scn::timeline_bind_context context()
		{
			scn::timeline_bind_context ctx;
			ctx.registry = &reg;
			ctx.root = root;
			ctx.timeline = timeline;
			ctx.catalog = &catalog;
			ctx.layer_generation = generation;
			return ctx;
		}

		entt::entity spawn_child(std::uint64_t id)
		{
			const entt::entity child = reg.create();
			reg.emplace<scn::node_id_component>(child, scn::node_id_component{ { 1, id } });
			return child;
		}

		std::shared_ptr<scn::timeline_desc> timeline = std::make_shared<scn::timeline_desc>();
		entt::registry reg;
		scn::component_catalog catalog;
		entt::entity root = entt::null;
		std::uint64_t generation = 0;
	};

	scn::timeline_track projection_track(std::vector<float> times, std::vector<std::string> enums)
	{
		scn::timeline_track track = track_of("scn.camera", "/projection", scn::timeline_value_type::enum_, std::move(times));
		track.enums = std::move(enums);
		return track;
	}

	struct material_fixture : test_util::scene_env
	{
		material_fixture()
		{
			scn::register_engine_components(catalog);
			engine::render::register_render_descs(*descs);
		}

		~material_fixture()
		{
			engine::render::unregister_render_descs(*descs);
		}

		entt::registry reg;
		scn::component_catalog catalog;
	};
}

BOOST_AUTO_TEST_SUITE(DescFieldOffsets)

BOOST_AUTO_TEST_CASE(OnlyPlainMembersHaveAnOffset_ANestedOneSumsTheWay)
{
	const auto binding = desc::bind_described<binding_test::probe>("binding_test.probe", 1, desc::schema_kind::component);
	const binding_test::probe object;

	const desc::resolved_field a = desc::resolve_field(*binding, "/a");
	BOOST_TEST(a.reason.empty());
	BOOST_TEST((a.kind == desc::field_kind::f32));
	BOOST_TEST(a.offset == offset_in(&object, &object.a));
	BOOST_TEST(a.parent_offset == 0u);

	const desc::resolved_field x = desc::resolve_field(*binding, "/n/x");
	BOOST_TEST(x.reason.empty());
	BOOST_TEST(x.offset == offset_in(&object, &object.n.x));
	BOOST_TEST(x.parent_offset == offset_in(&object, &object.n));
	BOOST_TEST(desc::resolve_field(*binding, "/n/c").offset == offset_in(&object, &object.n.c));
	BOOST_TEST(desc::resolve_field(*binding, "/tint").offset == offset_in(&object, &object.tint));

	BOOST_TEST(!desc::resolve_field(*binding, "/nope").reason.empty());
	BOOST_TEST(!desc::resolve_field(*binding, "/a/b").reason.empty());
	BOOST_TEST(!desc::resolve_field(*binding, "a").reason.empty());
}

BOOST_AUTO_TEST_CASE(AnOptionalOrAListIsNotAnimatable)
{
	const auto binding = desc::bind_described<binding_test::listed>("binding_test.listed", 1, desc::schema_kind::component);
	BOOST_TEST(desc::resolve_field(*binding, "/maybe").offset == desc::k_not_animatable);
	BOOST_TEST(desc::resolve_field(*binding, "/list").offset == desc::k_not_animatable);
	BOOST_TEST(desc::resolve_field(*binding, "/list/0").reason.find("inside a list") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(APointerIsDecoded_BeforeItIsMatched)
{
	desc::schema_registry resolve;
	const auto binding = desc::bind_runtime(desc::parse_type_schema(boost::json::parse(R"json({
		"name": "mod.escaped", "kind": "component",
		"fields": [ { "name": "tilde", "key": "/a~0b", "kind": "f32" }, { "name": "slash", "key": "/c~1d", "kind": "f32" } ]
	})json").as_object()), resolve);
	BOOST_TEST(desc::resolve_field(*binding, "/a~0b").reason.empty());
	BOOST_TEST(desc::resolve_field(*binding, "/c~1d").reason.empty());
	BOOST_TEST(!desc::resolve_field(*binding, "/c/d").reason.empty());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(ScnTimelineBindingTests, binding_fixture)

BOOST_AUTO_TEST_CASE(AFloatAndAQuat_AreWrittenInPlace_WithoutOnUpdate)
{
	spin& value = reg.emplace<spin>(root);
	update_counter updates;
	reg.on_update<spin>().connect<&update_counter::on_update>(updates);

	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	scn::timeline_track rotation = track_of("test.spin", "/rotation", scn::timeline_value_type::quat, { 0.0f, 1.0f });
	const float half = std::sqrt(0.5f);
	rotation.values = { 1.0f, 0.0f, 0.0f, 0.0f, half, 0.0f, 0.0f, half };
	timeline->tracks = { speed, rotation };

	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(scn::live_tracks(*bound) == 2u);

	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(value.speed == 5.0f, boost::test_tools::tolerance(1e-5f));
	scn::apply_timeline(*bound, context(), 1.0f);
	BOOST_TEST(value.rotation.w == half, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(value.rotation.z == half, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(value.rotation.x == 0.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(updates.count == 0);
}

BOOST_AUTO_TEST_CASE(TheFovOfACamera_IsAnimatable_WithItsStringsAndTagsAround)
{
	const scn::component_entry* camera_entry = catalog.find("scn.camera");
	BOOST_REQUIRE(camera_entry && camera_entry->schema);
	const scn::camera_component object;
	const desc::resolved_field fov = desc::resolve_field(*camera_entry->schema, "/fov");
	BOOST_TEST(fov.reason.empty());
	BOOST_TEST(fov.offset != desc::k_not_animatable);
	BOOST_TEST(fov.offset == offset_in(&object, &object.fov));

	reg.emplace<scn::camera_component>(root);
	scn::timeline_track track = track_of("scn.camera", "/fov", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	track.values = { 40.0f, 80.0f };
	timeline->tracks = { track };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<scn::camera_component>(root).fov == 60.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(AnEnumTrack_PatchesItsField_OnlyWhenTheValueChanges)
{
	reg.emplace<scn::camera_component>(root);
	update_counter updates;
	reg.on_update<scn::camera_component>().connect<&update_counter::on_update>(updates);
	timeline->tracks = { projection_track({ 0.0f, 0.3f, 0.6f }, { "ortho", "ortho", "perspective" }) };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.1f);
	BOOST_TEST(updates.count == 1);
	// The next key holds the same value: nothing changes.
	scn::apply_timeline(*bound, context(), 0.4f);
	BOOST_TEST(updates.count == 1);
	scn::apply_timeline(*bound, context(), 0.7f);
	BOOST_TEST(updates.count == 2);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::perspective));
	// Back to a key of ortho, and once more to another key of the same value.
	scn::apply_timeline(*bound, context(), 0.1f);
	scn::apply_timeline(*bound, context(), 0.4f);
	BOOST_TEST(updates.count == 3);
}

BOOST_AUTO_TEST_CASE(AnEnumTrack_ChangesOnlyItsField)
{
	scn::camera_component& camera = reg.emplace<scn::camera_component>(root);
	camera.wireframe = true;
	camera.fov = 60.0f;
	timeline->tracks = { projection_track({ 0.0f, 0.5f }, { "perspective", "ortho" }) };
	auto bound = scn::bind_timeline(context());

	scn::apply_timeline(*bound, context(), 0.1f);
	scn::apply_timeline(*bound, context(), 0.9f);
	const scn::camera_component& after = reg.get<scn::camera_component>(root);
	BOOST_TEST((after.projection == scn::camera_projection::ortho));
	BOOST_TEST(after.wireframe);
	BOOST_TEST(after.fov == 60.0f);
}

BOOST_AUTO_TEST_CASE(AnEnumTrack_WritesAComponentReplacedWithinOneKey)
{
	reg.emplace<scn::camera_component>(root);
	timeline->tracks = { projection_track({ 0.0f }, { "ortho" }) };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.1f);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));

	reg.replace<scn::camera_component>(root, scn::camera_component{});
	scn::apply_timeline(*bound, context(), 0.2f);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));

	reg.remove<scn::camera_component>(root);
	reg.emplace<scn::camera_component>(root);
	scn::apply_timeline(*bound, context(), 0.3f);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));
}

BOOST_AUTO_TEST_CASE(AnUnparkedEnumTrack_PatchesOnlyAFieldThatDiffers)
{
	timeline->tracks = { projection_track({ 0.0f }, { "ortho" }) };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);
	update_counter updates;
	reg.on_update<scn::camera_component>().connect<&update_counter::on_update>(updates);

	scn::camera_component camera;
	camera.projection = scn::camera_projection::ortho;
	reg.emplace<scn::camera_component>(root, camera);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(updates.count == 0);
}

BOOST_AUTO_TEST_CASE(ANestedEnumField_IsPatchedInItsStructure)
{
	mode_holder& holder = reg.emplace<mode_holder>(root);
	holder.inner.x = 3.0f;
	scn::timeline_track mode = track_of("test.mode_holder", "/inner/projection", scn::timeline_value_type::enum_, { 0.0f });
	mode.enums = { "ortho" };
	timeline->tracks = { mode };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.0f);
	const mode_holder& after = reg.get<mode_holder>(root);
	BOOST_TEST((after.inner.projection == scn::camera_projection::ortho));
	BOOST_TEST(after.inner.x == 3.0f);
	BOOST_TEST(after.pad == 0.0f);
}

BOOST_AUTO_TEST_CASE(ATagTrack_RaisesOnUpdate_OnlyWhenTheKeyChanges)
{
	reg.emplace<scn::geometry_component>(root);
	update_counter updates;
	reg.on_update<scn::geometry_component>().connect<&update_counter::on_update>(updates);
	scn::timeline_track geometry = track_of("scn.geometry", "/geom_tag", scn::timeline_value_type::tag, { 0.0f, 0.5f });
	geometry.tags = { res::tag{ "res://meshes/a.geom.desc" }, res::tag{ "res://meshes/b.geom.desc" } };
	timeline->tracks = { geometry };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.6f);
	updates.count = 0;
	scn::apply_timeline(*bound, context(), 0.7f);
	scn::apply_timeline(*bound, context(), 0.8f);
	BOOST_TEST(updates.count == 0);
	scn::apply_timeline(*bound, context(), 0.2f);
	BOOST_TEST(updates.count == 1);
	BOOST_TEST(reg.get<scn::geometry_component>(root).geom_tag.view() == "res://meshes/a.geom.desc");
}

BOOST_AUTO_TEST_CASE(ATagTrack_WritesTheTagOfTheKey)
{
	reg.emplace<badge>(root);
	scn::timeline_track icon = track_of("test.badge", "/icon", scn::timeline_value_type::tag, { 0.0f, 0.5f });
	icon.tags = { res::tag{ "res://icons/a.png" }, res::tag{ "res://icons/b.png" } };
	timeline->tracks = { icon };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.75f);
	BOOST_TEST(reg.get<badge>(root).icon.view() == "res://icons/b.png");
	scn::apply_timeline(*bound, context(), 0.1f);
	BOOST_TEST(reg.get<badge>(root).icon.view() == "res://icons/a.png");
}

BOOST_AUTO_TEST_CASE(ABadAddress_IsABindError_AndTheTrackStaysOff)
{
	reg.emplace<spin>(root);
	reg.emplace<badge>(root);
	scn::timeline_track no_component = track_of("test.nope", "/speed", scn::timeline_value_type::float_, { 0.0f });
	no_component.values = { 1.0f };
	scn::timeline_track no_field = track_of("test.spin", "/nope", scn::timeline_value_type::float_, { 0.0f });
	no_field.values = { 1.0f };
	scn::timeline_track wrong_type = track_of("test.spin", "/speed", scn::timeline_value_type::vec3, { 0.0f });
	wrong_type.values = { 1.0f, 2.0f, 3.0f };
	scn::timeline_track optional_field = track_of("test.badge", "/maybe", scn::timeline_value_type::float_, { 0.0f });
	optional_field.values = { 1.0f };
	scn::timeline_track bad_target = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	bad_target.values = { 1.0f };
	bad_target.target = { "zz" };
	timeline->tracks = { no_component, no_field, wrong_type, optional_field, bad_target };

	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 5u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/component");
	BOOST_TEST(errors[1].pointer == "/tracks/1/path");
	BOOST_TEST(errors[2].pointer == "/tracks/2/type");
	BOOST_TEST(errors[3].pointer == "/tracks/3/path");
	BOOST_TEST(errors[3].reason.find("not animatable") != std::string::npos);
	BOOST_TEST(errors[4].pointer == "/tracks/4/target/0");
	BOOST_TEST(scn::live_tracks(*bound) == 0u);

	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<spin>(root).speed == 0.0f);
}

BOOST_AUTO_TEST_CASE(AfterTheBind_AFrameLooksNothingUpByName)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 1.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());

	const std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	const std::uint64_t lookups = scn::timeline_entity_lookups_for_tests();
	for (int frame = 0; frame < 100; ++frame) {
		scn::apply_timeline(*bound, context(), static_cast<float>(frame) / 100.0f);
	}
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves);
	BOOST_TEST(scn::timeline_entity_lookups_for_tests() == lookups);
}

BOOST_AUTO_TEST_CASE(TracksOfOneNode_LookItUpOnceAfterASpawn)
{
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 1.0f };
	speed.target = { desc::format_node_id(2) };
	scn::timeline_track on = track_of("test.spin", "/on", scn::timeline_value_type::bool_, { 0.0f });
	on.values = { 1.0f };
	on.target = speed.target;
	timeline->tracks = { speed, on };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::parked_tracks(*bound) == 2u);

	const std::uint64_t lookups = scn::timeline_entity_lookups_for_tests();
	reg.emplace<spin>(spawn_child(2));
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 2u);
	BOOST_TEST(scn::timeline_entity_lookups_for_tests() == lookups + 1);
}

BOOST_AUTO_TEST_CASE(AMissingNode_ParksTheTrack_UntilANodeIsSpawned)
{
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 4.0f, 4.0f };
	speed.target = { desc::format_node_id(2) };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	// A frame without a spawn compares two numbers and looks nothing up.
	const std::uint64_t lookups = scn::timeline_entity_lookups_for_tests();
	for (int frame = 0; frame < 10; ++frame) {
		scn::apply_timeline(*bound, context(), 0.5f);
	}
	BOOST_TEST(scn::timeline_entity_lookups_for_tests() == lookups);

	const entt::entity child = spawn_child(2);
	reg.emplace<spin>(child);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(child).speed == 4.0f);

	reg.destroy(child);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	const entt::entity again = spawn_child(2);
	reg.emplace<spin>(again);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<spin>(again).speed == 4.0f);
}

BOOST_AUTO_TEST_CASE(ANodeDestroyedAndRespawnedBetweenTwoFrames_IsWrittenOnTheNext)
{
	const entt::entity child = spawn_child(2);
	reg.emplace<spin>(child);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 6.0f };
	speed.target = { desc::format_node_id(2) };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<spin>(child).speed == 6.0f);

	reg.destroy(child);
	const entt::entity again = spawn_child(2);
	reg.emplace<spin>(again);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(again).speed == 6.0f);
}

BOOST_AUTO_TEST_CASE(AMissingComponent_ParksTheTrack_UntilItIsAdded)
{
	const entt::entity child = spawn_child(3);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 7.0f };
	speed.target = { desc::format_node_id(3) };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);

	reg.emplace<spin>(child);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(child).speed == 7.0f);
}

BOOST_AUTO_TEST_CASE(AComponentRemovedAndAddedBetweenTwoFrames_IsStillWritten)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 3.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);

	reg.remove<spin>(root);
	reg.emplace<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);
}

BOOST_AUTO_TEST_CASE(AComponentRemoved_ParksTheTrack_UntilItIsBack)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 5.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());

	reg.remove<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);
	const std::uint64_t lookups = scn::timeline_entity_lookups_for_tests();
	reg.emplace<spin>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<spin>(root).speed == 5.0f);
	// The node was known: only its component was asked for.
	BOOST_TEST(scn::timeline_entity_lookups_for_tests() == lookups);
}

BOOST_AUTO_TEST_CASE(ANewDescAnotherGameLayerOrARemovedEntry_ResolveEveryTrackAgain)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 2.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());

	std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	++generation;
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);

	auto reloaded = std::make_shared<scn::timeline_desc>();
	reloaded->duration = 1.0f;
	scn::timeline_track faster = speed;
	faster.values = { 9.0f };
	reloaded->tracks = { faster };
	scn::timeline_bind_context ctx = context();
	ctx.timeline = reloaded;
	resolves = desc::resolve_field_calls_for_tests();
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);
	BOOST_TEST(reg.get<spin>(root).speed == 9.0f);

	BOOST_REQUIRE(catalog.remove("test.badge"));
	resolves = desc::resolve_field_calls_for_tests();
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);
}

// What a clip resolves to is shared by its bindings in a world (#1474); where a binding writes and what it could not is its own.
BOOST_AUTO_TEST_CASE(BindingsOfOneClip_ResolveItOnce_AndKeepTheirOwnNodesAndErrors)
{
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	scn::timeline_track of_child = speed;
	of_child.target = { desc::format_node_id(2) };
	scn::timeline_track no_field = speed;
	no_field.path = "/nope";
	scn::timeline_track moved = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f, 1.0f });
	moved.values = { 0.0f, 0.0f, 0.0f, 4.0f, 0.0f, 0.0f };
	moved.target = of_child.target;
	timeline->tracks = { speed, of_child, no_field, moved };

	reg.emplace<spin>(root);
	const entt::entity child = spawn_child(2);
	reg.emplace<spin>(child);
	reg.emplace<scn::local_transform>(child);
	// Another skeleton: it has no node 2.
	const entt::entity other_root = reg.create();
	reg.emplace<scn::node_id_component>(other_root, scn::node_id_component{ { 7 } });
	reg.emplace<spin>(other_root);
	scn::timeline_bind_context other_ctx = context();
	other_ctx.root = other_root;

	auto whole = scn::bind_timeline(context());
	const std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	auto part = scn::bind_timeline(other_ctx);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves);
	for (const auto& bound : { whole, part }) {
		BOOST_REQUIRE_EQUAL(scn::bind_errors(*bound).size(), 1u);
		BOOST_TEST(scn::bind_errors(*bound)[0].pointer == "/tracks/2/path");
	}
	BOOST_TEST(scn::live_tracks(*whole) == 3u);
	BOOST_TEST(scn::live_tracks(*part) == 1u);
	BOOST_TEST(scn::parked_tracks(*part) == 2u);

	scn::apply_timeline(*whole, context(), 0.25f);
	scn::apply_timeline(*part, other_ctx, 0.5f);
	BOOST_TEST(reg.get<spin>(root).speed == 2.5f);
	BOOST_TEST(reg.get<spin>(child).speed == 2.5f);
	BOOST_TEST(reg.get<scn::animated_trs>(child).position.x == 1.0f);
	BOOST_TEST(reg.get<spin>(other_root).speed == 5.0f);

	// The binding that resolved the clip goes, the other one plays on.
	whole.reset();
	scn::apply_timeline(*part, other_ctx, 1.0f);
	BOOST_TEST(reg.get<spin>(other_root).speed == 10.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 2.5f);
}

// The clip object tells what is shared, not its name or address, and nothing of it outlives its last binding.
BOOST_AUTO_TEST_CASE(EachClipObject_ResolvesOnItsOwn_AndGoesWithItsLastBinding)
{
	reg.emplace<spin>(root);
	const auto clip_of = [](float value) {
		scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
		speed.values = { value };
		auto clip = std::make_shared<scn::timeline_desc>();
		clip->duration = 1.0f;
		clip->tracks = { speed };
		return clip;
	};
	scn::timeline_bind_context first = context();
	first.timeline = clip_of(1.0f);
	scn::timeline_bind_context second = context();
	auto switched = clip_of(0.0f);
	switched->tracks[0].path = "/on";
	switched->tracks[0].type = scn::timeline_value_type::bool_;
	switched->tracks[0].values = { 1.0f };
	second.timeline = switched;
	auto a = scn::bind_timeline(first);
	auto b = scn::bind_timeline(second);
	scn::apply_timeline(*a, first, 0.0f);
	scn::apply_timeline(*b, second, 0.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 1.0f);
	BOOST_TEST(reg.get<spin>(root).on);

	// More clips than the world remembers at once, each likely at the address of the one before.
	for (int i = 0; i < 100; ++i) {
		std::weak_ptr<scn::timeline_desc> gone;
		{
			scn::timeline_bind_context ctx = context();
			const auto clip = clip_of(static_cast<float>(i) + 2.0f);
			gone = clip;
			ctx.timeline = clip;
			auto bound = scn::bind_timeline(ctx);
			scn::apply_timeline(*bound, ctx, 0.0f);
			BOOST_TEST(reg.get<spin>(root).speed == static_cast<float>(i) + 2.0f);
		}
		BOOST_TEST(gone.expired());
	}

	const std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	auto again = scn::bind_timeline(first);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves);
	scn::apply_timeline(*again, first, 0.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 1.0f);
}

// Two bindings live at once: the one that rebinds first must not get back what the other still holds (#1474).
BOOST_AUTO_TEST_CASE(TwoLiveBindings_AfterAComponentIsRegisteredAnew_ShareOneNewResolve)
{
	add_component<binding_test::late>(catalog, "test.swapped");
	reg.emplace<binding_test::late>(root);
	reg.emplace<binding_test::padded_late>(root);
	scn::timeline_track speed = track_of("test.swapped", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	timeline->tracks = { speed };
	auto a = scn::bind_timeline(context());
	auto b = scn::bind_timeline(context());
	scn::apply_timeline(*a, context(), 0.1f);
	scn::apply_timeline(*b, context(), 0.2f);
	BOOST_TEST(reg.get<binding_test::late>(root).speed == 2.0f);

	BOOST_REQUIRE(catalog.remove("test.swapped"));
	add_component<binding_test::padded_late>(catalog, "test.swapped");
	const std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	const auto& now = reg.get<binding_test::padded_late>(root);
	scn::apply_timeline(*a, context(), 0.5f);
	BOOST_TEST(now.speed == 5.0f);
	scn::apply_timeline(*b, context(), 1.0f);
	BOOST_TEST(now.speed == 10.0f);
	BOOST_TEST(now.pad == 0.0f);
	BOOST_TEST(reg.get<binding_test::late>(root).speed == 2.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);
}

BOOST_AUTO_TEST_CASE(TwoLiveBindings_InAnotherGameLayer_ShareOneNewResolve)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 2.0f };
	timeline->tracks = { speed };
	auto a = scn::bind_timeline(context());
	auto b = scn::bind_timeline(context());
	++generation;
	const std::uint64_t resolves = desc::resolve_field_calls_for_tests();
	scn::apply_timeline(*a, context(), 0.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);
	scn::apply_timeline(*b, context(), 0.0f);
	BOOST_TEST(desc::resolve_field_calls_for_tests() == resolves + 1);
	BOOST_TEST(scn::live_tracks(*a) == 1u);
	BOOST_TEST(scn::live_tracks(*b) == 1u);
}

BOOST_AUTO_TEST_CASE(AComponentRegisteredAfterTheBind_IsFoundOnTheNextApply)
{
	scn::timeline_track speed = track_of("test.late", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 8.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	BOOST_REQUIRE_EQUAL(scn::bind_errors(*bound).size(), 1u);
	BOOST_TEST(scn::bind_errors(*bound)[0].pointer == "/tracks/0/component");

	add_component<binding_test::late>(catalog, "test.late");
	reg.emplace<binding_test::late>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(reg.get<binding_test::late>(root).speed == 8.0f);
}

BOOST_AUTO_TEST_CASE(ABlobOfAnotherLayout_SwitchesTheTrackOff_AndIsNotWritten)
{
	desc::schema_registry resolve;
	const auto binding = desc::bind_runtime(desc::parse_type_schema(json::parse(R"json({
		"name": "mod.sized", "kind": "component",
		"fields": [ { "name": "power", "kind": "f32" }, { "name": "icon", "kind": "res_tag" } ]
	})json").as_object()), resolve);
	BOOST_REQUIRE(catalog.add_schema_component("mod.sized", binding));
	desc::dyn_blob small;
	small.bytes.assign(2, std::byte{ 0x5a });
	scn::emplace_schema_component(reg, root, scn::schema_component_id("mod.sized"), small);

	scn::timeline_track power = track_of("mod.sized", "/power", scn::timeline_value_type::float_, { 0.0f });
	power.values = { 4.0f };
	scn::timeline_track icon = track_of("mod.sized", "/icon", scn::timeline_value_type::tag, { 0.0f });
	icon.tags = { res::tag{ "res://icons/a.png" } };
	timeline->tracks = { power, icon };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	scn::apply_timeline(*bound, context(), 0.0f);

	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 2u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/component");
	BOOST_TEST(errors[1].pointer == "/tracks/1/component");
	BOOST_TEST(scn::live_tracks(*bound) == 0u);
	const desc::dyn_blob* blob = scn::find_schema_component(reg, root, scn::schema_component_id("mod.sized"));
	BOOST_REQUIRE(blob);
	BOOST_REQUIRE_EQUAL(blob->bytes.size(), 2u);
	BOOST_TEST((blob->bytes[0] == std::byte{ 0x5a } && blob->bytes[1] == std::byte{ 0x5a }));
}

BOOST_AUTO_TEST_CASE(ARotationTrack_KeepsThePositionTheGameSet)
{
	reg.emplace<scn::local_transform>(root, scn::local_transform{ glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)) });
	scn::timeline_track rotation = track_of("transform", "/rotation", scn::timeline_value_type::quat, { 0.0f });
	const float half = std::sqrt(0.5f);
	rotation.values = { half, 0.0f, 0.0f, half };
	timeline->tracks = { rotation };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::animated_trs>(root).mask == scn::k_trs_rotation);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);

	const glm::mat4& local = reg.get<scn::local_transform>(root).local;
	BOOST_TEST(local[3].x == 1.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(local[3].y == 2.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(local[3].z == 3.0f, boost::test_tools::tolerance(1e-5f));
	// 90 degrees about z: x goes to y.
	BOOST_TEST(local[0].y == 1.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(updated.list().size() == 1u);
	BOOST_TEST(reg.get<scn::animated_trs>(root).mask == 0u);
}

BOOST_AUTO_TEST_CASE(AComponentWithoutACppType_IsWrittenAtItsBlobOffset_AndByItsTagField)
{
	desc::schema_registry resolve;
	const auto binding = desc::bind_runtime(desc::parse_type_schema(json::parse(R"json({
		"name": "mod.glow", "kind": "component",
		"fields": [ { "name": "label", "kind": "string" }, { "name": "power", "kind": "f32", "default": 1 },
			{ "name": "icon", "kind": "res_tag" } ]
	})json").as_object()), resolve);
	BOOST_REQUIRE(catalog.add_schema_component("mod.glow", binding));
	scn::emplace_schema_component(reg, root, scn::schema_component_id("mod.glow"), desc::make_blob(*binding));

	scn::timeline_track power = track_of("mod.glow", "/power", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	power.values = { 0.0f, 4.0f };
	scn::timeline_track icon = track_of("mod.glow", "/icon", scn::timeline_value_type::tag, { 0.0f, 0.5f });
	icon.tags = { res::tag{ "res://icons/a.png" }, res::tag{ "res://icons/b.png" } };
	timeline->tracks = { power, icon };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	scn::apply_timeline(*bound, context(), 0.75f);

	const desc::dyn_blob* blob = scn::find_schema_component(reg, root, scn::schema_component_id("mod.glow"));
	BOOST_REQUIRE(blob);
	json::object out;
	desc::dyn_ref ref{ const_cast<desc::dyn_blob*>(blob), 0 };
	desc::serialize(*binding, &ref, out);
	BOOST_TEST(out.at("power").to_number<double>() == 3.0, boost::test_tools::tolerance(1e-5));
	BOOST_TEST(out.at("icon").as_string() == "res://icons/b.png");
}

BOOST_AUTO_TEST_CASE(TwoTracksWritingTheSameBytes_AreABindError_NamingBoth)
{
	reg.emplace<spin>(root);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 1.0f };
	scn::timeline_track again = speed;
	again.values = { 2.0f };
	scn::timeline_track on = track_of("test.spin", "/on", scn::timeline_value_type::bool_, { 0.0f });
	on.values = { 1.0f };
	scn::timeline_track position = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f });
	position.values = { 1.0f, 2.0f, 3.0f };
	timeline->tracks = { speed, on, again, position, position };
	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 2u);
	BOOST_TEST(errors[0].pointer == "/tracks/2/path");
	BOOST_TEST(errors[0].reason.find("/tracks/0/path") != std::string::npos);
	BOOST_TEST(errors[1].pointer == "/tracks/4/path");
	BOOST_TEST(errors[1].reason.find("/tracks/3/path") != std::string::npos);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<spin>(root).speed == 1.0f);
	BOOST_TEST(reg.get<spin>(root).on);
}

BOOST_AUTO_TEST_CASE(OverlapsAmongSeveralNodes_AreNamedInTheOrderOfTheTracks_EachWithTheFirstOne)
{
	spawn_child(2);
	scn::timeline_track own = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f });
	own.values = { 1.0f, 2.0f, 3.0f };
	scn::timeline_track other = own;
	other.target = { desc::format_node_id(2) };
	scn::timeline_track scale = own;
	scale.path = "/scale";
	timeline->tracks = { own, other, scale, own, other, own };
	const auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 3u);
	const std::pair<std::string_view, std::string_view> expected[] = { { "/tracks/3/path", "/tracks/0/path" }, { "/tracks/4/path", "/tracks/1/path" },
		{ "/tracks/5/path", "/tracks/0/path" } };
	for (std::size_t i = 0; i < errors.size(); ++i) {
		BOOST_TEST(errors[i].pointer == expected[i].first);
		BOOST_TEST(errors[i].reason.find(expected[i].second) != std::string::npos, errors[i].reason);
	}
}

BOOST_AUTO_TEST_CASE(TracksOfManyNodes_InAnyOrder_LookEachNodeUpOnce_AndWriteTheirOwn)
{
	constexpr std::uint64_t nodes = 200;
	std::vector<entt::entity> spawned;
	for (std::uint64_t id = 0; id < nodes; ++id) {
		spawned.push_back(spawn_child(id + 10));
		reg.emplace<spin>(spawned.back());
	}
	for (const bool numbers : { true, false }) {
		for (std::uint64_t id = 0; id < nodes; ++id) {
			scn::timeline_track track = numbers ? track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f })
				: track_of("test.spin", "/on", scn::timeline_value_type::bool_, { 0.0f });
			track.values = { numbers ? static_cast<float>(id) : 1.0f };
			track.target = { desc::format_node_id(id + 10) };
			timeline->tracks.push_back(std::move(track));
		}
	}
	const std::uint64_t lookups = scn::timeline_entity_lookups_for_tests();
	const auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::timeline_entity_lookups_for_tests() == lookups + nodes);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 2 * nodes);
	for (std::uint64_t id = 0; id < nodes; ++id) {
		BOOST_TEST(reg.get<spin>(spawned[id]).speed == static_cast<float>(id));
		BOOST_TEST(reg.get<spin>(spawned[id]).on);
	}
}

// The transform tracks of a node are written in one pass, and one by one while a preview keeps what they overwrite (#1474):
// the same bits either way, whatever happens to the node meanwhile.
BOOST_AUTO_TEST_CASE(TransformTracks_InOnePassAndOneByOne_WriteTheSameBits)
{
	struct played_world
	{
		played_world(const scn::component_catalog& catalog, const std::shared_ptr<scn::timeline_desc>& timeline, bool one_by_one)
		{
			scn::node_index::get(reg);
			ctx.registry = &reg;
			ctx.timeline = timeline;
			ctx.catalog = &catalog;
			play_on(1);
			bound = scn::bind_timeline(ctx);
			BOOST_TEST(scn::bind_errors(*bound).empty());
			scn::keep_originals(*bound, one_by_one);
		}

		entt::entity spawn(std::vector<std::uint64_t> path)
		{
			const entt::entity node = reg.create();
			const float turn = 0.3f * static_cast<float>(path.back());
			reg.emplace<scn::local_transform>(node, scn::local_transform{ glm::rotate(
				glm::translate(glm::mat4(1.0f), glm::vec3(turn, 2.0f, -turn)), turn, glm::normalize(glm::vec3(1.0f, turn, 0.5f))) });
			reg.emplace<scn::node_id_component>(node, scn::node_id_component{ std::move(path) });
			return node;
		}

		// Another tree of the same nodes under a new root.
		void play_on(std::uint64_t root_id)
		{
			tree = root_id;
			ctx.root = spawn({ tree });
			for (const std::uint64_t id : { 2, 3, 4, 5, 6 }) spawn({ tree, id });
		}

		entt::entity node(std::uint64_t id) { return scn::node_index::get(reg).find(std::vector<std::uint64_t>{ tree, id }); }

		void frame(float t, float weight)
		{
			scn::apply_timeline(*bound, ctx, t, weight, true);
			if (over) scn::apply_timeline(*over, ctx, 1.0f - t, weight, true);
			ecs::event<scn::transform_updated> updated;
			scn::finish_transforms(reg, updated);
			moved = updated.list();
		}

		entt::registry reg;
		std::uint64_t tree = 0;
		scn::timeline_bind_context ctx;
		std::shared_ptr<scn::bound_timeline> bound;
		std::shared_ptr<scn::bound_timeline> over;
		std::vector<entt::entity> moved;
	};

	const std::vector<float> times{ 0.0f, 0.25f, 0.5f, 1.0f };
	const auto channel = [](std::uint64_t node, std::string_view path, std::vector<float> at) {
		const bool rotation = path == "/rotation";
		scn::timeline_track track = track_of("transform", std::string{ path }, rotation ? scn::timeline_value_type::quat : scn::timeline_value_type::vec3, std::move(at));
		track.target = { desc::format_node_id(node) };
		for (std::size_t key = 0; key < track.times.size(); ++key) {
			const float phase = 1.7f * static_cast<float>(key) + 0.4f * static_cast<float>(node);
			// Neither unit nor on one side: the sampler makes them so.
			if (rotation) track.values.insert(track.values.end(), { 3.0f * std::cos(phase), std::sin(phase), 0.5f * std::sin(phase), 0.1f });
			else track.values.insert(track.values.end(), { std::sin(phase), 1.5f + std::cos(phase), 0.7f + 0.1f * phase });
		}
		return track;
	};
	// All three on the same times; each on its own; one key and a step; two channels with another node's track in between;
	// a scale through 0.
	scn::timeline_track held = channel(4, "/rotation", times);
	held.interp = { { scn::timeline_interp{ .kind = scn::timeline_interp_kind::step } }, true };
	scn::timeline_track flat = channel(6, "/scale", { 0.0f, 1.0f });
	flat.values = { 1.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f };
	timeline->tracks = { channel(2, "/position", times), channel(2, "/rotation", times), channel(2, "/scale", times),
		channel(3, "/scale", { 0.0f, 1.0f }), channel(3, "/position", { 0.1f, 0.2f, 0.9f }), channel(3, "/rotation", times),
		channel(4, "/position", { 0.5f }), held,
		channel(5, "/rotation", times), flat, channel(5, "/position", times) };

	played_world in_one_pass(catalog, timeline, false);
	played_world one_by_one(catalog, timeline, true);
	const auto same_bits = [&] {
		BOOST_TEST(in_one_pass.moved.size() == one_by_one.moved.size());
		BOOST_TEST(scn::live_tracks(*in_one_pass.bound) == scn::live_tracks(*one_by_one.bound));
		BOOST_TEST(scn::parked_tracks(*in_one_pass.bound) == scn::parked_tracks(*one_by_one.bound));
		for (const std::uint64_t id : { 2, 3, 4, 5, 6 }) {
			const auto* a = in_one_pass.reg.try_get<scn::local_transform>(in_one_pass.node(id));
			const auto* b = one_by_one.reg.try_get<scn::local_transform>(one_by_one.node(id));
			BOOST_REQUIRE((a != nullptr) == (b != nullptr));
			if (a) BOOST_TEST(std::memcmp(&a->local, &b->local, sizeof(glm::mat4)) == 0, "node " << id);
			const auto* held_a = in_one_pass.reg.try_get<scn::animated_trs>(in_one_pass.node(id));
			const auto* held_b = one_by_one.reg.try_get<scn::animated_trs>(one_by_one.node(id));
			BOOST_REQUIRE((held_a != nullptr) == (held_b != nullptr));
			if (held_a) BOOST_TEST(std::memcmp(&held_a->held_rotation, &held_b->held_rotation, sizeof(glm::quat)) == 0, "node " << id);
		}
	};
	const auto play = [&](float weight = 1.0f) {
		// Forward, across the keys, back, and past both ends.
		for (const float t : { 0.0f, 0.1f, 0.24f, 0.25f, 0.26f, 0.5f, 0.77f, 1.0f, 0.3f, 0.05f, 1.5f, -0.5f, 0.6f }) {
			in_one_pass.frame(t, weight);
			one_by_one.frame(t, weight);
			BOOST_TEST_CONTEXT("t " << t << ", weight " << weight) { same_bits(); }
		}
	};

	play();
	play(0.35f);
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->reg.destroy(world->node(2));
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->spawn({ 1, 2 });
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->reg.remove<scn::local_transform>(world->node(3));
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->reg.emplace<scn::local_transform>(world->node(3));
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->reg.remove<scn::animated_trs>(world->node(4));
	play();
	for (played_world* world : { &in_one_pass, &one_by_one }) world->play_on(7);
	play();
	// A second binding of the clip writes the same nodes after the first.
	for (played_world* world : { &in_one_pass, &one_by_one }) {
		world->over = scn::bind_timeline(world->ctx);
		scn::keep_originals(*world->over, world == &one_by_one);
	}
	play();
	play(0.35f);
	play();
}

BOOST_AUTO_TEST_CASE(AnEnumEditedDuringAPreview_ToTheValueOfAnEarlierWrite_IsKept)
{
	reg.emplace<scn::camera_component>(root);
	timeline->tracks = { projection_track({ 0.0f, 0.5f }, { "ortho", "perspective" }) };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.1f);
	scn::apply_timeline(*bound, context(), 0.7f);
	BOOST_REQUIRE((reg.get<scn::camera_component>(root).projection == scn::camera_projection::perspective));

	reg.get<scn::camera_component>(root).projection = scn::camera_projection::ortho;
	scn::restore_originals(*bound, reg);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));
}

BOOST_AUTO_TEST_CASE(ACatalogChangeDuringAPreview_PutsBack_ThenKeepsAfresh)
{
	reg.emplace<spin>(root).speed = 3.0f;
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_REQUIRE(reg.get<spin>(root).speed == 5.0f);

	BOOST_REQUIRE(catalog.remove("test.badge"));
	scn::apply_timeline(*bound, context(), 0.25f);
	BOOST_TEST(reg.get<spin>(root).speed == 2.5f);
	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);
}

BOOST_AUTO_TEST_CASE(ARootChangeDuringAPreview_GivesTheOldRootItsValueBack)
{
	reg.emplace<spin>(root).speed = 3.0f;
	const entt::entity other = reg.create();
	reg.emplace<scn::node_id_component>(other, scn::node_id_component{ { 9 } });
	reg.emplace<spin>(other).speed = 4.0f;
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.5f);

	scn::timeline_bind_context moved = context();
	moved.root = other;
	scn::apply_timeline(*bound, moved, 0.5f);
	BOOST_TEST(reg.get<spin>(root).speed == 3.0f);
	BOOST_TEST(reg.get<spin>(other).speed == 5.0f);
	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<spin>(other).speed == 4.0f);
}

BOOST_AUTO_TEST_CASE(ARetargetedTrack_GivesTheNodeItLeftItsValueBack)
{
	const entt::entity first = spawn_child(2);
	reg.emplace<spin>(first).speed = 3.0f;
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.target = { "0000000000000002" };
	speed.values = { 0.0f, 10.0f };
	timeline->tracks = { speed };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_REQUIRE(reg.get<spin>(first).speed == 5.0f);

	reg.remove<scn::node_id_component>(first);
	const entt::entity second = spawn_child(2);
	reg.emplace<spin>(second).speed = 4.0f;
	scn::apply_timeline(*bound, context(), 0.5f);
	BOOST_TEST(reg.get<spin>(first).speed == 3.0f);
	BOOST_TEST(reg.get<spin>(second).speed == 5.0f);
}

BOOST_AUTO_TEST_CASE(ATransformPutBack_RaisesTransformUpdated)
{
	auto& updated = reg.ctx().emplace<ecs::event<scn::transform_updated>>();
	reg.emplace<scn::local_transform>(root, scn::local_transform{ glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 7.0f, 0.0f)) });
	scn::timeline_track position = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f, 1.0f });
	position.values = { 0.0f, 0.0f, 0.0f, 4.0f, 0.0f, 0.0f };
	timeline->tracks = { position };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.5f);
	scn::finish_transforms(reg, updated);
	updated.clear();

	scn::restore_originals(*bound, reg);
	BOOST_TEST((updated.list() == std::vector<entt::entity>{ root }));
	BOOST_TEST(reg.get<scn::local_transform>(root).local[3].y == 7.0f);
}

BOOST_AUTO_TEST_CASE(AWorldDestroyedDuringAPreview_LeavesTheBindingSafeToUseAndDrop)
{
	for (const bool binding_first : { false, true }) {
		auto world = std::make_unique<entt::registry>();
		scn::node_index::get(*world);
		const entt::entity node = world->create();
		world->emplace<scn::node_id_component>(node, scn::node_id_component{ { 1 } });
		world->emplace<spin>(node).speed = 3.0f;
		scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
		speed.values = { 0.0f, 10.0f };
		timeline->tracks = { speed };
		scn::timeline_bind_context ctx = context();
		ctx.registry = world.get();
		ctx.root = node;
		auto bound = scn::bind_timeline(ctx);
		scn::keep_originals(*bound, true);
		scn::apply_timeline(*bound, ctx, 0.5f);
		BOOST_REQUIRE(world->get<spin>(node).speed == 5.0f);
		if (binding_first) {
			bound.reset();
			// The binding went without putting back; its kept value went with it.
			BOOST_TEST(world->get<spin>(node).speed == 5.0f);
			world.reset();
			continue;
		}
		world.reset();
		scn::restore_originals(*bound, reg);
		scn::keep_originals(*bound, false);
		bound.reset();
	}
}

BOOST_AUTO_TEST_CASE(TheApplyWithoutAWeight_IsTheApplyOfWeightOneWithSteps)
{
	const float half = std::sqrt(0.5f);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f, 1.0f });
	speed.values = { 0.0f, 10.0f };
	scn::timeline_track rotation = track_of("test.spin", "/rotation", scn::timeline_value_type::quat, { 0.0f, 1.0f });
	rotation.values = { 1.0f, 0.0f, 0.0f, 0.0f, half, 0.0f, 0.0f, half };
	scn::timeline_track on = track_of("test.spin", "/on", scn::timeline_value_type::bool_, { 0.0f, 0.5f });
	on.values = { 0.0f, 1.0f };
	scn::timeline_track position = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f, 1.0f });
	position.values = { 0.0f, 0.0f, 0.0f, 4.0f, 2.0f, 1.0f };
	scn::timeline_track turn = track_of("transform", "/rotation", scn::timeline_value_type::quat, { 0.0f, 1.0f });
	turn.values = { 1.0f, 0.0f, 0.0f, 0.0f, half, half, 0.0f, 0.0f };
	turn.interp.uniform = true;
	turn.interp.segments = { scn::timeline_interp{ scn::timeline_interp_kind::slerp, { 0.0f, 0.0f, 1.0f, 1.0f }, {} } };
	timeline->tracks = { speed, rotation, on, projection_track({ 0.0f, 0.5f }, { "ortho", "perspective" }), position, turn };

	const entt::entity other = reg.create();
	reg.emplace<scn::node_id_component>(other, scn::node_id_component{ { 2 } });
	update_counter updates;
	for (const entt::entity node : { root, other }) {
		reg.emplace<spin>(node);
		reg.emplace<scn::camera_component>(node);
		reg.emplace<scn::local_transform>(node);
	}
	reg.on_update<scn::camera_component>().connect<&update_counter::on_update>(updates);
	auto first = scn::bind_timeline(context());
	scn::timeline_bind_context at_other = context();
	at_other.root = other;
	auto second = scn::bind_timeline(at_other);
	for (const float t : { 0.1f, 0.7f, 0.2f, 0.9f }) {
		updates.count = 0;
		scn::apply_timeline(*first, context(), t);
		const int plain_updates = updates.count;
		updates.count = 0;
		scn::apply_timeline(*second, at_other, t, 1.0f, true);
		BOOST_TEST(updates.count == plain_updates);
		const spin& a = reg.get<spin>(root);
		const spin& b = reg.get<spin>(other);
		BOOST_TEST(std::memcmp(&a.speed, &b.speed, sizeof(float)) == 0);
		BOOST_TEST(std::memcmp(&a.rotation, &b.rotation, sizeof(glm::quat)) == 0);
		BOOST_TEST(a.on == b.on);
		BOOST_TEST((reg.get<scn::camera_component>(root).projection == reg.get<scn::camera_component>(other).projection));
		const scn::animated_trs& ta = reg.get<scn::animated_trs>(root);
		const scn::animated_trs& tb = reg.get<scn::animated_trs>(other);
		BOOST_TEST(std::memcmp(&ta.position, &tb.position, sizeof(glm::vec3)) == 0);
		BOOST_TEST(std::memcmp(&ta.rotation, &tb.rotation, sizeof(glm::quat)) == 0);
		BOOST_TEST(ta.mask == tb.mask);
	}
}

// The public weighted apply has no snapshot: it blends from what the field holds. The player's transition blends from a
// snapshot taken on the first weighted write (scn_timeline_player_tests: ATransition_GivesTheSameValuesHoweverTheFramesAreCut).
BOOST_AUTO_TEST_CASE(AWeightBelowOne_WithoutATransition_GoesThatFarFromWhatTheFieldHolds_AndWithoutStepsLeavesThemAlone)
{
	spin& value = reg.emplace<spin>(root);
	value.speed = 2.0f;
	reg.emplace<scn::camera_component>(root);
	reg.emplace<scn::local_transform>(root, scn::local_transform{ glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 0.0f, 0.0f)) });
	const float half = std::sqrt(0.5f);
	scn::timeline_track speed = track_of("test.spin", "/speed", scn::timeline_value_type::float_, { 0.0f });
	speed.values = { 10.0f };
	scn::timeline_track rotation = track_of("test.spin", "/rotation", scn::timeline_value_type::quat, { 0.0f });
	rotation.values = { half, 0.0f, 0.0f, half };
	scn::timeline_track on = track_of("test.spin", "/on", scn::timeline_value_type::bool_, { 0.0f });
	on.values = { 1.0f };
	scn::timeline_track position = track_of("transform", "/position", scn::timeline_value_type::vec3, { 0.0f });
	position.values = { 10.0f, 0.0f, 0.0f };
	timeline->tracks = { speed, rotation, on, position, projection_track({ 0.0f }, { "ortho" }) };
	auto bound = scn::bind_timeline(context());
	BOOST_REQUIRE(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.0f, 0.25f, false);
	BOOST_TEST(reg.get<spin>(root).speed == 4.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!reg.get<spin>(root).on);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::perspective));
	BOOST_TEST(reg.get<scn::animated_trs>(root).position.x == 4.0f, boost::test_tools::tolerance(1e-5f));
	// A quarter of the way from no turn to 90 degrees about z.
	const glm::quat turned = reg.get<spin>(root).rotation;
	BOOST_TEST(glm::degrees(glm::angle(turned)) == 22.5f, boost::test_tools::tolerance(1e-3f));

	scn::apply_timeline(*bound, context(), 0.0f, 0.5f, true);
	BOOST_TEST(reg.get<spin>(root).on);
	BOOST_TEST((reg.get<scn::camera_component>(root).projection == scn::camera_projection::ortho));
	// From what the frame's earlier write left in animated_trs: 4 -> 10 halfway.
	BOOST_TEST(reg.get<scn::animated_trs>(root).position.x == 7.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(AWeightedQuat_TakesTheShortWay_AndAZeroStartGivesTheSample)
{
	spin& value = reg.emplace<spin>(root);
	// 10 degrees about z one way, the key 10 degrees the other way written as its negation (the same rotation).
	const float c = std::cos(glm::radians(5.0f));
	const float sn = std::sin(glm::radians(5.0f));
	value.rotation = glm::quat(c, 0.0f, 0.0f, sn);
	scn::timeline_track rotation = track_of("test.spin", "/rotation", scn::timeline_value_type::quat, { 0.0f });
	rotation.values = { -c, 0.0f, 0.0f, sn };
	timeline->tracks = { rotation };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f, 0.5f, true);
	BOOST_TEST(glm::degrees(glm::angle(reg.get<spin>(root).rotation)) < 1e-2f);

	reg.get<spin>(root).rotation = glm::quat(0.0f, 0.0f, 0.0f, 0.0f);
	scn::apply_timeline(*bound, context(), 0.0f, 0.5f, true);
	const glm::quat written = reg.get<spin>(root).rotation;
	BOOST_TEST(std::fabs(std::fabs(written.w) - c) < 1e-5f);
	BOOST_TEST(std::fabs(std::fabs(written.z) - sn) < 1e-5f);
}

BOOST_AUTO_TEST_CASE(AWeightedTransformRotation_SlerpsFromTheMatrix)
{
	reg.emplace<scn::local_transform>(root);
	const float half = std::sqrt(0.5f);
	scn::timeline_track rotation = track_of("transform", "/rotation", scn::timeline_value_type::quat, { 0.0f });
	rotation.values = { half, 0.0f, 0.0f, half };
	timeline->tracks = { rotation };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f, 0.5f, true);
	const glm::quat turned = reg.get<scn::animated_trs>(root).rotation;
	BOOST_TEST(glm::degrees(glm::angle(turned)) == 45.0f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(std::fabs(glm::axis(turned).z) == 1.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(AMaterialTrack_WritesTheObjectsOwnParameter_NotItsMaterial)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f, 1.0f });
	emissive.values = { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f };
	scn::timeline_track shininess = track_of("material", "/uniforms/shininess", scn::timeline_value_type::float_, { 0.0f });
	shininess.values = { 8.0f };
	timeline->tracks = { emissive, shininess };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, context(), 0.5f);
	const auto& own = reg.get<scn::material_params_override>(root);
	BOOST_TEST(own.mask == ((1u << 1) | (1u << 2)));
	BOOST_TEST(own.values[1].x == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(own.values[1].y == 0.25f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(own.values[2].x == 8.0f);
	// The material is the one every object of it shares: a track never touches it.
	BOOST_TEST(!reg.get<scn::material_desc_component>(root).mlt_desc.is_valid());
}

BOOST_AUTO_TEST_CASE(AMaterialTrack_OfAParameterTheShaderDoesNotDeclare_OrOfAnotherType_IsABindError)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 1.0f };
	scn::timeline_track shininess = track_of("material", "/uniforms/shininess", scn::timeline_value_type::color, { 0.0f });
	shininess.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::vec4, { 0.0f });
	albedo.values = { 1.0f, 0.0f, 0.0f, 1.0f };
	timeline->tracks = { glow, shininess, albedo };
	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 2u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/path");
	BOOST_TEST(errors[0].reason.find("declares no parameter 'glow'") != std::string::npos);
	BOOST_TEST(errors[1].pointer == "/tracks/1/type");
	// A color parameter takes vec4 keys too.
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
}

BOOST_AUTO_TEST_CASE(AMaterialTrack_OnAnObjectWithoutAMaterial_IsParked_UntilItHasOne)
{
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*bound).empty());
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::parked_tracks(*bound) == 1u);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));

	reg.emplace<scn::material_desc_component>(root);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::parked_tracks(*bound) == 0u);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == (1u << 1));
}

BOOST_AUTO_TEST_CASE(AWorldWhoseMaterialsAModulesCompilerMakes_RefusesMaterialTracks_AnotherCompilerBindsAgain)
{
	reg.emplace<scn::material_desc_component>(root);
	rnd::material_params_state compiler;
	compiler.phong = false;
	reg.ctx().insert_or_assign(scn::material_params_layout{ &compiler });
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/component");
	BOOST_TEST(errors[0].reason.find("module's material compiler") != std::string::npos);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));

	// The engine's compiler again (render_system::set_material_compiler): the next frame binds and writes.
	compiler.phong = true;
	++compiler.generation;
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == (1u << 1));
}

BOOST_AUTO_TEST_CASE(TwoLiveBindings_UnderAnotherMaterialCompiler_BothBindAgain)
{
	reg.emplace<scn::material_desc_component>(root);
	rnd::material_params_state compiler;
	compiler.phong = false;
	reg.ctx().insert_or_assign(scn::material_params_layout{ &compiler });
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto a = scn::bind_timeline(context());
	auto b = scn::bind_timeline(context());
	BOOST_TEST(scn::bind_errors(*a).size() == 1u);
	BOOST_TEST(scn::bind_errors(*b).size() == 1u);

	compiler.phong = true;
	++compiler.generation;
	for (const auto& bound : { a, b }) {
		scn::apply_timeline(*bound, context(), 0.0f);
		BOOST_TEST(scn::bind_errors(*bound).empty());
		BOOST_TEST(scn::live_tracks(*bound) == 1u);
	}

	compiler.phong = false;
	++compiler.generation;
	for (const auto& bound : { a, b }) {
		scn::apply_timeline(*bound, context(), 0.0f);
		BOOST_TEST(scn::bind_errors(*bound).size() == 1u);
		BOOST_TEST(scn::live_tracks(*bound) == 0u);
	}
}

BOOST_AUTO_TEST_CASE(TwoMaterialTracksOfOneParameter_AreABindError)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track first = track_of("material", "/uniforms/alpha_cutoff", scn::timeline_value_type::float_, { 0.0f });
	first.values = { 0.5f };
	scn::timeline_track second = first;
	timeline->tracks = { first, second };
	auto bound = scn::bind_timeline(context());
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].pointer == "/tracks/1/path");
}

BOOST_AUTO_TEST_CASE(APreviewOfASlotTheGameSet_PutsTheGamesValueBack_UnlessItChangedSince)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::material_params_override set_before;
	set_before.block = rnd::shared_phong_block();
	set_before.mask = 1u << 1;
	set_before.values[1] = glm::vec4{ 0.25f };
	reg.emplace<scn::material_params_override>(root, set_before);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());

	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].x == 1.0f);
	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == (1u << 1));
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].x == 0.25f);

	// The game wrote the slot during the preview: its value stays.
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.0f);
	reg.get<scn::material_params_override>(root).values[1] = glm::vec4{ 0.5f };
	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].x == 0.5f);
}

BOOST_AUTO_TEST_CASE(APreviewThatMovesToAnotherWorld_PutsTheFirstWorldsSlotBackThere)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.all_of<scn::material_params_override>(root));

	entt::registry other;
	scn::node_index::get(other);
	const entt::entity other_root = other.create();
	other.emplace<scn::node_id_component>(other_root, scn::node_id_component{ { 1 } });
	other.emplace<scn::material_desc_component>(other_root);
	scn::timeline_bind_context moved = context();
	moved.registry = &other;
	moved.root = other_root;
	scn::apply_timeline(*bound, moved, 0.0f);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
	BOOST_TEST(other.all_of<scn::material_params_override>(other_root));
	scn::restore_originals(*bound, other);
	BOOST_TEST(!other.all_of<scn::material_params_override>(other_root));
}

BOOST_AUTO_TEST_CASE(ARebindThatDropsAMaterialTrack_TakesItsSlotOffAtOnce)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	scn::timeline_track shininess = track_of("material", "/uniforms/shininess", scn::timeline_value_type::float_, { 0.0f });
	shininess.values = { 4.0f };
	timeline->tracks = { emissive, shininess };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == ((1u << 1) | (1u << 2)));

	// A reloaded clip without the emissive track.
	timeline = std::make_shared<scn::timeline_desc>();
	timeline->duration = 1.0f;
	timeline->tracks = { shininess };
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == (1u << 2));
}

BOOST_AUTO_TEST_CASE(ARebindThatDropsAMaterialTrack_LeavesTheSlot_WhenSomeoneWroteItSince)
{
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());
	scn::apply_timeline(*bound, context(), 0.0f);
	// A tween, or another player, writes the slot after this one.
	reg.get<scn::material_params_override>(root).values[1] = glm::vec4{ 0.5f };

	timeline = std::make_shared<scn::timeline_desc>();
	timeline->duration = 1.0f;
	scn::apply_timeline(*bound, context(), 0.0f);
	const auto& own = reg.get<scn::material_params_override>(root);
	BOOST_TEST(own.mask == (1u << 1));
	BOOST_TEST(own.values[1].x == 0.5f);
}

BOOST_AUTO_TEST_CASE(APreviewsMaterialParameters_GoOnRestore_WhatTheGameSetStays)
{
	reg.emplace<scn::material_desc_component>(root);
	// Set by a game (Play) before the preview: not the preview's to take off.
	scn::material_params_override set_before;
	set_before.block = rnd::shared_phong_block();
	set_before.mask = 1u << 0;
	set_before.values[0] = glm::vec4{ 0.25f };
	reg.emplace<scn::material_params_override>(root, set_before);

	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	timeline->tracks = { emissive };
	auto bound = scn::bind_timeline(context());
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == ((1u << 0) | (1u << 1)));

	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<scn::material_params_override>(root).mask == (1u << 0));
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[0].x == 0.25f);

	// An object that had none of its own gets back to none: the component goes.
	reg.remove<scn::material_params_override>(root);
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, context(), 0.0f);
	BOOST_TEST(reg.all_of<scn::material_params_override>(root));
	scn::restore_originals(*bound, reg);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(ScnTimelineBindingDescTests, material_fixture)

BOOST_AUTO_TEST_CASE(ADescReferenceTrack_ReadsTheMaterialOfTheKey)
{
	put("a.mat.desc", R"({ "__type": "material_desc" })");
	put("b.mat.desc", R"({ "__type": "material_desc" })");
	put("swap.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "target": [], "component": "scn.material_desc", "path": "/mlt_desc", "type": "tag",
			"times": [0.0, 0.5], "tags": ["memory://t/a.mat.desc", "memory://t/b.mat.desc"] } ] })");
	std::shared_ptr<scn::timeline_desc> timeline = load<scn::timeline_desc>(tag_of("swap.anim.desc"));
	BOOST_REQUIRE(timeline);

	const entt::entity root = reg.create();
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = root;
	ctx.timeline = timeline;
	ctx.catalog = &catalog;
	ctx.resources = rs.get();
	ctx.descs = descs.get();
	auto bound = scn::bind_timeline(ctx);
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, ctx, 0.75f);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<scn::material_desc_component>(root).mlt_desc.get_tag().view() == "memory://t/b.mat.desc");
	scn::apply_timeline(*bound, ctx, 0.25f);
	BOOST_TEST(reg.get<scn::material_desc_component>(root).mlt_desc.get_tag().view() == "memory://t/a.mat.desc");
}

BOOST_AUTO_TEST_CASE(ARefusedReference_SwitchesTheTrackOffAtItsKey_WithoutOnUpdate)
{
	// A timeline whose key names the timeline itself: get_field_desc refuses a desc that refers to itself.
	put("self.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "target": [], "component": "scn.material_desc", "path": "/mlt_desc", "type": "tag",
			"times": [0.0], "tags": ["memory://t/self.anim.desc"] } ] })");
	std::shared_ptr<scn::timeline_desc> timeline = load<scn::timeline_desc>(tag_of("self.anim.desc"));
	BOOST_REQUIRE(timeline);

	const entt::entity root = reg.create();
	reg.emplace<scn::material_desc_component>(root);
	update_counter updates;
	reg.on_update<scn::material_desc_component>().connect<&update_counter::on_update>(updates);
	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = root;
	ctx.timeline = timeline;
	ctx.catalog = &catalog;
	ctx.resources = rs.get();
	ctx.descs = descs.get();
	auto bound = scn::bind_timeline(ctx);
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].pointer == "/tracks/0/tags/0");
	BOOST_TEST(updates.count == 0);
	BOOST_TEST(scn::live_tracks(*bound) == 0u);
	BOOST_TEST(!reg.get<scn::material_desc_component>(root).mlt_desc.is_valid());
}

BOOST_AUTO_TEST_CASE(AnObjectsOwnEmissive_GoesOverItsMaterials_AndBlendsFromIt)
{
	// Runtime over authored: the object's own value is drawn over its material's, an instance material (#1403) too; a
	// weighted write starts from what the material gives while the object has no value of its own.
	put("red.mat.desc", R"({ "__type": "material_desc", "uniforms": { "emissive": [1.0, 0.0, 0.0, 1.0] } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("red.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());

	auto timeline = std::make_shared<scn::timeline_desc>();
	timeline->duration = 1.0f;
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 0.0f, 1.0f, 0.0f, 1.0f };
	timeline->tracks = { emissive };
	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = root;
	ctx.timeline = timeline;
	ctx.catalog = &catalog;
	auto bound = scn::bind_timeline(ctx);
	BOOST_TEST(scn::bind_errors(*bound).empty());

	scn::apply_timeline(*bound, ctx, 0.0f, 0.5f, true);
	const glm::vec4 halfway = reg.get<scn::material_params_override>(root).values[1];
	BOOST_TEST(halfway.x == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(halfway.y == 0.5f, boost::test_tools::tolerance(1e-5f));
	// The material keeps its red.
	BOOST_TEST(drawn.mlt_desc.get()->uniform_floats("emissive")->at(0) == 1.0f);
	BOOST_TEST(drawn.mlt_desc.get()->uniform_floats("emissive")->at(1) == 0.0f);
}

namespace
{
	std::shared_ptr<scn::bound_timeline> bind_material_track(entt::registry& reg, const scn::component_catalog& catalog, entt::entity root,
		scn::timeline_track track, scn::timeline_bind_context& ctx)
	{
		auto timeline = std::make_shared<scn::timeline_desc>();
		timeline->duration = 1.0f;
		timeline->tracks = { std::move(track) };
		ctx.registry = &reg;
		ctx.root = root;
		ctx.timeline = timeline;
		ctx.catalog = &catalog;
		return scn::bind_timeline(ctx);
	}
}

namespace
{
	// What a weight-0 blend of `track` writes: the value the object draws the parameter with before the clip.
	glm::vec4 material_start(entt::registry& reg, const scn::component_catalog& catalog, entt::entity entity, scn::timeline_track track,
		std::uint8_t slot)
	{
		scn::timeline_bind_context ctx;
		auto bound = bind_material_track(reg, catalog, entity, std::move(track), ctx);
		scn::apply_timeline(*bound, ctx, 0.0f, 0.0f, true);
		const glm::vec4 start = reg.get<scn::material_params_override>(entity).values[slot];
		reg.remove<scn::material_params_override>(entity);
		return start;
	}
}

BOOST_AUTO_TEST_CASE(AnAlbedoOfATexturedMaterial_StartsAtNoTint_AnUnloadedOneAtTheDefault)
{
	// The map is the color and the object's albedo tints it: a blend starts from no tint, not from the material's albedo.
	put("textured.mat.desc", R"({ "__type": "material_desc", "defines": ["USE_TXM_AS_DIFFUSE"], "uniforms": { "albedo": [1.0, 0.0, 0.0, 1.0] } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("textured.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::color, { 0.0f });
	albedo.values = { 0.0f, 0.0f, 0.0f, 1.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, albedo, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f, 0.0f, true);
	const glm::vec4 start = reg.get<scn::material_params_override>(root).values[0];
	BOOST_TEST(start.x == 1.0f);
	BOOST_TEST(start.y == 1.0f);

	// No material loaded yet: material_desc's default albedo, white.
	const entt::entity bare = reg.create();
	reg.emplace<scn::material_desc_component>(bare);
	scn::timeline_bind_context bare_ctx;
	auto bare_bound = bind_material_track(reg, catalog, bare, albedo, bare_ctx);
	scn::apply_timeline(*bare_bound, bare_ctx, 0.0f, 0.0f, true);
	BOOST_TEST(reg.get<scn::material_params_override>(bare).values[0].y == 1.0f);
}

// #2044: the map of a metal/rough material multiplies its colour, so the object's own colour starts from the material's: a clip
// that fades in must not turn a red thing white first.
BOOST_AUTO_TEST_CASE(TheColourOfAMetalRoughMaterialWithAMap_StartsAtTheMaterials)
{
	put("mapped.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/pbr.frag",
		"parameters": [ { "name": "albedo", "type": "color", "default": [1.0, 1.0, 1.0, 1.0] } ],
		"samplers": [ { "slot": 0, "name": "base_color", "define": "USE_BASE_COLOR_MAP" } ] })");
	put("mapped.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/mapped.shader.desc", "defines": ["USE_BASE_COLOR_MAP"],
		"uniforms": { "albedo": [1.0, 0.0, 0.0, 1.0] } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("mapped.shader.desc")).get());
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("mapped.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	BOOST_REQUIRE(drawn.mlt_desc.get()->shader.get());
	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::color, { 0.0f });
	albedo.values = { 0.0f, 0.0f, 1.0f, 1.0f };
	const glm::vec4 start = material_start(reg, catalog, root, albedo, 0);
	BOOST_TEST(start.x == 1.0f);
	BOOST_TEST(start.y == 0.0f);
}

// #1461: a blend starts where the compiler packs the material (pack_material_params): a shader that declares parameters
// gives its declared default to a value the material lacks, and the const fallback of phong_model_lib.frag to a name it
// does not declare, whatever the material holds under that name.
BOOST_AUTO_TEST_CASE(AMaterialParameter_StartsAtTheDeclaredDefault_OrAtTheFallbackOfAnUndeclaredName)
{
	put("declared.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "shininess", "type": "float", "default": 10.0 }, { "name": "emissive", "type": "color", "default": [0.0, 0.5, 0.0, 1.0] } ] })");
	put("declared.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/declared.shader.desc",
		"uniforms": { "albedo": [1.0, 0.0, 0.0, 1.0] } })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("declared.shader.desc")).get());
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("declared.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	BOOST_REQUIRE(drawn.mlt_desc.get()->shader.get());

	scn::timeline_track shininess = track_of("material", "/uniforms/shininess", scn::timeline_value_type::float_, { 0.0f });
	shininess.values = { 50.0f };
	BOOST_TEST(material_start(reg, catalog, root, shininess, 0).x == 10.0f);

	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	const glm::vec4 glow = material_start(reg, catalog, root, emissive, 1);
	BOOST_TEST(glow.x == 0.0f);
	BOOST_TEST(glow.y == 0.5f);

	// albedo is not declared: the shader draws its fallback, white, not the material's red.
	const std::array<float, 4> white = scn::timeline_material_now(reg, root, "albedo");
	BOOST_TEST(white[1] == 1.0f);
	BOOST_TEST(white[2] == 1.0f);
}

// A value whose count of numbers does not fit the parameter is not packed: the blend starts at the default instead.
BOOST_AUTO_TEST_CASE(AMaterialValueOfAnotherSize_StartsAtTheDefault)
{
	put("odd.mat.desc", R"({ "__type": "material_desc", "uniforms": { "albedo": [0.0, 0.0, 0.0], "shininess": [5.0, 6.0] } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("odd.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());

	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::color, { 0.0f });
	albedo.values = { 0.5f, 0.5f, 0.5f, 1.0f };
	BOOST_TEST(material_start(reg, catalog, root, albedo, 0).x == 1.0f);
	scn::timeline_track shininess = track_of("material", "/uniforms/shininess", scn::timeline_value_type::float_, { 0.0f });
	shininess.values = { 8.0f };
	BOOST_TEST(material_start(reg, catalog, root, shininess, 2).x == 32.0f);
}

// #1556: a material whose shader does not read an object's value of the parameter warns; the track stays on. What the
// shader reads is known once a program of it was built: the render system's table, in the world's ctx.
BOOST_AUTO_TEST_CASE(AParameterTheMaterialsShaderDoesNotRead_IsAWarning_UntilItReadsIt)
{
	rnd::shader_object_params programs;
	reg.ctx().insert_or_assign(scn::material_params_layout{ nullptr, &programs });
	const res::tag fragment{ "memory://t/no_object_params.frag" };
	put("own.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "memory://t/no_object_params.frag" })");
	put("own.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/own.shader.desc" })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("own.shader.desc")).get());
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("own.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());

	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 0.0f, 1.0f, 0.0f, 1.0f };

	// Not built yet: nothing is known, nothing is said.
	{
		scn::timeline_bind_context ctx;
		auto bound = bind_material_track(reg, catalog, root, emissive, ctx);
		scn::apply_timeline(*bound, ctx, 0.0f);
		BOOST_TEST(scn::bind_errors(*bound).empty());
	}

	// Built: it reads the object's albedo only.
	programs.remember(fragment, rnd::object_param_reads{ false, { "albedo" } });
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, emissive, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].warning);
	BOOST_TEST(errors[0].reason.find("does not read an object's emissive") != std::string::npos);
	BOOST_TEST(errors[0].reason.find("param_emissive()") != std::string::npos);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);

	// The shader was changed to read it and built again: the warning goes.
	programs.remember(fragment, rnd::object_param_reads{ false, { "albedo", "emissive" } });
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).empty());
}

// A shader without phong_model_lib.frag reads none of the four: every parameter's track warns.
BOOST_AUTO_TEST_CASE(AShaderWithoutThePhongLibrary_WarnsOnEveryParameter)
{
	rnd::shader_object_params programs;
	reg.ctx().insert_or_assign(scn::material_params_layout{ nullptr, &programs });
	put("plain.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "memory://t/plain.frag" })");
	put("plain.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/plain.shader.desc" })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("plain.shader.desc")).get());
	programs.remember(res::tag{ "memory://t/plain.frag" }, rnd::object_params_read("void main() {}\n"));
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("plain.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());

	struct param { const char* path; scn::timeline_value_type type; std::vector<float> values; const char* name; };
	const param params[] = {
		{ "/uniforms/albedo", scn::timeline_value_type::color, { 1.0f, 0.0f, 0.0f, 1.0f }, "albedo" },
		{ "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f, 1.0f, 0.0f, 1.0f }, "emissive" },
		{ "/uniforms/shininess", scn::timeline_value_type::float_, { 8.0f }, "shininess" },
		{ "/uniforms/alpha_cutoff", scn::timeline_value_type::float_, { 0.5f }, "alpha_cutoff" },
	};
	for (const param& each : params) {
		scn::timeline_track track = track_of("material", each.path, each.type, { 0.0f });
		track.values = each.values;
		scn::timeline_bind_context ctx;
		auto bound = bind_material_track(reg, catalog, root, track, ctx);
		scn::apply_timeline(*bound, ctx, 0.0f);
		const auto errors = scn::bind_errors(*bound);
		BOOST_REQUIRE_EQUAL(errors.size(), 1u);
		BOOST_TEST(errors[0].warning);
		BOOST_CHECK_MESSAGE(errors[0].reason.find(std::string{ "does not read an object's " } + each.name) != std::string::npos, each.path);
	}
}

// The alpha test and the diffuse map are decided by the shader's declaration and defines as well as the material's.
BOOST_AUTO_TEST_CASE(TheShadersDeclaredCutoffAndDefines_DecideTheWarningAndTheTint)
{
	put("cut.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "alpha_cutoff", "type": "float", "default": 0.5 } ] })");
	put("uncut.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "alpha_cutoff", "type": "float", "default": 0.0 } ] })");
	put("mapped.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"defines": ["USE_TXM_AS_DIFFUSE"] })");
	put("cut.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/cut.shader.desc" })");
	put("uncut.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/uncut.shader.desc" })");
	put("mapped.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/mapped.shader.desc", "uniforms": { "albedo": [1.0, 0.0, 0.0, 1.0] } })");
	for (const char* shader : { "cut.shader.desc", "uncut.shader.desc", "mapped.shader.desc" }) {
		BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of(shader)).get());
	}

	scn::timeline_track cutoff = track_of("material", "/uniforms/alpha_cutoff", scn::timeline_value_type::float_, { 0.0f });
	cutoff.values = { 0.25f };
	const auto warnings_of = [&](const char* material) {
		const entt::entity entity = reg.create();
		auto& drawn = reg.emplace<scn::material_desc_component>(entity);
		drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of(material));
		BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());
		scn::timeline_bind_context ctx;
		auto bound = bind_material_track(reg, catalog, entity, cutoff, ctx);
		scn::apply_timeline(*bound, ctx, 0.0f);
		return scn::bind_errors(*bound).size();
	};
	BOOST_TEST(warnings_of("cut.mat.desc") == 0u);
	BOOST_TEST(warnings_of("uncut.mat.desc") == 1u);

	const entt::entity mapped = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(mapped);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("mapped.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());
	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::color, { 0.0f });
	albedo.values = { 0.0f, 0.0f, 0.0f, 1.0f };
	BOOST_TEST(material_start(reg, catalog, mapped, albedo, 0).y == 1.0f);
}

BOOST_AUTO_TEST_CASE(AnInstanceMaterial_IsWhereTheObjectsOwnValueStarts_ItsValueIsDrawnOverIt)
{
	// #1403: an instance material is a material of its own over its parent; the object's value lies over it in turn.
	put("base.mat.desc", R"({ "__type": "material_desc", "uniforms": { "emissive": [1.0, 0.0, 0.0, 1.0] } })");
	put("instance.mat.desc", R"({ "__type": "material_desc", "__parent": "memory://t/base.mat.desc", "uniforms": { "emissive": [0.0, 0.0, 1.0, 1.0] } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("instance.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	BOOST_REQUIRE(drawn.mlt_desc.get()->uniform_floats("emissive")->at(2) == 1.0f);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 0.0f, 1.0f, 0.0f, 1.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, emissive, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f, 0.5f, true);
	const glm::vec4 own = reg.get<scn::material_params_override>(root).values[1];
	BOOST_TEST(own.y == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(own.z == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(own.x == 0.0f);
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].y == 1.0f);
	BOOST_TEST(drawn.mlt_desc.get()->uniform_floats("emissive")->at(2) == 1.0f);
}

BOOST_AUTO_TEST_CASE(AParameterTheMaterialDoesNotDrawWith_IsAWarning_AndTheTrackStaysOn)
{
	put("opaque.mat.desc", R"({ "__type": "material_desc", "queue": "opaque", "uniforms": { "alpha_cutoff": 0.0 } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("opaque.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());

	scn::timeline_track cutoff = track_of("material", "/uniforms/alpha_cutoff", scn::timeline_value_type::float_, { 0.0f });
	cutoff.values = { 0.5f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, cutoff, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].warning);
	BOOST_TEST(errors[0].reason.find("no alpha test") != std::string::npos);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[2].y == 0.5f);

	scn::timeline_track albedo = track_of("material", "/uniforms/albedo", scn::timeline_value_type::color, { 0.0f });
	albedo.values = { 1.0f, 1.0f, 1.0f, 0.5f };
	scn::timeline_bind_context albedo_ctx;
	auto see_through = bind_material_track(reg, catalog, root, albedo, albedo_ctx);
	scn::apply_timeline(*see_through, albedo_ctx, 0.0f);
	scn::apply_timeline(*see_through, albedo_ctx, 0.0f);
	errors = scn::bind_errors(*see_through);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].warning);
	BOOST_TEST(errors[0].reason == "alpha has no effect in the opaque queue");
	BOOST_TEST(scn::live_tracks(*see_through) == 1u);
}

BOOST_AUTO_TEST_CASE(AMaterialsWarning_ComesAndGoes_WithTheMaterialTheObjectDraws)
{
	put("untested.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.0 } })");
	put("tested.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.5 } })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	const auto untested = require_loaded<scn::material_desc>(tag_of("untested.mat.desc"));
	const auto tested = require_loaded<scn::material_desc>(tag_of("tested.mat.desc"));
	BOOST_REQUIRE(untested.get() && tested.get());
	drawn.mlt_desc = untested;

	scn::timeline_track cutoff = track_of("material", "/uniforms/alpha_cutoff", scn::timeline_value_type::float_, { 0.0f });
	cutoff.values = { 0.25f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, cutoff, ctx);
	// Already at the bind.
	BOOST_REQUIRE_EQUAL(scn::bind_errors(*bound).size(), 1u);
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).size() == 1u);

	reg.get<scn::material_desc_component>(root).mlt_desc = tested;
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).empty());

	reg.get<scn::material_desc_component>(root).mlt_desc = untested;
	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(errors[0].warning);
	BOOST_TEST(scn::live_tracks(*bound) == 1u);
}

BOOST_AUTO_TEST_CASE(TwoPreviewsOfOneMaterialSlot_PutTheGamesValueBack_WhicheverStopsFirst)
{
	for (const bool first_stops_first : { true, false }) {
		BOOST_TEST_CONTEXT("first stops first: " << first_stops_first)
		{
			const entt::entity root = reg.create();
			reg.emplace<scn::material_desc_component>(root);
			scn::material_params_override set_before;
			set_before.block = rnd::shared_phong_block();
			set_before.mask = 1u << 1;
			set_before.values[1] = glm::vec4{ 0.25f };
			reg.emplace<scn::material_params_override>(root, set_before);

			scn::timeline_track red = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
			red.values = { 1.0f, 0.0f, 0.0f, 1.0f };
			scn::timeline_track green = red;
			green.values = { 0.0f, 1.0f, 0.0f, 1.0f };
			scn::timeline_bind_context first_ctx;
			scn::timeline_bind_context second_ctx;
			auto first = bind_material_track(reg, catalog, root, red, first_ctx);
			auto second = bind_material_track(reg, catalog, root, green, second_ctx);
			scn::keep_originals(*first, true);
			scn::keep_originals(*second, true);
			scn::apply_timeline(*first, first_ctx, 0.0f);
			scn::apply_timeline(*second, second_ctx, 0.0f);
			BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].y == 1.0f);

			scn::restore_originals(first_stops_first ? *first : *second, reg);
			BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].y == 1.0f);
			scn::restore_originals(first_stops_first ? *second : *first, reg);
			const auto& own = reg.get<scn::material_params_override>(root);
			BOOST_TEST(own.mask == (1u << 1));
			BOOST_TEST(own.values[1].x == 0.25f);
			BOOST_TEST(own.values[1].y == 0.25f);
		}
	}
}

// #1676: a parameter of the shader's own, laid out where its block has it, for one of two objects of one material.
BOOST_AUTO_TEST_CASE(AParameterTheShaderDeclares_IsWrittenForItsObjectAlone)
{
	put("glow.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "albedo", "type": "color" }, { "name": "shift", "type": "vec3" }, { "name": "glow", "type": "float", "default": 0.5 },
			{ "name": "scale", "type": "vec2" } ] })");
	put("glow.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/glow.shader.desc", "uniforms": { "glow": 2.0 } })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("glow.shader.desc")).get());
	const auto material = require_loaded<scn::material_desc>(tag_of("glow.mat.desc"));
	BOOST_REQUIRE(material.get() && material.get()->shader.get());
	const entt::entity root = reg.create();
	const entt::entity other = reg.create();
	reg.emplace<scn::material_desc_component>(root).mlt_desc = material;
	reg.emplace<scn::material_desc_component>(other).mlt_desc = material;

	auto timeline = std::make_shared<scn::timeline_desc>();
	timeline->duration = 1.0f;
	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 4.0f };
	scn::timeline_track scale = track_of("material", "/uniforms/scale", scn::timeline_value_type::vec2, { 0.0f });
	scale.values = { 7.0f, 9.0f };
	timeline->tracks = { glow, scale };
	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = root;
	ctx.timeline = timeline;
	ctx.catalog = &catalog;
	auto bound = scn::bind_timeline(ctx);
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST(scn::live_tracks(*bound) == 2u);

	// Halfway from the material's 2.
	scn::apply_timeline(*bound, ctx, 0.0f, 0.5f, true);
	const auto& own = reg.get<scn::material_params_override>(root);
	BOOST_REQUIRE(own.block);
	BOOST_TEST((*own.block == material.get()->shader.get()->material()));
	BOOST_TEST(own.mask == ((1u << 2) | (1u << 3)));
	BOOST_TEST(own.values[1].w == 3.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(own.values[1].x == 0.0f);
	BOOST_TEST(own.values[2].y == 4.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!reg.all_of<scn::material_params_override>(other));
	BOOST_TEST(material.get()->uniform_floats("glow")->at(0) == 2.0f);
}

BOOST_AUTO_TEST_CASE(AParameterPastWhatAnObjectHolds_IsABindErrorThatSaysSo)
{
	std::string parameters;
	for (int i = 0; i < 7; ++i) parameters += "{ \"name\": \"v" + std::to_string(i) + "\", \"type\": \"vec4\" }, ";
	put("long.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ )" + parameters + R"({ "name": "last", "type": "float" } ] })");
	put("long.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/long.shader.desc" })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("long.shader.desc")).get());
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("long.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());

	scn::timeline_track last = track_of("material", "/uniforms/last", scn::timeline_value_type::float_, { 0.0f });
	last.values = { 1.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, last, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(!errors[0].warning);
	BOOST_TEST(errors[0].reason.find("112 bytes") != std::string::npos);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
	BOOST_TEST(scn::timeline_material_params(reg, root).size() == 7u);
}

// The bytes one shader's parameters lie in are other parameters of the next material's: none is read there.
BOOST_AUTO_TEST_CASE(AnotherMaterial_MovesTheParameter_OrTakesItsErrorBack)
{
	put("first.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "heat", "type": "float" }, { "name": "glow", "type": "float" } ] })");
	put("second.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "glow", "type": "float" }, { "name": "heat", "type": "float" } ] })");
	put("without.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "heat", "type": "float" } ] })");
	std::vector<res::res_handle<scn::material_desc>> materials;
	for (const std::string name : { "first", "second", "without" }) {
		put(name + ".mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/)" + name + R"(.shader.desc" })");
		BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of(name + ".shader.desc")).get());
		materials.push_back(require_loaded<scn::material_desc>(tag_of(name + ".mat.desc")));
		BOOST_REQUIRE(materials.back().get() && materials.back().get()->shader.get());
	}
	const entt::entity root = reg.create();
	reg.emplace<scn::material_desc_component>(root).mlt_desc = materials[0];
	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 4.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, glow, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto own = [&] { return reg.get<scn::material_params_override>(root); };
	const auto first_block = own().block;
	BOOST_TEST(own().mask == (1u << 1));
	BOOST_TEST(own().values[0].y == 4.0f);

	reg.get<scn::material_desc_component>(root).mlt_desc = materials[1];
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST((*own().block != *first_block));
	BOOST_TEST(own().mask == (1u << 0));
	BOOST_TEST(own().values[0].x == 4.0f);
	BOOST_TEST(own().values[0].y == 0.0f);

	reg.get<scn::material_desc_component>(root).mlt_desc = materials[2];
	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto errors = scn::bind_errors(*bound);
	BOOST_REQUIRE_EQUAL(errors.size(), 1u);
	BOOST_TEST(!errors[0].warning);
	BOOST_TEST(errors[0].reason.find("declares no parameter 'glow'") != std::string::npos);
	BOOST_TEST(errors[0].reason.find("without") != std::string::npos);
	BOOST_TEST(scn::live_tracks(*bound) == 0u);

	reg.get<scn::material_desc_component>(root).mlt_desc = materials[0];
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(scn::bind_errors(*bound).empty());
	BOOST_TEST((*own().block == *first_block));
	BOOST_TEST(own().values[0].y == 4.0f);
}

// A hot reload leaves the material its old shader_desc: the block it was compiled with since decides.
BOOST_AUTO_TEST_CASE(AShaderReloadedWithAnotherBlock_MovesTheParameter)
{
	rnd::shader_object_params programs;
	reg.ctx().insert_or_assign(scn::material_params_layout{ nullptr, &programs });
	put("live.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "glow", "type": "float" } ] })");
	put("live.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/live.shader.desc" })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("live.shader.desc")).get());
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("live.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get() && drawn.mlt_desc.get()->shader.get());
	drawn.dirty = false;
	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 4.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, glow, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[0].x == 4.0f);

	const auto reloaded = std::make_shared<const rnd::material_block>(
		rnd::layout_material_block({ { "heat", rnd::param_type::vec4 }, { "glow", rnd::param_type::f32 } }));
	programs.remember_block(drawn.mlt_desc.get(), drawn.mlt_desc.get()->shader.get_tag(), reloaded);
	scn::apply_timeline(*bound, ctx, 0.0f);
	const auto& own = reg.get<scn::material_params_override>(root);
	BOOST_TEST((own.block == reloaded));
	BOOST_TEST(own.mask == (1u << 1));
	BOOST_TEST(own.values[0].x == 0.0f);
	BOOST_TEST(own.values[1].x == 4.0f);
}

BOOST_AUTO_TEST_CASE(APreviewOfAParameter_AfterAnotherMaterial_LeavesNothingOnRestore)
{
	put("shown.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "heat", "type": "float" }, { "name": "emissive", "type": "color" } ] })");
	put("shown.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/shown.shader.desc" })");
	BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of("shown.shader.desc")).get());
	const entt::entity root = reg.create();
	reg.emplace<scn::material_desc_component>(root);
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 1.0f, 1.0f, 1.0f, 1.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, emissive, ctx);
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST((reg.get<scn::material_params_override>(root).block == rnd::shared_phong_block()));

	reg.get<scn::material_desc_component>(root).mlt_desc = require_loaded<scn::material_desc>(tag_of("shown.mat.desc"));
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].x == 1.0f);
	scn::restore_originals(*bound, reg);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
}

// #1676: a value written while the material loads stays the object's: the material that comes draws it by name.
BOOST_AUTO_TEST_CASE(AValueWrittenWhileTheMaterialLoads_IsKeptByName_ForTheMaterialThatComes)
{
	put("late.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "heat", "type": "vec4" }, { "name": "glow", "type": "float", "default": 6.0 }, { "name": "emissive", "type": "color" } ] })");
	put("late.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/late.shader.desc" })");
	const entt::entity root = reg.create();
	auto& drawn = reg.emplace<scn::material_desc_component>(root);
	drawn.mlt_desc = rs->require<scn::material_desc>(tag_of("late.mat.desc"));
	BOOST_REQUIRE(!drawn.mlt_desc.get());

	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 4.0f };
	scn::timeline_track emissive = track_of("material", "/uniforms/emissive", scn::timeline_value_type::color, { 0.0f });
	emissive.values = { 0.0f, 1.0f, 0.0f, 1.0f };
	scn::timeline_bind_context glow_ctx;
	auto glowing = bind_material_track(reg, catalog, root, glow, glow_ctx);
	BOOST_TEST(scn::bind_errors(*glowing).empty());
	// A blend has no start yet.
	scn::apply_timeline(*glowing, glow_ctx, 0.0f, 0.5f, true);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
	scn::apply_timeline(*glowing, glow_ctx, 0.0f);
	scn::timeline_bind_context lit_ctx;
	auto lit = bind_material_track(reg, catalog, root, emissive, lit_ctx);
	scn::apply_timeline(*lit, lit_ctx, 0.0f);
	BOOST_TEST(scn::timeline_material_now(reg, root, "glow")[0] == 4.0f);

	pump();
	const auto material = reg.get<scn::material_desc_component>(root).mlt_desc.get();
	BOOST_REQUIRE(material && material->shader.get());
	const rnd::material_block block = material->shader.get()->material();
	// What the renderer draws before anything is written again.
	const auto& own = reg.get<scn::material_params_override>(root);
	glm::vec4 values[rnd::object_param_vectors]{};
	BOOST_TEST(rnd::move_object_params(*own.block, own.mask, own.values, block, values) == ((1u << 1) | (1u << 2)));
	BOOST_TEST(values[1].x == 4.0f);
	BOOST_TEST(values[2].y == 1.0f);

	// Another track's write takes the object to the material's block and leaves the value.
	scn::apply_timeline(*lit, lit_ctx, 0.0f);
	BOOST_TEST((*reg.get<scn::material_params_override>(root).block == block));
	BOOST_TEST(reg.get<scn::material_params_override>(root).values[1].x == 4.0f);
}

// The value stays the track's to take off, wherever the material moved it since.
BOOST_AUTO_TEST_CASE(ARebindWithoutTheTrack_TakesTheValueOff_AfterAMaterialThatLacksIt)
{
	put("with.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "glow", "type": "float" } ] })");
	put("lacks.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "heat", "type": "float" } ] })");
	std::vector<res::res_handle<scn::material_desc>> materials;
	for (const std::string name : { "with", "lacks" }) {
		put(name + ".mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/)" + name + R"(.shader.desc" })");
		BOOST_REQUIRE(require_loaded<rnd::shader_desc>(tag_of(name + ".shader.desc")).get());
		materials.push_back(require_loaded<scn::material_desc>(tag_of(name + ".mat.desc")));
		BOOST_REQUIRE(materials.back().get() && materials.back().get()->shader.get());
	}
	const entt::entity root = reg.create();
	reg.emplace<scn::material_desc_component>(root).mlt_desc = materials[0];
	scn::timeline_track glow = track_of("material", "/uniforms/glow", scn::timeline_value_type::float_, { 0.0f });
	glow.values = { 4.0f };
	scn::timeline_bind_context ctx;
	auto bound = bind_material_track(reg, catalog, root, glow, ctx);
	scn::apply_timeline(*bound, ctx, 0.0f);
	reg.get<scn::material_desc_component>(root).mlt_desc = materials[1];
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(scn::live_tracks(*bound) == 0u);
	BOOST_TEST(reg.all_of<scn::material_params_override>(root));

	auto without = std::make_shared<scn::timeline_desc>();
	without->duration = 1.0f;
	ctx.timeline = without;
	scn::apply_timeline(*bound, ctx, 0.0f);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(root));
}

BOOST_AUTO_TEST_SUITE_END()
