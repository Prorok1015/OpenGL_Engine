#include <snk/scene/level/scn_render_data_extractor.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_world.h>
#include "../scn_text_request.h"
#include "scn_ui_draw.h"
#include <array>
#include <algorithm>
#include <iterator>
#include <type_traits>
#include <limits>
#include <memory_resource>
#include <optional>
#include <unordered_map>
#include <snk/common/eng_transform_3d.hpp>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/rnd_light_data.hpp>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <glm/gtc/matrix_transform.hpp>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>

namespace {
    rnd::clear_mode clear_mode_of(scn::camera_clear clear)
    {
        switch (clear) {
        case scn::camera_clear::depth: return rnd::clear_mode::depth;
        case scn::camera_clear::none: return rnd::clear_mode::none;
        default: return rnd::clear_mode::all;
        }
    }

    // A text whose font still loads waits for it.
    void extract_world_text(entt::registry& reg, std::uint32_t world, rnd::text_services& services,
        rnd::text_frame& frame)
    {
        const auto texts = reg.view<scn::text_component, scn::world_transform>(entt::exclude<scn::hidden_component>);
        const auto first_run = static_cast<std::uint32_t>(frame.runs.size());
        const int page_size = services.atlas().options().page_size;
        for (const entt::entity entity : texts) {
            const auto& [text, transform] = texts.get<scn::text_component, scn::world_transform>(entity);
            if (text.text.empty()) {
                continue;
            }
            const res::tag font = text.font.is_valid() ? text.font : services.default_font();
            const auto request = scn::detail::layout_request_of(scn::text_measure_request::of(text));
            const auto layout = services.layout(font, request, ds::frame_allocator());
            if (layout->run.status != rnd::layout_status::ok) {
                continue;
            }
            services.request_glyphs(*layout);
            rnd::text_run run;
            run.world = transform.world;
            run.color = text.color;
            run.render_mode = static_cast<rnd::text_render_mode>(text.render_mode);
            run.pixel_snap = text.pixel_snap;
            run.bounds = layout->run.bounds;
            run.lines = layout->run.lines;
            run.first_glyph = static_cast<std::uint32_t>(frame.glyphs.size());
            for (const rnd::glyph_quad& quad : layout->run.quads) {
                const rnd::glyph_cell* cell = services.glyph(*layout, quad);
                if (!cell || !cell->ready) {
                    continue;
                }
                frame.glyphs.push_back(rnd::text_glyph{ quad.position, quad.extent, cell->uv_rect(page_size),
                    cell->page, quad.line, quad.baseline });
            }
            run.glyph_count = static_cast<std::uint32_t>(frame.glyphs.size()) - run.first_glyph;
            frame.runs.push_back(run);
        }
        const auto run_count = static_cast<std::uint32_t>(frame.runs.size()) - first_run;
        if (run_count != 0) {
            frame.worlds.push_back(rnd::text_world{ world, first_run, run_count });
        }
    }

    // The place of each entity in a walk of its world's nodes, by entity index: depth first, a parent before its children,
    // siblings in their order.
    class hierarchy_places
    {
    public:
        explicit hierarchy_places(entt::registry& reg)
        {
            m_places.assign(reg.storage<entt::entity>().size(), k_outside);
            std::pmr::vector<entt::entity> stack(ds::frame_allocator());
            stack.reserve(64);
            for (const entt::entity root : reg.view<scn::world_root_component>()) stack.push_back(root);
            std::reverse(stack.begin(), stack.end());
            std::uint32_t next = 0;
            while (!stack.empty()) {
                const entt::entity e = stack.back();
                stack.pop_back();
                // Visited already: a children list that is no tree does not walk forever.
                if (!reg.valid(e) || of(e) != k_outside) continue;
                const std::size_t index = entt::to_entity(e);
                // An entity made with an id of its own may have an index past the count.
                if (index >= m_places.size()) m_places.resize(index + 1, k_outside);
                m_places[index] = next++;
                if (const auto* kids = reg.try_get<scn::children_component>(e)) {
                    stack.insert(stack.end(), kids->children.rbegin(), kids->children.rend());
                }
            }
        }

