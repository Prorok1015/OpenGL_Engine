#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/common/ds/ds_fixed_vector.hpp>
#include <snk/model_codec/res_tag.h>

#include <boost/describe.hpp>
#include <glm/glm.hpp>
#include <snk/common/snk_api.h>
#include <functional>
#include <string>

namespace desc { class migration_context; }

namespace scn {
	BOOST_DESCRIBE_ENUM(camera_clear, all, depth, none)
	BOOST_DESCRIBE_ENUM(camera_projection, perspective, ortho)

	class camera_desc;
}

// The schema of the camera: keys and hints of the fields; the defaults come from the members of the class. Declared before the
// class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	// The render targets are runtime tags in the memory:// store: an element without a protocol gets "memory://", as before
	// (res::tag gives a string without one no protocol, which nothing loads). Written as an array of the tag strings. Read from an
	// array, or from a single string: that is the legacy "texture" key, read as color_targets[0]. More tags than the camera
	// has slots do not fit.
	template<>
	struct json_codec<ds::fixed_vector<res::tag, 4>> {
		static json::value to_json(const ds::fixed_vector<res::tag, 4>& targets)
		{
			json::array array;
			array.reserve(targets.size());
			for (const auto& target : targets)
				array.push_back(json::string(target.string()));
			return json::value(std::move(array));
		}

		static bool from_json(ds::fixed_vector<res::tag, 4>& targets, const json::value& in)
		{
			ds::fixed_vector<res::tag, 4> parsed;
			if (in.is_string()) {
				parsed.push_back(render_target(in.as_string()));
			} else if (in.is_array() && in.as_array().size() <= 4) {
				for (const auto& item : in.as_array()) {
					if (!item.is_string())
						return false;
					parsed.push_back(render_target(item.as_string()));
				}
			} else {
				return false;
			}
			targets = std::move(parsed);
			return true;
		}

		static res::tag render_target(const std::string_view str)
		{
			return str.find("://") != std::string_view::npos ? res::tag(str) : res::tag(res::tag::memory, str);
		}
	};

}

namespace scn {
	// Where a camera draws in its target, {x, y, width, height} in pixels; all zeros: not said.
	struct camera_viewport
	{
		glm::ivec4 rect{ 0 };

		bool operator==(const camera_viewport&) const = default;
	};

	class camera_desc;
}

namespace desc {
	// [x, y, width, height], null when not said. Anything else, a negative origin or an empty size reads as not said, with a warning.
	template<>
	struct SNK_API json_codec<scn::camera_viewport>
	{
		static json::value to_json(const scn::camera_viewport& viewport);
		static bool from_json(scn::camera_viewport& viewport, const json::value& in, const read_context& ctx);
	};

	template<>
	inline constexpr auto field_attrs<scn::camera_desc> = attrs(
		f("m_fov").key("/fov").range(1, 179, 0.5).degrees().tooltip("Vertical field of view"),
		f("m_near_distance").key("/near_distance").range(0.0001, 10, 0.001)
			.tooltip("Closer things are not drawn; a smaller distance makes far surfaces flicker through each other"),
		f("m_far_distance").key("/far_distance").range(1, 100000, 1),
		f("m_color_targets").key("/color_targets").alias("/texture").write_if_valid().hidden(),
		f("m_depth_target").key("/depth_target").write_if_valid().hidden(),
		f("m_tp_accum_target").key("/tp_accum_target").write_if_valid().hidden(),
		f("m_tp_reveal_target").key("/tp_reveal_target").write_if_valid().hidden(),
		f("m_layer").key("/layer").range(-16, 16, 1).write_if_not_default().tooltip("Render layer: lower layers draw first, a higher one lands on top"),
		f("m_clear").key("/clear").write_if_not_default().tooltip("What the camera clears first: all (colour and depth), depth (keeps the colour of lower layers) or none"),
		f("m_projection").key("/projection").write_if_not_default(),
		f("m_ortho_size").key("/ortho_size").range(0.01, 100000, 0.1).write_if_not_default().tooltip("Orthographic projection: height of the visible volume in world units"),
		f("m_viewport").key("/viewport").tooltip("[x, y, width, height] in pixels of the target; a window camera draws into that part of the window, which does not follow the window's size. Not said: the whole window; a camera with a texture target draws nothing"));

