#pragma once
#include <snk/common/common.h>
#include <snk/common/snk_api.h>
#include <string_view>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/ecs/ecs_entity.h>
#include <snk/scene/scn_primitives.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/scn_time.h>

namespace scn {

    struct transform_updated {};
    struct hierarchy_updated {};

    struct depth_level {
        std::uint32_t value = 0;
    };

    struct material_desc_component {
        res::res_handle<scn::material_desc> mlt_desc;
        // Set by whoever edits the material; the render extractor recompiles it and clears the flag.
        // An in-place edit of a shared material_desc must set it on every entity using that desc (or bump a desc version); the writer comes with the inspector (#130).
        bool dirty = true;
    };

    struct name_component {
        std::string name;
    };

    struct mesh_component {
        scn::mesh_view mesh;
    };

	struct geometry_component {
		res::tag geom_tag;
	};

    struct animation_controller_component {
        std::string current_animation;
        float current_time = 0.f;
        float speed = 1.f;
        bool playing = false;
        bool loop = true;
        // Cached from animation metadata when animation is selected:
        float duration = 0.f;
        float ticks_per_second = 25.f;
    };

	struct object_component {
	};

    struct animated_node_component {
        std::string node_name;
    };

    struct bone_component {
        glm::mat4 offset{ 1.0 };
        int index = -1;
    };

    struct skeleton_component {
        res::tag skinning_tag{};
        int bone_count = 0;
        bool show_skeleton = false;
    };

    struct skinning_component {
        res::tag skinning_tag{};
        entt::entity skeleton_entity = entt::null;
    };

    struct bone_matrices_component {
        std::vector<glm::mat4> matrices;
	};

    struct parent_component {
        entt::entity parent;
    };

    struct children_component {
        std::vector<entt::entity> children;
    };

    struct local_transform {
        glm::mat4 local = glm::mat4{ 1.0 };
        
        void set(entt::entity ent, const glm::mat4& matr, ecs::event<scn::transform_updated>& event) {
            local = matr;
            event.emit(ent);
        }
    };

    struct world_transform {
        glm::mat4 world = glm::mat4{ 1.0 };
    };

    struct scene_anchor_component {

    };

    // The root of a world built from its world_desc; scn::spawn_prefab builds under it by default.
    struct world_root_component {};

    // A tree scn::spawn_prefab built: a prefab's hot reload leaves it under the node it was spawned under.
    struct spawned_root_component {};

    // The mark of what the render data extractor draws: a mesh or the sky. Without it the entity is hidden (#560).
    struct renderable {

    };

    // What set_visible(false) leaves on a node: its ui_image and text are drawn while it has none, with or without
    // renderable, so one that code emplaces shows at once and an edit of its fields does not show a hidden one (#1636).
    struct hidden_component {};

    // The first node under `node` with that name, depth first, children in their order; entt::null without one. Allocates nothing.
    SNK_API entt::entity find_node(const entt::registry& reg, entt::entity node, std::string_view name);

    // Of a mesh or the sky; a node with only a ui_image or a text shows unless it has hidden_component.
    inline bool is_visible(const entt::registry& reg, entt::entity e)
    {
        return reg.all_of<renderable>(e);
    }

    inline void set_visible(entt::registry& reg, entt::entity e, bool visible)
    {
        if (visible) {
            reg.emplace_or_replace<renderable>(e);
            reg.remove<hidden_component>(e);
        } else {
            reg.remove<renderable>(e);
            reg.emplace_or_replace<hidden_component>(e);
        }
    }

    struct sky_component
    {
        std::vector<res::tag> cube_map;
    };

    struct directional_light
    {
        glm::vec4 direction;
        glm::vec4 diffuse;
        glm::vec4 ambient;
        glm::vec4 specular;
        bool cast_shadows = false;
        // How far from the camera shadows are drawn.
        float shadow_distance = 30.f;
        float shadow_bias = 0.0005f;
    };
}