        // The draw_call_t::hierarchy_order of what `e` draws at `in_node` (rnd::hierarchy_place).
        std::uint32_t order(entt::entity e, std::uint32_t in_node) const
        {
            const std::uint32_t node = of(e);
            return node == k_outside ? rnd::hierarchy_place::after_tree : node * rnd::hierarchy_place::per_node + in_node;
        }

    private:
        std::uint32_t of(entt::entity e) const
        {
            const std::size_t index = entt::to_entity(e);
            return index < m_places.size() ? m_places[index] : k_outside;
        }

        static constexpr std::uint32_t k_outside = std::numeric_limits<std::uint32_t>::max();
        std::pmr::vector<std::uint32_t> m_places{ ds::frame_allocator() };
    };

    constexpr std::uint32_t k_nine_slice_indices = 54;

    const res::tag& nine_slice_mesh()
    {
        static const res::tag mesh{ "res://shapes/nine_slice.geom.desc" };
        return mesh;
    }

    // By ui_image::premultiplied.
    const std::array<res::tag, 2>& ui_material_tags()
    {
        static const std::array<res::tag, 2> tags{ res::tag{ "res://materials/ui_image.material.desc" },
            res::tag{ "res://materials/ui_image_premultiplied.material.desc" } };
        return tags;
    }

    // What the images of every view draw with this frame, indexed by ui_image::premultiplied.
    using ui_material_ids = std::array<rnd::material_instance_id, 2>;

    // Every ui_image of the world as a transparent draw of the shared nine-slice mesh: an element of a layout over its
    // ui_rect, any other over its size where its node stands, both cut to their ui_clip_rect. Before the packet's sort.
    void add_ui_images(const entt::registry& reg, rnd::render_packet_t& packet, rnd::geometry_id mesh, const ui_material_ids& materials,
        const rnd::material_instance_cache& instances, rnd::texture_manager& textures, const hierarchy_places* places)
    {
        const glm::mat4 view_projection = packet.camera.projection_matrix * packet.camera.view_matrix;
        for (const auto [entity, image] : reg.view<const scn::ui_image>(entt::exclude<scn::hidden_component>).each()) {
            const rnd::material_instance_id material = materials[image.premultiplied ? 1 : 0];
            if (!material.is_valid()) continue;
            const auto* rect = reg.try_get<scn::ui_rect>(entity);
            const auto* node = reg.try_get<scn::world_transform>(entity);
            if (!rect && !node) continue;
            const auto* own_layers = reg.try_get<scn::spatial_layers>(entity);
            const auto layers = rnd::visible_layers((own_layers ? *own_layers : scn::spatial_layers{}).mask.raw(), packet.camera.cull_mask);
            if (!layers) continue;
            const glm::vec2 size = rect ? rect->max - rect->min : image.size;
            std::optional<rnd::per_draw_params> own = scn::ui_draw::image_params(image, size);
            if (!own) continue;
            if (const auto* clip = reg.try_get<scn::ui_clip_rect>(entity)) {
                if (clip->empty()) continue;
                if (rect && scn::ui_clip_rect{ glm::max(clip->min, rect->min), glm::min(clip->max, rect->max) }.empty()) continue;
                if (const auto pixels = scn::ui_draw::clip_pixels(*clip, view_projection, packet.camera.viewport)) {
                    own->clipped = 1;
                    own->clip_rect = *pixels;
                }
            }
            if (image.texture.is_valid()) {
                own->texture = textures.require(image.texture);
                // Marks a runtime image too: only a use makes one again that the budget unloaded.
                textures.use(own->texture);
            }

            rnd::draw_call_t draw;
            draw.geometry = mesh;
            draw.indices_count = k_nine_slice_indices;
            draw.material = material;
            draw.variant = instances.get(material).base;
            draw.transform = glm::scale(rect ? scn::ui_element_matrix(*rect) : node->world, glm::vec3{ size, 1.f });
            const float view_depth = -(packet.camera.view_matrix * draw.transform[3]).z;
            draw.sort_key = rnd::make_sort_key(rnd::draw_pass::transparent, draw.variant.value, draw.material.index, view_depth);
            if (places) draw.hierarchy_order = places->order(entity, rnd::hierarchy_place::image);
            draw.layers = *layers;
            draw.per_draw.index = static_cast<uint32_t>(packet.per_draw.size());
            packet.per_draw.push_back(*own);
            packet.transparent_draws.push_back(draw);
        }
    }