	// Written as lower-case words in the desc ("clear": "depth", "projection": "ortho"). No fallback: an unknown word keeps
	// the value the camera has.
	template<>
	struct enum_names<scn::camera_clear> {
		static constexpr std::string_view name = "camera_clear";
	};

	template<>
	struct enum_names<scn::camera_projection> {
		static constexpr std::string_view name = "camera_projection";
	};
}

namespace scn {
	class SNK_API camera_desc : public desc::schema_desc<camera_desc, desc::schema_kind::component> {
	public:
		static constexpr std::string_view __type = "camera_desc";
		using base_type = desc::desc_base;
		camera_desc() = default;
		~camera_desc() = default;
		camera_desc(const camera_desc&) = default;
		camera_desc(camera_desc&&) = default;
		camera_desc& operator=(const camera_desc&) = default;
		camera_desc& operator=(camera_desc&&) = default;

		// Member-wise copy as before: the copy of the schema leaves the type name of the instance behind.
		virtual void copy_to(desc_base& other) const override {
			copy_to_same(*this, other);
		}

		// Generic read of the schema, after the few forms it cannot say: see scn_camera_desc.cpp.
		virtual void deserialize(desc::desc_system& desc_system, const json::object& data) override;

		float fov() const { return m_fov; }
		float near_distance() const { return m_near_distance; }
		float far_distance() const { return m_far_distance; }
		const ds::fixed_vector<res::tag, 4>& color_targets() const { return m_color_targets; }
		res::tag depth_target() const { return m_depth_target; }
		res::tag tp_accum_target() const { return m_tp_accum_target; }
		res::tag tp_reveal_target() const { return m_tp_reveal_target; }
		int layer() const { return m_layer; }
		camera_clear clear() const { return m_clear; }
		camera_projection projection() const { return m_projection; }
		float ortho_size() const { return m_ortho_size; }
		glm::ivec4 viewport_rect() const { return m_viewport.rect; }

	private:
		float m_fov = 90.f;
		float m_near_distance = default_camera_near_distance;
		float m_far_distance = 1000.f;
		ds::fixed_vector<res::tag, 4> m_color_targets;
		res::tag m_depth_target;
		res::tag m_tp_accum_target;
		res::tag m_tp_reveal_target;
		int m_layer = 0;
		camera_clear m_clear = camera_clear::all;
		camera_projection m_projection = camera_projection::perspective;
		float m_ortho_size = default_camera_ortho_size;
		camera_viewport m_viewport;

		BOOST_DESCRIBE_CLASS(camera_desc, (), (), (), (m_fov, m_near_distance, m_far_distance,
			m_color_targets, m_depth_target, m_tp_accum_target, m_tp_reveal_target,
			m_layer, m_clear, m_projection, m_ortho_size, m_viewport))
	};

	// The camera takes the transform of its node, as every component does; assemble_camera leaves local_transform alone.
	SNK_API void assemble_camera(entt::registry& reg, entt::entity e, const camera_desc& desc, const std::string_view name);

	// LEGACY (camera_desc v1 -> v2). Until v2 the pose of a camera lived in camera_desc.transform (the pivot of the mouse
	// controller, the camera standing 2 units behind it along its own Z) and the node's own transform was never used.
	// For every inline v1 camera component of `node` this writes the pose that was rendered into the node's transform and
	// drops camera_desc.transform. A narrow adapter on purpose: it moves into the general migrator chain of #28 (ADR-06)
	// as it is. Called by the prefab_desc / world_desc v3 -> v4 step, which owns the node.
	SNK_API void migrate_camera_transform_into_node(json::object& node);
	// The same, telling `warn` what it drops (the prefab_desc / world_desc 3 -> 4 step hands its migration context).
	SNK_API void migrate_camera_transform_into_node(json::object& node, const std::function<void(std::string)>& warn);

	// LEGACY (camera_desc v1 -> v2) for a camera desc outside a node (a file a component refers to): there is no node to
	// take the pose, so camera_desc.transform is dropped with a warning. (A camera that derives from another desc, with
	// "__parent", or is referenced by a "res://..." tag gets the same warning: only an inline camera is baked.)
	SNK_API void migrate_camera_v1(json::object& camera);
	SNK_API void migrate_camera_v1(json::object& camera, desc::migration_context& context);
}