    // Sized from every extracted world's texts before any is laid out, so the frame allocator gives each list one
    // block. A text has at most one glyph per byte, and an ellipsis adds three.
    rnd::text_frame& make_text_frame(rnd::frame_context& context, scn::context_manager& contexts)
    {
        if (context.data.has_value<rnd::text_frame>()) {
            // Left by a frame that threw before frame_end.
            context.data.destruct<rnd::text_frame>();
        }
        auto& frame = context.data.construct<rnd::text_frame>(ds::frame_allocator());
        std::size_t worlds = 0;
        std::size_t runs = 0;
        std::size_t glyphs = 0;
        contexts.for_each([&](scn::world_context& w) {
            if (!w.extract()) return;
            ++worlds;
            w.state().view<scn::text_component>().each([&](const scn::text_component& text) {
                ++runs;
                glyphs += text.text.size() + 3;
            });
        });
        frame.worlds.reserve(worlds);
        frame.runs.reserve(runs);
        frame.glyphs.reserve(glyphs);
        return frame;
    }
}

scn::render_data_extractor::~render_data_extractor()
{
    if (!m_ui_materials_watched) return;
    for (const res::tag& tag : ui_material_tags()) m_resources->unwatch(tag, this);
}

std::shared_ptr<rnd::material_desc> scn::render_data_extractor::ui_material(std::size_t index)
{
    if (!m_ui_materials_watched) {
        m_ui_materials_watched = true;
        for (std::size_t i = 0; i < m_ui_materials.size(); ++i) {
            m_resources->watch(ui_material_tags()[i], this, [this, i](const res::tag&) { m_ui_materials[i].wanted = true; });
        }
    }
    engine_material& material = m_ui_materials[index];
    if (material.wanted) {
        material.wanted = false;
        material.next = m_resources->require<rnd::material_desc>(ui_material_tags()[index]);
    }
    if (material.next.is_valid() && (material.next.is_ready() || material.next.has_error())) {
        if (material.next.is_ready()) material.current = material.next;
        material.next = {};
    }
    return material.current.get();
}

void scn::render_data_extractor::extract(rnd::frame_context& context) {
    PROFILE_SCOPE("ExtractRenderData");
    // The services are injected into frame_context by render_system::begin_frame, which the `extract`
    // stage runs before this extractor. Catch a missing/mis-ordered injection early.
    ASSERT_MSG(context.materials, "frame_context material instance cache not injected (RHI R6b)");

    std::pmr::vector<rnd::render_packet_t> packets(ds::frame_allocator());
    rnd::text_frame* text_frame = nullptr;
    if (m_text) {
        ASSERT_MSG(m_text->on_owner_thread(), "render_data_extractor: the text services' thread only");
        text_frame = &make_text_frame(context, m_contexts);
    }

    static_assert(std::extent_v<decltype(scn::material_params_override::values)> == rnd::object_param::count,
        "an object's material parameters are the slots of rnd::object_data");

    // Markers over objects (WORLD_MESSAGING 3): resolved here, after every update of the frame, from the
    // current transforms and cameras, so a marker never lags behind its target.
    scn::resolve_screen_anchors(m_contexts, context.backbuffer_size);

    const auto ui_materials_of_frame = [&] {
        ui_material_ids ids;
        if (!m_resources || !context.textures) return ids;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (const auto desc = ui_material(i)) ids[i] = context.materials->acquire(desc, false, false);
        }
        return ids;
    };

    m_contexts.for_each([&](scn::world_context& w) {
        if (!w.extract()) return;
        auto& reg = w.state();
        if (text_frame) {
            PROFILE_SCOPE("Extract.Text");
            extract_world_text(reg, w.get_id(), *m_text, *text_frame);
        }

        const std::size_t images = reg.view<scn::ui_image>().size();
        const ui_material_ids ui_materials = images != 0 ? ui_materials_of_frame() : ui_material_ids{};

        // Collect per-world lights
        rnd::scene_lights_t world_lights;
        for (auto [l_ent, light] : reg.view<scn::directional_light>().each()) {
            rnd::scene_lights_t::directional_light_t dl;
            dl.direction = light.direction;
            dl.diffuse   = light.diffuse;
            dl.ambient   = light.ambient;
            dl.specular  = light.specular;
            world_lights.directional.push_back(dl);
        }

        std::optional<hierarchy_places> places;
        if (context.hierarchy_order && !reg.view<scn::camera_component>().empty()) {
            PROFILE_SCOPE("Extract.Hierarchy");
            places.emplace(reg);
        }

        for (auto [ent, cam] : reg.view<scn::camera_component>().each()) {
            const auto camera_viewport = rnd::effective_camera_viewport(
                cam.m_viewport, rnd::targets_backbuffer(cam.color_targets), context.backbuffer_size);
            if (!camera_viewport) {
                continue;
            }

            rnd::render_packet_t packet;
            packet.lights = world_lights;

            packet.camera.view_matrix = glm::mat4{ 1.0f };
            packet.camera.view_position = glm::vec3{ 0.0f };

            if (auto* trans = reg.try_get<scn::world_transform>(ent)) {
                packet.camera.view_matrix = glm::inverse(trans->world);
                packet.camera.view_position = glm::vec3(trans->world[3]);
            }

            const glm::ivec4 vp_rect = *camera_viewport;
            packet.camera.viewport = vp_rect;
            packet.camera.projection_matrix = scn::camera_projection_matrix(cam, vp_rect);
            packet.camera.color_targets = cam.color_targets;
            packet.camera.depth_target = cam.depth_target;
            packet.camera.tp_accum_target = cam.tp_accum_target;
            packet.camera.tp_reveal_target = cam.tp_reveal_target;
            packet.camera.render_priority = cam.layer;
            packet.camera.clear = clear_mode_of(cam.clear);
            packet.camera.wireframe = cam.wireframe;
            packet.camera.time = rnd::shader_time(reg.ctx().get<scn::world_time>().seconds);
            if (const auto* view = reg.try_get<scn::camera_pipeline>(ent)) {
                packet.camera.pipeline = view->pipeline;
                packet.camera.cull_mask = view->cull_mask.raw();
            }

            auto meshes_view = reg.view<scn::name_component, scn::mesh_component, scn::geometry_component, scn::material_desc_component, scn::world_transform, scn::renderable>();
            auto mesh_count = meshes_view.size_hint();
            packet.opaque_draws.reserve(mesh_count);
            packet.transparent_draws.reserve(mesh_count + images);
            packet.per_draw.reserve(images);
            // Every skeleton is copied at most once per packet, so the palettes together bound the copy.
            std::size_t bone_estimate = 0;
            std::size_t skeleton_estimate = 0;
            for (auto [skel_ent, bones] : reg.view<scn::bone_matrices_component>().each()) {
                bone_estimate += bones.matrices.size();
                ++skeleton_estimate;
            }
            packet.bones.reserve(bone_estimate, skeleton_estimate);
            const std::size_t skinned_mesh_estimate = reg.view<scn::skinning_component>().size();

            // Draws name their geometry and skin by index into the packet's tables; each distinct one is added
            // once. Their material is an id of the material instance cache.
            packet.geometries.reserve(mesh_count + 1);
            packet.skins.reserve(skinned_mesh_estimate);
            const auto own_params = reg.view<scn::material_params_override>();
            packet.params.reserve(own_params.size());
            const auto layers = reg.view<scn::spatial_layers>();
            std::pmr::unordered_map<res::tag, uint32_t> geometry_ids(ds::frame_allocator());
            std::pmr::unordered_map<res::tag, uint32_t> skin_ids(ds::frame_allocator());
            geometry_ids.reserve(mesh_count + 1);
            const auto intern = [](auto& ids, auto& table, const auto& value) {
                const auto [it, added] = ids.try_emplace(value, static_cast<uint32_t>(table.size()));
                if (added) {
                    table.push_back(value);
                }
                return it->second;
            };
            for (auto&& [m_ent, name, mesh, geom, mat, m_trans] : meshes_view.each()) {

                const auto own_layers = layers.contains(m_ent) ? layers.get<scn::spatial_layers>(m_ent) : scn::spatial_layers{};
                const auto visible = rnd::visible_layers(own_layers.mask.raw(), packet.camera.cull_mask);
                if (!visible) {
                    continue;
                }

                const auto mlt_ptr = mat.mlt_desc.get();
                if (!mlt_ptr) {
                    continue;
                }

                auto& mlt = *mlt_ptr;

                // The range is whatever a file or an agent wrote: one that runs backwards, or does not fit the 32 bits
                // of a draw call, would wrap into a range nobody meant (#927).
                constexpr std::size_t k_draw_limit = std::numeric_limits<uint32_t>::max();
                if (mesh.mesh.ind_end < mesh.mesh.ind_begin || mesh.mesh.ind_end > k_draw_limit || mesh.mesh.vx_begin > k_draw_limit) {
                    // Bounded: past the cap a bad range is still left out, without a line.
                    constexpr std::size_t k_warned_cap = 1024;
                    if (m_warned_ranges.size() < k_warned_cap && m_warned_ranges.insert(geom.geom_tag).second) {
                        egLOG_WARN("scene", "a mesh of '{}' is not drawn: its range of indices {}..{} from vertex {} runs backwards or does not fit 32 bits",
                            geom.geom_tag.view(), mesh.mesh.ind_begin, mesh.mesh.ind_end, mesh.mesh.vx_begin);
                    }
                    continue;
                }

                rnd::draw_call_t dc;
                {
                    PROFILE_SCOPE("Extract.BuildDC");
                    dc.geometry.index = intern(geometry_ids, packet.geometries, geom.geom_tag);
                    dc.indices_count = static_cast<uint32_t>(mesh.mesh.get_indices_count());
                    dc.vx_begin = static_cast<uint32_t>(mesh.mesh.vx_begin);
                    dc.ind_begin = static_cast<uint32_t>(mesh.mesh.ind_begin);
                    dc.transform = m_trans.world;
                    if (places) dc.hierarchy_order = places->order(m_ent, rnd::hierarchy_place::mesh);
                    dc.layers = *visible;
                }
                if (const auto* own = own_params.contains(m_ent) ? &own_params.get<scn::material_params_override>(m_ent) : nullptr; own && own->mask != 0) {
                    rnd::object_params params;
                    params.mask = own->mask;
                    std::copy(std::begin(own->values), std::end(own->values), std::begin(params.values));
                    dc.params.index = static_cast<uint32_t>(packet.params.size());
                    packet.params.push_back(params);
                }

                const auto queue = mlt.queue;

                // Resolve skinning before asking for the instance: the compiler bakes USE_ANIMATION from
                // ctx.has_skinning, which is part of the instance's key.
                bool has_skinning = false;
                {
                    PROFILE_SCOPE("Extract.Skinning");
                    if (auto* skin = reg.try_get<scn::skinning_component>(m_ent)) {
                        auto skel_ent = skin->skeleton_entity;
                        if (skel_ent != entt::null &&
                            reg.valid(skel_ent) &&
                            reg.all_of<scn::bone_matrices_component>(skel_ent)) {

                            auto& matrices = reg.get<scn::bone_matrices_component>(skel_ent);

                            dc.bone_offset = packet.bones.add(&matrices.matrices, matrices.matrices);
                            dc.bone_count = static_cast<uint32_t>(matrices.matrices.size());
                            if (skin->skinning_tag.is_valid()) {
                                dc.skin.index = intern(skin_ids, packet.skins, skin->skinning_tag);
                            }

                            has_skinning = true;
                        }
                    }
                }

                const rnd::compiled_material* material = nullptr;
                {
                    PROFILE_SCOPE("Extract.ShaderDesc");
                    // Compiled (and its textures asked for) by the cache, and only when the desc, skinning or a texture changed.
                    dc.material = context.materials->acquire(mlt_ptr, has_skinning, mat.dirty);
                    mat.dirty = false;
                    material = &context.materials->get(dc.material);
                }
                // Distance along the view axis: the transparent order, and the tie-break among equal opaque draws.
                const glm::vec4 view_pos = packet.camera.view_matrix * glm::vec4(glm::vec3(m_trans.world[3]), 1.0f);
                const float view_depth = -view_pos.z;

                {
                    PROFILE_SCOPE("Extract.PushDraws");
                    bool needs_opaque = (queue == scn::pass_queue::OPAQUE || queue == scn::pass_queue::MIX);
                    bool needs_transparent = (queue == scn::pass_queue::TRANSPARENT || queue == scn::pass_queue::MIX);

                    if (needs_opaque) {
                        rnd::draw_call_t opaque_dc = dc;
                        opaque_dc.variant = material->opaque;
                        opaque_dc.sort_key = rnd::make_sort_key(
                            rnd::draw_pass::opaque, opaque_dc.variant.value, opaque_dc.material.index, view_depth);
                        packet.opaque_draws.push_back(std::move(opaque_dc));
                    }
                    if (needs_transparent) {
                        dc.variant = material->base;
                        dc.sort_key = rnd::make_sort_key(
                            rnd::draw_pass::transparent, dc.variant.value, dc.material.index, view_depth);
                        packet.transparent_draws.push_back(std::move(dc));
                    }
                }
            }

            if (images != 0 && context.textures) {
                PROFILE_SCOPE("Extract.UiImages");
                add_ui_images(reg, packet, rnd::geometry_id{ intern(geometry_ids, packet.geometries, nine_slice_mesh()) }, ui_materials,
                    *context.materials, *context.textures, places ? &*places : nullptr);
            }

            {
                PROFILE_SCOPE("Extract.SortDraws");
                rnd::sort_draws(packet.opaque_draws);
                rnd::sort_draws(packet.transparent_draws);
            }

            auto skys_view = reg.view<scn::sky_component, scn::material_desc_component, scn::renderable>();
            for (auto [sky_ent, sky, mat] : skys_view.each()) {
                if (const auto sky_desc = mat.mlt_desc.get()) {
                    // Skybox: no skinning; a world transform only if the sky entity has one.
                    rnd::skybox_draw_t sky_draw;
                    if (auto* sky_trans = reg.try_get<scn::world_transform>(sky_ent)) {
                        sky_draw.world = sky_trans->world;
                    }
                    sky_draw.material = context.materials->acquire(sky_desc, false, mat.dirty);
                    mat.dirty = false;
                    sky_draw.variant = context.materials->get(sky_draw.material).base;
                    packet.skybox_material = std::move(sky_draw);
                }
            }

            // Bone visualization: generate debug lines for skeletons with show_skeleton enabled
            auto skeleton_view = reg.view<scn::skeleton_component>();
            for (auto [skel_ent, skel] : skeleton_view.each()) {
                if (!skel.show_skeleton) continue;

                auto bones_view = reg.view<scn::bone_component, scn::world_transform, scn::parent_component>();
                for (auto [bone_ent, bone, bone_trans, parent_comp] : bones_view.each()) {
                    // Only draw bones belonging to this skeleton
                    auto* parent_trans = reg.try_get<scn::world_transform>(parent_comp.parent);
                    if (!parent_trans) continue;

                    glm::vec3 bone_pos = glm::vec3(bone_trans.world[3]);
                    glm::vec3 parent_pos = glm::vec3(parent_trans->world[3]);

                    rnd::debug_line_t line;
                    line.start = parent_pos;
                    line.end = bone_pos;
                    line.color = glm::vec4{0.0f, 1.0f, 0.0f, 1.0f};
                    packet.debug_draws.lines.push_back(line);
                }
            }

            packets.push_back(std::move(packet));
        }
    });

    // In render order already here: render_frame sorts too, for packets that come from elsewhere, and then moves none.
    rnd::sort_packets_by_priority(packets);
    context.data.construct<std::pmr::vector<rnd::render_packet_t>>(std::move(packets));
}
