#include <snk/scene/level/scn_render_data_extractor.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/level/scn_camera_marks.h>
#include "../scn_debug_draw_list.h"
#include "../scn_text_request.h"
#include "scn_own_targets.h"
#include "scn_screen_overlays.h"
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/level/scn_input_displays.h>
#include "scn_linear_outputs.h"
#include "scn_shown_textures.h"
#include "scn_text_problem_rows.h"
#include "scn_texture_views.h"
#include "scn_view_refresh.h"
#include "scn_view_rows.h"
#include "scn_bone_problem_rows.h"
#include "scn_ui_draw.h"
#include <snk/scene/scn_light_picking.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_engine_material.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_sky_light.h>
#include <snk/render/rnd_sky_mirror.h>
#include <snk/render/text/rnd_text_effects.h>
#include <snk/render/text/rnd_text_geometry.h>
#include <array>
#include <bit>
#include <cmath>
#include <utility>
#include <algorithm>
#include <format>
#include <span>
#include <vector>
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
#include <snk/render/rnd_view_order.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_light_direction.h>
#include <snk/scene/level/scn_mesh_culling.h>
#include <snk/scene/level/scn_shadow_fit.h>
#include <snk/common/ds/ds_intersect.hpp>
#include <snk/config/cfg_variables.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_quads.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <glm/gtc/matrix_transform.hpp>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>

namespace {

// Each camera with shadows draws the casters again into a map of its own.
CFG_VAR_DEF_INT(cfg_max_shadow_maps, "render/max_shadow_maps", 4);
    // Whether an object drawn later will have this material: one that did not load will not.
    bool is_loading(const res::res_handle<scn::material_desc>& material)
    {
        return material.is_valid() && !material.is_ready() && !material.has_error();
    }

    rnd::clear_mode clear_mode_of(scn::camera_clear clear)
    {
        switch (clear) {
        case scn::camera_clear::depth: return rnd::clear_mode::depth;
        case scn::camera_clear::none: return rnd::clear_mode::none;
        default: return rnd::clear_mode::all;
        }
    }

    // Where a text is drawn and what it is cut to, in one place: an element of the UI takes both from its rect (#1636).
    struct text_placement
    {
        glm::mat4 matrix{ 1.0f };
        glm::vec2 box{ 0.0f };
    };

    // None for a text that stands nowhere, and for one whose rect the layout left less than nothing.
    std::optional<text_placement> placement_of(const entt::registry& reg, entt::entity entity, const scn::text_component& text)
    {
        if (const auto* rect = reg.try_get<scn::ui_rect>(entity)) {
            const glm::vec2 box = rect->max - rect->min;
            if (box.x < 0.0f || box.y < 0.0f) {
                return std::nullopt;
            }
            return text_placement{ scn::ui_element_matrix(*rect), box };
        }
        if (const auto* transform = reg.try_get<scn::world_transform>(entity)) {
            return text_placement{ transform->world, text.box };
        }
        return std::nullopt;
    }

    // Cuts a draw of `entity` to its container in this view; false when nothing of the container is left.
    bool cut_to_container(const entt::registry& reg, entt::entity entity, const glm::mat4& view_projection,
        const glm::ivec4& viewport, rnd::per_draw_params& own)
    {
        const auto* clip = reg.try_get<scn::ui_clip_rect>(entity);
        if (!clip) {
            return true;
        }
        if (clip->empty()) {
            return false;
        }
        if (const auto pixels = scn::ui_draw::clip_pixels(*clip, view_projection, viewport)) {
            own.clipped = 1;
            own.clip_rect = *pixels;
        }
        return true;
    }

    // What a text shows: the string of its text_key, else its own text.
    const std::string& shown_text(const entt::registry& reg, entt::entity entity, const scn::text_component& text)
    {
        const auto* localized = reg.try_get<scn::localized_text>(entity);
        return localized ? localized->text : text.text;
    }

    // The keys of a world that nothing shows.
    void report_hidden_keys(const entt::registry& reg, bool world_shows_keys, scn::detail::text_problem_rows& problems)
    {
        const auto keys = reg.view<scn::text_key>(entt::exclude<scn::hidden_component>);
        entt::entity first_shown = entt::null;
        for (const entt::entity entity : keys) {
            if (!reg.all_of<scn::text_component>(entity)) {
                problems.add({ .entity = entity, .key_without_text = true });
            } else if (first_shown == entt::null || entt::to_entity(entity) < entt::to_entity(first_shown)) {
                first_shown = entity;
            }
        }
        if (!world_shows_keys && first_shown != entt::null) {
            problems.add({ .entity = first_shown, .key_without_system = true });
        }
    }

    // A text whose font still loads waits for it. True when something is left out that comes later: a font, a glyph.
    bool extract_world_text(entt::registry& reg, std::uint32_t world, bool world_shows_keys, rnd::text_services& services,
        rnd::text_frame& frame)
    {
        const auto texts = reg.view<scn::text_component>(entt::exclude<scn::hidden_component>);
        const auto first_run = static_cast<std::uint32_t>(frame.runs.size());
        const rnd::glyph_atlas_options& atlas = services.atlas().options();
        bool waits = false;
        scn::detail::text_problem_rows problems(reg);
        for (const entt::entity entity : texts) {
            const auto& text = texts.get<scn::text_component>(entity);
            const std::string& shown = shown_text(reg, entity, text);
            if (shown.empty()) {
                continue;
            }
            const std::optional<text_placement> placement = placement_of(reg, entity, text);
            if (!placement) {
                continue;
            }
            const res::tag font = text.font.is_valid() ? text.font : services.default_font();
            auto request = scn::detail::layout_request_of(scn::text_measure_request::of(text));
            request.text = shown;
            request.box = placement->box;
            const auto layout = services.layout(font, request, ds::frame_allocator());
            problems.add(entity, *layout);
            if (layout->run.status != rnd::layout_status::ok) {
                waits = true;
                continue;
            }
            waits = waits || layout->stale;
            services.request_glyphs(*layout);
            rnd::text_run run;
            run.world = placement->matrix;
            run.entity = entt::to_integral(entity);
            const auto* spatial = reg.try_get<scn::spatial_layers>(entity);
            run.layers = (spatial ? *spatial : scn::spatial_layers{}).mask.raw();
            run.size = text.size;
            if (text.overflow == scn::text_overflow::clip) {
                run.clip_box = placement->box;
            }
            const scn::ui_state_look* const look = scn::ui_draw::look_of(reg, entity);
            run.color = look && look->color ? *look->color : text.color;
            run.render_mode = static_cast<rnd::text_render_mode>(text.render_mode);
            run.pixel_snap = text.pixel_snap;
            if (const auto* asked = reg.try_get<scn::text_effects>(entity)) {
                run.effects = static_cast<std::uint32_t>(frame.effects.size());
                frame.effects.push_back(rnd::drawable_effects(scn::detail::effects_of(*asked), run.render_mode, run.color.a));
            }
            run.bounds = layout->run.bounds;
            run.lines = layout->run.lines;
            run.first_glyph = static_cast<std::uint32_t>(frame.glyphs.size());
            for (const rnd::glyph_quad& quad : layout->run.quads) {
                const rnd::glyph_cell* cell = services.glyph(*layout, quad);
                if (!cell || !cell->ready) {
                    waits = waits || cell || services.glyph_is_coming(*layout, quad);
                    continue;
                }
                frame.glyphs.push_back(rnd::glyph_over_cell(quad, *cell, text.size, atlas));
            }
            run.glyph_count = static_cast<std::uint32_t>(frame.glyphs.size()) - run.first_glyph;
            frame.runs.push_back(run);
        }
        report_hidden_keys(reg, world_shows_keys, problems);
        problems.publish();
        const auto run_count = static_cast<std::uint32_t>(frame.runs.size()) - first_run;
        if (run_count != 0) {
            frame.worlds.push_back(rnd::text_world{ world, first_run, run_count });
        }
        return waits;
    }

    constexpr float k_debug_text_px = 14.0f;

    // The letters of the world's debug labels, the same for each of its cameras. A letter that still loads is left out; the view
    // is drawn again anyway while it has labels.
    void lay_debug_texts(const entt::registry& reg, rnd::text_services& services, std::pmr::vector<rnd::debug_glyph_t>& out)
    {
        if (!scn::detail::shows_debug_draw(reg)) return;
        const auto& texts = scn::detail::find_debug_draw(reg)->texts();
        std::size_t bytes = 0;
        texts.visit([&](const scn::detail::debug_text& text) { bytes += text.length; });
        if (bytes == 0) return;
        out.reserve(bytes);
        const rnd::glyph_atlas_options& atlas = services.atlas().options();
        texts.visit([&](const scn::detail::debug_text& text) {
            rnd::text_request request;
            request.text = text.view();
            request.size = k_debug_text_px;
            request.wrap = rnd::text_wrap::none;
            const auto layout = services.layout(services.default_font(), request, ds::frame_allocator());
            if (layout->run.status != rnd::layout_status::ok) return;
            services.request_glyphs(*layout);
            const glm::vec2 corner{ std::round(-layout->run.bounds.x * 0.5f), -std::ceil(layout->run.bounds.y) };
            for (const rnd::glyph_quad& quad : layout->run.quads) {
                const rnd::glyph_cell* cell = services.glyph(*layout, quad);
                if (!cell || !cell->ready) continue;
                const rnd::text_glyph glyph = rnd::glyph_over_cell(quad, *cell, k_debug_text_px, atlas);
                rnd::debug_glyph_t& letter = out.emplace_back();
                letter.at = text.at;
                letter.rect_px = glm::vec4{ corner + glyph.position, glyph.extent };
                letter.uv_rect = glyph.uv_rect;
                letter.color = text.color;
                letter.page = services.page_texture(glyph.page);
                letter.depth_test = text.depth_test;
            }
        });
    }

    void report_cut_effects(scn::context_manager& contexts, std::vector<scn::detail::view_row>& rows)
    {
        contexts.for_each([&](scn::world_context& w) {
            if (!w.extract()) return;
            const entt::registry& reg = w.state();
            for (const auto [entity, text, effects] : reg.view<const scn::text_component, const scn::text_effects>().each()) {
                const std::string cut = rnd::cut_effects_text(scn::detail::effects_of(effects), static_cast<rnd::text_render_mode>(text.render_mode));
                if (!cut.empty()) {
                    rows.push_back({ &w, std::format("effects of text '{}': {}", scn::detail::node_path_text(reg, entity), cut) });
                }
            }
        });
    }

    bool draws_shadows(const rnd::frame_context& context, const res::tag& pipeline)
    {
        const rnd::compiled_pipeline* built = context.built_pipeline ? context.built_pipeline(pipeline) : nullptr;
        return built && std::ranges::any_of(built->passes, [](const rnd::compiled_pipeline_pass& pass) {
            return pass.enabled && pass.pass.filter && pass.pass.filter->queue == rnd::pass_filter_queue::shadow;
        });
    }

    struct shadowed_camera
    {
        std::size_t packet;
        scn::world_context* world;
        entt::entity camera;
        bool on_request;
        bool of_window;
    };

    // In a registry's ctx: the cameras drawn on request that were past the limit and still keep a picture without shadows.
    struct left_without_shadows
    {
        std::vector<entt::entity> cameras;
    };

    // Whether a camera was left without its map.
    bool limit_shadow_maps(scn::context_manager& contexts, std::pmr::vector<rnd::render_packet_t>& packets,
        std::pmr::vector<shadowed_camera>& shadowed, std::size_t max_maps)
    {
        std::ranges::stable_partition(shadowed, &shadowed_camera::of_window);
        for (std::size_t i = 0; i < shadowed.size(); ++i) {
            const shadowed_camera& each = shadowed[i];
            auto& reg = each.world->state();
            if (i < max_maps) {
                if (auto* left = reg.ctx().find<left_without_shadows>()) std::erase(left->cameras, each.camera);
                continue;
            }
            packets[each.packet].shadow.reset();
            packets[each.packet].shadow_draws.clear();
            if (each.on_request) {
                auto& left = reg.ctx().emplace<left_without_shadows>().cameras;
                if (std::ranges::find(left, each.camera) == left.end()) left.push_back(each.camera);
            }
        }

        // Woken only while the cameras drawn every frame leave a map: else such a camera would draw every frame and get none.
        // Those woken past the free maps are listed again and woken next frame, when the ones before them have theirs.
        const auto every_frame = static_cast<std::size_t>(std::ranges::count(shadowed, false, &shadowed_camera::on_request));
        std::size_t waiting = 0;
        contexts.for_each([&](scn::world_context& world) {
            auto& reg = world.state();
            if (auto* left = reg.ctx().find<left_without_shadows>()) {
                std::erase_if(left->cameras, [&](entt::entity camera) { return !reg.valid(camera) || !reg.all_of<scn::camera_pipeline>(camera); });
                waiting += left->cameras.size();
            }
        });
        if (waiting != 0 && every_frame < max_maps) {
            contexts.for_each([](scn::world_context& world) {
                auto& reg = world.state();
                if (auto* left = reg.ctx().find<left_without_shadows>()) {
                    for (const entt::entity camera : left->cameras) reg.get<scn::camera_pipeline>(camera).redraw = true;
                    left->cameras.clear();
                }
            });
        }
        return shadowed.size() > max_maps;
    }

    bool draws_by_hierarchy(const rnd::frame_context& context, const res::tag& pipeline)
    {
        const rnd::compiled_pipeline* built = context.hierarchy_order && context.built_pipeline ? context.built_pipeline(pipeline) : nullptr;
        return built && built->sorts_by_hierarchy();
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

    using scn::detail::packet_camera;

    // The order rnd::sort_packets_by_priority gives the packets themselves: both keep the order of equal layers.
    void sort_like_packets(std::span<packet_camera> cameras)
    {
        for (auto it = cameras.begin(); it != cameras.end(); ++it) {
            std::rotate(std::ranges::upper_bound(cameras.begin(), it, it->layer, {}, &packet_camera::layer), it, it + 1);
        }
    }

    // Textures that show each other: one of the views gets what the other's texture held before.
    void report_view_cycles(std::span<const rnd::render_packet_t> packets, std::span<const packet_camera> cameras,
        const rnd::texture_manager& textures, std::vector<scn::detail::view_row>& rows)
    {
        rnd::view_order order(packets, textures);
        for (std::size_t i = 0; i < packets.size(); ++i) {
            order.draw(i, [](std::size_t) {});
        }
        for (const rnd::view_order::cycle& found : order.cycles()) {
            const packet_camera& consumer = cameras[found.consumer];
            const packet_camera& shown = cameras[found.shown];
            rows.push_back({ consumer.world, std::format("{} and {} show each other's pictures: the first shows the second a frame late",
                scn::detail::camera_text(*consumer.world, consumer.entity), scn::detail::camera_text(*shown.world, shown.entity)) });
        }
    }

    constexpr std::uint32_t k_nine_slice_indices = 54;

    // What the images of every view draw with this frame, indexed by ui_image::premultiplied.
    using ui_material_ids = std::array<rnd::material_instance_id, 2>;

    // The pictures of the other states load with the node, so the first change of its state shows no placeholder.
    void ask_for_textures(const scn::ui_style& style, rnd::texture_manager& textures)
    {
        for (const auto* look : { &style.disabled, &style.pressed, &style.hovered, &style.focused }) {
            if (*look && (*look)->texture && (*look)->texture->is_valid()) textures.use(textures.require(*(*look)->texture));
        }
    }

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
            const scn::ui_state_look* const look = scn::ui_draw::look_of(reg, entity);
            std::optional<rnd::per_draw_params> own = scn::ui_draw::image_params(image, size, look);
            if (!own) continue;
            if (const auto* clip = rect ? reg.try_get<scn::ui_clip_rect>(entity) : nullptr;
                clip && scn::ui_clip_rect{ glm::max(clip->min, rect->min), glm::min(clip->max, rect->max) }.empty()) {
                continue;
            }
            if (!cut_to_container(reg, entity, view_projection, packet.camera.viewport, *own)) continue;
            if (const auto* style = reg.try_get<scn::ui_style>(entity)) ask_for_textures(*style, textures);
            const res::tag& texture = look && look->texture ? *look->texture : image.texture;
            if (texture.is_valid()) {
                own->texture = textures.require(texture);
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

    // A margin around a segment for its edge to fade in: in pixels, however small the camera shows a UI unit.
    constexpr float k_line_margin_px = 1.5f;
    constexpr float k_max_line_margin = 64.f;

    float line_margin(const glm::mat4& view_projection, const glm::ivec4& viewport, glm::vec2 at)
    {
        const glm::vec4 here = view_projection * glm::vec4{ at.x, -at.y, 0.f, 1.f };
        const glm::vec4 beside = view_projection * glm::vec4{ at.x + 1.f, -at.y, 0.f, 1.f };
        const glm::vec2 half_viewport{ viewport.z * 0.5f, viewport.w * 0.5f };
        const float pixels = glm::length((glm::vec2{ beside } / beside.w - glm::vec2{ here } / here.w) * half_viewport);
        return pixels > 0.f && std::isfinite(pixels) ? std::min(k_line_margin_px / pixels, k_max_line_margin) : 1.f;
    }

    // The unit direction from `from` to `to`; zero for points that make none.
    glm::vec2 direction_of(glm::vec2 from, glm::vec2 to)
    {
        const float length = glm::length(to - from);
        return length > 0.f && std::isfinite(length) ? (to - from) / length : glm::vec2{ 0.f };
    }

    // The normal of the cut at a joint of two directions, in the space of the segment that goes `along` (x forward, y up);
    // zero without a neighbour and where the line turns back on itself.
    glm::vec2 joint_cut(glm::vec2 neighbour, glm::vec2 along)
    {
        const glm::vec2 sum = neighbour + along;
        if (neighbour == glm::vec2{ 0.f } || !(glm::length(sum) > 0.1f)) return glm::vec2{ 0.f };
        const glm::vec2 normal = glm::normalize(glm::vec2{ sum.x, -sum.y });
        const glm::vec2 forward{ along.x, -along.y };
        return { glm::dot(normal, forward), glm::dot(normal, glm::vec2{ -forward.y, forward.x }) };
    }

    // Every segment of every ui_line as a transparent draw of a quad turned along it, cut like an image. Segments outside
    // the clip are left out. Before the packet's sort.
    void add_ui_lines(const entt::registry& reg, rnd::render_packet_t& packet, rnd::geometry_id mesh, rnd::material_instance_id material,
        const rnd::material_instance_cache& instances, const hierarchy_places* places)
    {
        if (!material.is_valid()) return;
        const glm::mat4 view_projection = packet.camera.projection_matrix * packet.camera.view_matrix;
        const auto variant = instances.get(material).base;
        for (const auto [entity, line] : reg.view<const scn::ui_line>(entt::exclude<scn::hidden_component>).each()) {
            const auto* rect = reg.try_get<scn::ui_rect>(entity);
            if (!rect || line.points.size() < 2 || !(line.width > 0.f) || !std::isfinite(line.width)) continue;
            const auto* own_layers = reg.try_get<scn::spatial_layers>(entity);
            const auto layers = rnd::visible_layers((own_layers ? *own_layers : scn::spatial_layers{}).mask.raw(), packet.camera.cull_mask);
            if (!layers) continue;
            std::optional<rnd::per_draw_params> own = scn::ui_draw::image_params(scn::ui_image{ .color = line.color }, glm::vec2{ 1.f });
            if (!own || !cut_to_container(reg, entity, view_projection, packet.camera.viewport, *own)) continue;
            const auto* clip = reg.try_get<scn::ui_clip_rect>(entity);
            const float half = line.width * 0.5f;
            const std::uint32_t order = places ? places->order(entity, rnd::hierarchy_place::image) : 0;
            glm::vec2 before{ 0.f };
            for (std::size_t i = 1; i < line.points.size(); ++i) {
                const glm::vec2 a = rect->min + line.points[i - 1];
                const glm::vec2 b = rect->min + line.points[i];
                const glm::vec2 direction = direction_of(a, b);
                if (direction == glm::vec2{ 0.f }) continue;
                const glm::vec2 previous = std::exchange(before, direction);
                if (clip && (glm::any(glm::lessThan(glm::max(a, b) + half, clip->min))
                        || glm::any(glm::greaterThan(glm::min(a, b) - half, clip->max)))) {
                    continue;
                }
                glm::vec2 next{ 0.f };
                for (std::size_t k = i + 1; k < line.points.size() && next == glm::vec2{ 0.f }; ++k) {
                    next = direction_of(rect->min + line.points[k - 1], rect->min + line.points[k]);
                }
                const glm::vec2 along = b - a;
                const float length = glm::length(along);
                const float margin = line_margin(view_projection, packet.camera.viewport, a);
                const float reach = half + margin;
                const glm::vec2 size{ length + 2.f * reach, 2.f * reach };

                rnd::draw_call_t draw;
                draw.geometry = mesh;
                draw.indices_count = k_nine_slice_indices;
                draw.material = material;
                draw.variant = variant;
                // The element's space has y up, the layout y down.
                glm::mat4 transform = scn::ui_element_matrix(scn::ui_rect{ a, a });
                transform = glm::rotate(transform, std::atan2(-along.y, along.x), glm::vec3{ 0.f, 0.f, 1.f });
                transform = glm::translate(transform, glm::vec3{ -reach, reach, 0.f });
                draw.transform = glm::scale(transform, glm::vec3{ size, 1.f });
                const float view_depth = -(packet.camera.view_matrix * draw.transform[3]).z;
                draw.sort_key = rnd::make_sort_key(rnd::draw_pass::transparent, draw.variant.value, draw.material.index, view_depth);
                if (places) draw.hierarchy_order = order;
                draw.layers = *layers;
                draw.per_draw.index = static_cast<uint32_t>(packet.per_draw.size());
                // What ui_line.vert reads: the quad, and the cuts that give each pixel of a joint to one segment.
                own->slice = glm::vec4{ size, reach, margin };
                own->slice_uv = glm::vec4{ length, 0.f, 0.f, 0.f };
                own->uv_rect = glm::vec4{ joint_cut(previous, direction), joint_cut(next, direction) };
                packet.per_draw.push_back(*own);
                packet.transparent_draws.push_back(draw);
            }
        }
    }

    // The engine's materials of the particles: a round dot, or the emitter's texture.
    struct particle_material_ids
    {
        rnd::material_instance_id dot;
        rnd::material_instance_id textured;
    };

    // Every emitter with live particles that the camera sees as one draw of quads that face it. An additive one goes to the
    // queue of its own, but for a view sorted by the hierarchy, which has one list. Before the packet's sort.
    void add_particles(const entt::registry& reg, rnd::render_packet_t& packet, rnd::frame_stream& stream,
        const particle_material_ids& materials, const rnd::material_instance_cache& instances, rnd::texture_manager& textures,
        const hierarchy_places* places)
    {
        const glm::mat4& view = packet.camera.view_matrix;
        // Unit vectors: a camera under a scaled node does not change how large a particle is.
        const glm::vec3 right = glm::normalize(glm::vec3{ view[0][0], view[1][0], view[2][0] });
        const glm::vec3 up = glm::normalize(glm::vec3{ view[0][1], view[1][1], view[2][1] });
        const ds::frustum seen = ds::frustum_from(packet.camera.projection_matrix * view);
        std::pmr::vector<rnd::stream_quad> quads(ds::frame_allocator());
        const auto draw_one = [&](entt::entity entity, const scn::particle_emitter& emitter,
            std::span<const scn::particles::particle> living, const glm::mat4& node, std::uint32_t mask) {
            if (living.empty()) return;
            const bool textured = emitter.texture.is_valid();
            const rnd::material_instance_id material = textured ? materials.textured : materials.dot;
            if (!material.is_valid()) return;
            const auto layers = rnd::visible_layers(mask, packet.camera.cull_mask);
            if (!layers) return;

            const scn::particles::emitter_params params = scn::params_of(emitter);
            const glm::mat4 place = emitter.follow_node ? scn::particles::unscaled(node) : glm::mat4{ 1.f };
            if (ds::test_frustum(seen, scn::particles::bounds_of(params, living, place)) == ds::frustum_test::outside) return;
            quads.clear();
            scn::particles::build_quads(params, living, place, right, up, quads);
            const rnd::stream_range range = stream.append_quads(quads);

            rnd::draw_call_t draw;
            draw.geometry = rnd::frame_stream_geometry;
            draw.ind_begin = range.ind_begin;
            draw.indices_count = range.indices_count;
            draw.material = material;
            draw.variant = instances.get(material).base;
            const float view_depth = -(view * node[3]).z;
            draw.sort_key = rnd::make_sort_key(rnd::draw_pass::transparent, draw.variant.value, draw.material.index, view_depth);
            if (places) draw.hierarchy_order = places->order(entity, rnd::hierarchy_place::image);
            draw.layers = *layers;
            const float glow = std::clamp(emitter.glow, 1.f, 20.f);
            if (textured || glow != 1.f) {
                rnd::per_draw_params own;
                if (textured) {
                    own.texture = textures.require(emitter.texture);
                    textures.use(own.texture);
                }
                // The vertex colour is eight bits a channel and stops at white: what is brighter goes beside it.
                own.tint = glm::vec4{ glow, glow, glow, 1.f };
                draw.per_draw.index = static_cast<uint32_t>(packet.per_draw.size());
                packet.per_draw.push_back(own);
            }
            const bool added = emitter.blend == scn::particles::blend_mode::additive && !places;
            (added ? packet.additive_draws : packet.transparent_draws).push_back(draw);
        };
        for (const auto [entity, emitter, runtime, node] :
            reg.view<const scn::particle_emitter, const scn::particle_runtime, const scn::world_transform>(entt::exclude<scn::hidden_component>).each()) {
            const auto* own_layers = reg.try_get<scn::spatial_layers>(entity);
            draw_one(entity, emitter, runtime.emitter.living(), node.world,
                (own_layers ? *own_layers : scn::spatial_layers{}).mask.raw());
        }
        if (const auto* orphans = reg.ctx().find<scn::particle_orphans>()) {
            for (const scn::particle_orphan& each : orphans->list) draw_one(entt::null, each.look, each.emitter.living(), each.node, each.layers);
        }
    }

    // Whether the camera's pipeline has a pass of the queue additive; true while it is not built yet.
    bool draws_additive(const rnd::frame_context& context, const res::tag& pipeline)
    {
        const rnd::compiled_pipeline* built = context.built_pipeline ? context.built_pipeline(pipeline) : nullptr;
        return !built || std::ranges::any_of(built->passes, [](const rnd::compiled_pipeline_pass& each) {
            return each.enabled && each.pass.filter && each.pass.filter->queue == rnd::pass_filter_queue::additive;
        });
    }

    // The first texture of a sky's material, as the sky pass reads it; no id for an empty slot.
    rnd::texture_id cubemap_of_sky(const rnd::texture_manager& textures, const scn::material_desc& material)
    {
        return material.samplers_textures.empty() ? rnd::texture_id{} : textures.id_of(material.samplers_textures.front());
    }

    const rnd::sky_light* light_of_sky(const rnd::frame_context& context, const scn::material_desc& material)
    {
        if (!context.skies || !context.textures) return nullptr;
        return context.skies->find(context.textures->binding(cubemap_of_sky(*context.textures, material)).handle);
    }

    // Told of every world, drawn now or not: a view that keeps its picture keeps its mirror.
    void keep_sky_mirrors(scn::context_manager& contexts, rnd::sky_mirrors& mirrors)
    {
        std::size_t skies = 0;
        contexts.for_each([&skies](scn::world_context& world) { skies += world.state().view<const scn::sky_component>().size(); });
        std::pmr::vector<res::tag> cubemaps(ds::frame_allocator());
        cubemaps.reserve(skies);
        contexts.for_each([&](scn::world_context& world) {
            for (const auto [entity, sky, mat] : world.state().view<const scn::sky_component, const scn::material_desc_component>().each()) {
                if (!(sky.reflection > 0.f)) continue;
                const auto material = mat.mlt_desc.get();
                if (material && !material->samplers_textures.empty() && material->samplers_textures.front().is_valid()) {
                    cubemaps.push_back(material->samplers_textures.front());
                }
            }
        });
        mirrors.keep(cubemaps);
    }

    // A sky that should light its world and has no cubemap that loaded to do it with.
    void report_dark_skies(const scn::world_context& world, const rnd::frame_context& context, std::vector<scn::detail::view_row>& rows)
    {
        for (const auto [entity, sky, mat] : world.state().view<const scn::sky_component, const scn::material_desc_component, const scn::renderable>().each()) {
            if (!(sky.ambient > 0.f) && !(sky.reflection > 0.f)) continue;
            const auto material = mat.mlt_desc.get();
            if (!material) continue;
            if (light_of_sky(context, *material)) {
                if (sky.reflection > 0.f && context.mirrors && context.mirrors->has_failed(material->samplers_textures.front())) {
                    rows.push_back({ &world, std::format("{}: its reflection shows nothing: the pictures of its cubemap did not load again",
                        scn::detail::node_path_text(world.state(), entity)) });
                }
                continue;
            }
            // Not loaded yet, or nobody has asked for it.
            const bool has_texture = !material->samplers_textures.empty() && material->samplers_textures.front().is_valid();
            const rnd::texture_id cubemap = cubemap_of_sky(*context.textures, *material);
            if (has_texture && !context.textures->is_ready(cubemap) && !context.textures->has_failed(cubemap)) continue;
            rows.push_back({ &world, std::format("{}: its {}: it is made of a cubemap in the first texture slot of the material, "
                "and there is none", scn::detail::node_path_text(world.state(), entity),
                sky.ambient > 0.f ? "ambient gives no light" : "reflection shows nothing") });
        }
    }

    // One row a world, at the first emitter that a limit cut short.
    void report_particle_limits(const entt::registry& reg, const scn::world_context& world, std::vector<scn::detail::view_row>& rows)
    {
        for (const auto [entity, runtime] : reg.view<const scn::particle_runtime>().each()) {
            if (runtime.emitter.refused() == 0) continue;
            rows.push_back({ &world, std::format("{}: max_particles or particles/max_alive keeps particles from being born",
                scn::detail::node_path_text(reg, entity)) });
            return;
        }
    }

    // The em of a run on the screen of a perspective view; a run behind the camera is not judged. An orthographic view
    // draws every size: the screen's UI must not lose its small texts.
    bool too_small_to_draw(const rnd::text_run& run, const rnd::camera_render_data_t& camera,
        const glm::mat4& clip_from_entity, float min_pixels)
    {
        const float w = clip_from_entity[3][3];
        const bool orthographic = camera.projection_matrix[2][3] == 0.0f;
        if (orthographic || w <= 0.0f) {
            return false;
        }
        const float pixels_per_unit = std::abs(camera.projection_matrix[1][1]) * static_cast<float>(camera.viewport.w) * 0.5f / w;
        return run.size * glm::length(glm::vec3(run.world[1])) * pixels_per_unit < min_pixels;
    }

    // The draws of one world's texts. Their quads go to the frame's vertex stream once and serve every camera of the
    // world, except a run a view snaps to its pixels, which has quads of its own there.
    class world_text_draws
    {
    public:
        world_text_draws(const rnd::text_frame& frame, const rnd::text_world& world)
            : m_frame(frame)
            , m_runs(frame.runs_of(world))
        {
            m_shared.resize(m_runs.size());
            std::size_t most = 0;
            for (const rnd::text_run& run : m_runs) {
                const std::size_t pages = page_count(run);
                m_range_bound += pages;
                if (const rnd::text_effects* effects = m_frame.effects_of(run)) {
                    const std::size_t layers = rnd::layers_of(*effects, run.render_mode, true).size();
                    m_draw_bound += pages * layers;
                    m_layer_bound += layers;
                } else {
                    m_draw_bound += pages;
                }
                most = std::max(most, pages);
            }
            m_ranges.reserve(m_range_bound);
            m_snapped.reserve(most);
        }

        // The most draws one camera gets: one for each layer on each page of each run.
        std::size_t draws() const { return m_draw_bound; }
        // The most layers with parameters of their own in one camera.
        std::size_t layers() const { return m_layer_bound; }

        void add(const entt::registry& reg, rnd::render_packet_t& packet, rnd::frame_context& context, rnd::text_services& services,
            const hierarchy_places* places)
        {
            auto& stream = context.data.require<rnd::frame_stream>();
            const rnd::camera_render_data_t& camera = packet.camera;
            const glm::mat4 clip_from_world = camera.projection_matrix * camera.view_matrix;
            const bool by_hierarchy = draws_by_hierarchy(context, camera.pipeline);
            const int page_size = services.atlas().options().page_size;
            for (std::size_t index = 0; index < m_runs.size(); ++index) {
                const rnd::text_run& run = m_runs[index];
                if (run.glyph_count == 0) {
                    continue;
                }
                const auto visible = rnd::visible_layers(run.layers, camera.cull_mask);
                if (!visible) {
                    continue;
                }
                const glm::mat4 clip_from_entity = clip_from_world * run.world;
                if (too_small_to_draw(run, camera, clip_from_entity, services.min_pixels())) {
                    continue;
                }
                const auto entity = static_cast<entt::entity>(run.entity);
                rnd::per_draw_params own;
                if (!cut_to_container(reg, entity, clip_from_world, camera.viewport, own)) {
                    continue;
                }
                const std::shared_ptr<rnd::material_desc> desc = services.text_material(run.render_mode);
                if (!desc) {
                    continue;
                }
                std::optional<rnd::pixel_grid> grid;
                if (run.pixel_snap) {
                    grid = rnd::pixel_grid_of(clip_from_entity, { camera.viewport.z, camera.viewport.w });
                }
                const std::span<const rnd::text_page_range> ranges = ranges_of(stream, index, grid);
                const rnd::material_instance_id material = context.materials->acquire(desc, false, false);
                const bool cutout = run.render_mode == rnd::text_render_mode::cutout;
                const rnd::variant_id variant = cutout ? context.materials->get(material).opaque
                    : context.materials->get(material).base;
                const float view_depth = -(camera.view_matrix * run.world[3]).z;
                rnd::draw_call_t dc;
                dc.geometry = rnd::frame_stream_geometry;
                dc.transform = run.world;
                dc.material = material;
                dc.variant = variant;
                dc.layers = *visible;
                dc.sort_key = rnd::make_sort_key(cutout ? rnd::draw_pass::opaque : rnd::draw_pass::transparent,
                    variant.value, material.index, view_depth);
                if (places) {
                    dc.hierarchy_order = places->order(entity, rnd::hierarchy_place::text);
                }
                const auto draw_pages = [&] {
                    for (const rnd::text_page_range& range : ranges) {
                        own.texture = services.page_texture(range.page);
                        if (!own.texture.is_valid()) {
                            continue;
                        }
                        dc.ind_begin = range.range.ind_begin;
                        dc.indices_count = range.range.indices_count;
                        dc.per_draw.index = static_cast<std::uint32_t>(packet.per_draw.size());
                        packet.per_draw.push_back(own);
                        (cutout ? packet.opaque_draws : packet.transparent_draws).push_back(dc);
                    }
                };
                const rnd::text_effects* effects = m_frame.effects_of(run);
                if (!effects) {
                    draw_pages();
                    continue;
                }
                const glm::vec4 slice = rnd::effect_slice(*effects, page_size);
                // A whole layer before the next one: the outline of a letter does not cover its neighbour, whatever pages they are on.
                // The draws of a text have one sort key and one place in the hierarchy, and both sorts keep the order of equals.
                for (const rnd::text_layer layer : rnd::layers_of(*effects, run.render_mode, by_hierarchy)) {
                    dc.params = {};
                    own.slice = glm::vec4{ 0.0f };
                    if (layer != rnd::text_layer::letters) {
                        own.slice = slice;
                        dc.params.index = static_cast<std::uint32_t>(packet.params.size());
                        packet.params.push_back(rnd::effect_params(*effects, layer));
                    }
                    draw_pages();
                }
            }
        }

    private:
        struct built_run
        {
            bool built = false;
            std::uint32_t first = 0;
            std::uint32_t count = 0;
        };

        // Pages past the 64th count as one: the bound of a reserve.
        std::size_t page_count(const rnd::text_run& run) const
        {
            std::uint64_t pages = 0;
            for (const rnd::text_glyph& glyph : m_frame.glyphs_of(run)) {
                pages |= std::uint64_t{ 1 } << std::min<std::uint32_t>(glyph.page, 63);
            }
            return static_cast<std::size_t>(std::popcount(pages));
        }

        std::span<const rnd::text_page_range> ranges_of(rnd::frame_stream& stream, std::size_t index,
            const std::optional<rnd::pixel_grid>& grid)
        {
            const rnd::text_run& run = m_runs[index];
            rnd::text_geometry_style style{ run.color, run.render_mode, run.clip_box };
            if (const rnd::text_effects* effects = m_frame.effects_of(run)) {
                style.shadow_offset = effects->shadow_offset * run.size;
            }
            if (grid) {
                m_snapped.clear();
                rnd::append_text_quads(stream, m_frame.glyphs_of(run), style, grid, m_snapped);
                return m_snapped;
            }
            built_run& shared = m_shared[index];
            if (!shared.built) {
                shared.built = true;
                shared.first = static_cast<std::uint32_t>(m_ranges.size());
                rnd::append_text_quads(stream, m_frame.glyphs_of(run), style, std::nullopt, m_ranges);
                shared.count = static_cast<std::uint32_t>(m_ranges.size()) - shared.first;
            }
            return std::span<const rnd::text_page_range>(m_ranges).subspan(shared.first, shared.count);
        }

        const rnd::text_frame& m_frame;
        std::span<const rnd::text_run> m_runs;
        std::size_t m_range_bound = 0;
        std::size_t m_draw_bound = 0;
        std::size_t m_layer_bound = 0;
        std::pmr::vector<built_run> m_shared{ ds::frame_allocator() };
        std::pmr::vector<rnd::text_page_range> m_ranges{ ds::frame_allocator() };
        std::pmr::vector<rnd::text_page_range> m_snapped{ ds::frame_allocator() };
    };

    // Sized from every extracted world's texts before any is laid out, so the frame allocator gives each list one
    // block. A text has at most one glyph per byte, and an ellipsis adds three.
    template<class IsLeftOut>
    rnd::text_frame& make_text_frame(rnd::frame_context& context, scn::context_manager& contexts, const IsLeftOut& is_left_out)
    {
        if (context.data.has_value<rnd::text_frame>()) {
            // Left by a frame that threw before frame_end.
            context.data.destruct<rnd::text_frame>();
        }
        auto& frame = context.data.construct<rnd::text_frame>(ds::frame_allocator());
        std::size_t worlds = 0;
        std::size_t runs = 0;
        std::size_t glyphs = 0;
        std::size_t effects = 0;
        contexts.for_each([&](scn::world_context& w) {
            if (!w.extract() || is_left_out(w)) return;
            ++worlds;
            effects += w.state().view<scn::text_effects>().size();
            w.state().view<scn::text_component>().each([&](entt::entity entity, const scn::text_component& text) {
                ++runs;
                glyphs += shown_text(w.state(), entity, text).size() + 3;
            });
        });
        frame.worlds.reserve(worlds);
        frame.runs.reserve(runs);
        frame.glyphs.reserve(glyphs);
        frame.effects.reserve(effects);
        return frame;
    }
}

struct scn::render_data_extractor::engine_files
{
    explicit engine_files(res::resource_system& resources)
        : mesh(resources.engine_file("shapes/nine_slice.geom.desc"))
        , straight(resources, resources.engine_file("materials/ui_image.material.desc"))
        , premultiplied(resources, resources.engine_file("materials/ui_image_premultiplied.material.desc"))
        , line(resources, resources.engine_file("materials/ui_line.material.desc"))
        , particle(resources, resources.engine_file("materials/particle.material.desc"))
        , particle_textured(resources, resources.engine_file("materials/particle_textured.material.desc"))
    {}

    res::tag mesh;
    rnd::engine_material straight;
    rnd::engine_material premultiplied;
    rnd::engine_material line;
    rnd::engine_material particle;
    rnd::engine_material particle_textured;
};

scn::render_data_extractor::render_data_extractor(context_manager& contexts, rnd::text_services* text, res::resource_system* resources, ds::task_system* tasks)
    : m_contexts(contexts)
    , m_text(text)
    , m_resources(resources)
    , m_tasks(tasks)
    , m_own_targets(std::make_unique<detail::own_targets>())
{}

scn::render_data_extractor::~render_data_extractor() = default;

void scn::render_data_extractor::extract(rnd::frame_context& context) {
    PROFILE_SCOPE("ExtractRenderData");
    // The services are injected into frame_context by render_system::begin_frame, which the `extract`
    // stage runs before this extractor. Catch a missing/mis-ordered injection early.
    ASSERT_MSG(context.materials, "frame_context material instance cache not injected (RHI R6b)");

    std::pmr::vector<rnd::render_packet_t> packets(ds::frame_allocator());

    // Markers over objects (WORLD_MESSAGING 3): resolved here, after every update of the frame, from the
    // current transforms and cameras, so a marker never lags behind its target.
    scn::resolve_screen_anchors(m_contexts, context.backbuffer_size);

    if (context.mirrors) keep_sky_mirrors(m_contexts, *context.mirrors);

    std::vector<detail::view_row> view_rows;
    const auto ui_materials_of_frame = [&] {
        ui_material_ids ids;
        if (!m_resources || !context.textures) return ids;
        if (!m_engine_files) m_engine_files = std::make_unique<engine_files>(*m_resources);
        if (const auto desc = m_engine_files->straight.get()) ids[0] = context.materials->acquire(desc, false, false);
        if (const auto desc = m_engine_files->premultiplied.get()) ids[1] = context.materials->acquire(desc, false, false);
        return ids;
    };
    const auto line_material_of_frame = [&] {
        rnd::material_instance_id id{};
        if (!m_resources || !context.textures) return id;
        if (!m_engine_files) m_engine_files = std::make_unique<engine_files>(*m_resources);
        if (const auto desc = m_engine_files->line.get()) id = context.materials->acquire(desc, false, false);
        return id;
    };
    const auto particle_materials_of_frame = [&] {
        particle_material_ids ids;
        if (!m_resources || !context.textures) return ids;
        if (!m_engine_files) m_engine_files = std::make_unique<engine_files>(*m_resources);
        if (const auto desc = m_engine_files->particle.get()) ids.dot = context.materials->acquire(desc, false, false);
        if (const auto desc = m_engine_files->particle_textured.get()) ids.textured = context.materials->acquire(desc, false, false);
        return ids;
    };

    std::pmr::vector<detail::texture_view> texture_views(ds::frame_allocator());
    std::pmr::vector<detail::shown_texture> shown_textures(ds::frame_allocator());
    if (context.textures) {
        m_own_targets->update(m_contexts, *context.textures);
        texture_views = detail::collect_texture_views(m_contexts, *context.textures, *m_own_targets, view_rows);
        if (!m_display_shaders) m_display_shaders = std::make_unique<detail::display_shader_problems>();
        shown_textures = detail::collect_shown_textures(m_contexts, *context.textures, *m_own_targets, texture_views, context.shader_reads,
            *m_display_shaders, view_rows);
        detail::mark_linear_outputs(texture_views, shown_textures, context);
    }
    if (!m_view_refresh) m_view_refresh = std::make_unique<detail::view_refresh>();
    if (!m_culler) m_culler = std::make_unique<detail::mesh_culler>(m_tasks);
    m_view_refresh->begin_frame(texture_views, shown_textures, *m_own_targets, m_text ? m_text->font_changes() : 0, context);
    // A world all of whose cameras keep their last picture.
    const auto is_idle_world = [&](scn::world_context& w) {
        const auto cameras = w.state().view<scn::camera_component>();
        return !cameras.empty() && std::ranges::all_of(cameras, [&](entt::entity camera) { return m_view_refresh->is_idle(w, camera); });
    };
    rnd::text_frame* text_frame = nullptr;
    if (m_text) {
        ASSERT_MSG(m_text->on_owner_thread(), "render_data_extractor: the text services' thread only");
        text_frame = &make_text_frame(context, m_contexts, is_idle_world);
        report_cut_effects(m_contexts, view_rows);
    }
    // The camera of each packet, in step with the packets.
    std::pmr::vector<packet_camera> packet_cameras(ds::frame_allocator());
    std::size_t cameras = 0;
    m_contexts.for_each([&](scn::world_context& w) {
        if (w.extract()) cameras += w.state().view<scn::camera_component>().size();
    });
    packet_cameras.reserve(cameras);

    std::pmr::vector<shadowed_camera> shadowed(ds::frame_allocator());
    shadowed.reserve(cameras);
    // The cameras drawn in this frame that see more lights than light them.
    std::pmr::vector<std::pair<const scn::world_context*, entt::entity>> lights_left_out(ds::frame_allocator());
    lights_left_out.reserve(cameras);
    const auto extract_world = [&](const scn::context_set& set, scn::world_context& w) {
        if (!w.extract() || is_idle_world(w)) return;
        auto& reg = w.state();
        bool text_waits = false;
        if (text_frame) {
            PROFILE_SCOPE("Extract.Text");
            const auto& systems = w.systems();
            const bool shows_keys = systems && std::ranges::find(*systems, scn::k_localize_text_system) != systems->end();
            text_waits = extract_world_text(reg, w.get_id(), shows_keys, *m_text, *text_frame);
        }

        const std::size_t images = reg.view<scn::ui_image>().size();
        const ui_material_ids ui_materials = images != 0 ? ui_materials_of_frame() : ui_material_ids{};
        std::size_t lines = 0;
        for (const auto [entity, line] : reg.view<const scn::ui_line>().each()) lines += line.points.size() > 1 ? line.points.size() - 1 : 0;
        const rnd::material_instance_id line_material = lines != 0 ? line_material_of_frame() : rnd::material_instance_id{};
        const auto* orphans = reg.ctx().find<scn::particle_orphans>();
        const std::size_t emitters = reg.view<scn::particle_runtime>().size() + (orphans ? orphans->list.size() : 0);
        report_particle_limits(reg, w, view_rows);
        const particle_material_ids particle_materials = emitters != 0 ? particle_materials_of_frame() : particle_material_ids{};

        // Collect per-world lights
        rnd::scene_lights_t world_lights;
        struct casting_light { glm::vec3 direction; float distance; float bias; std::uint32_t index; };
        std::optional<casting_light> casting;
        for (auto [l_ent, light] : reg.view<scn::directional_light>().each()) {
            rnd::scene_lights_t::directional_light_t dl;
            const auto* node = reg.try_get<scn::world_transform>(l_ent);
            dl.direction = node ? scn::light_direction_in_world(light.direction, node->world) : light.direction;
            dl.diffuse   = light.diffuse;
            dl.ambient   = light.ambient;
            dl.specular  = light.specular;
            if (light.cast_shadows && !casting) {
                casting = casting_light{ glm::vec3(dl.direction), light.shadow_distance, light.shadow_bias,
                    static_cast<std::uint32_t>(world_lights.directional.size()) };
            }
            world_lights.directional.push_back(dl);
        }
        std::pmr::vector<detail::placed_light> placed_lights(ds::frame_allocator());
        placed_lights.reserve(reg.view<scn::point_light>().size() + reg.view<scn::spot_light>().size());
        const auto place_lights = [&]<class Light>(std::type_identity<Light>) {
            for (const auto [l_ent, light] : reg.view<Light>().each()) {
                const auto* node = reg.try_get<scn::world_transform>(l_ent);
                if (!node || reg.all_of<scn::hidden_component>(l_ent)) continue;
                if (const auto placed = detail::light_in_world(light, node->world)) placed_lights.push_back(*placed);
            }
        };
        place_lights(std::type_identity<scn::point_light>{});
        place_lights(std::type_identity<scn::spot_light>{});

        std::pmr::vector<rnd::debug_glyph_t> debug_glyphs(ds::frame_allocator());
        if (m_text) lay_debug_texts(reg, *m_text, debug_glyphs);

        std::optional<hierarchy_places> places;
        std::optional<world_text_draws> texts;
        if (text_frame && context.data.has_value<rnd::frame_stream>() && !text_frame->worlds.empty()
            && text_frame->worlds.back().world == w.get_id()) {
            texts.emplace(*text_frame, text_frame->worlds.back());
        }

        for (auto [ent, cam] : reg.view<scn::camera_component>().each()) {
            const auto camera_viewport = rnd::effective_camera_viewport(
                cam.m_viewport, rnd::targets_backbuffer(cam.color_targets), context.backbuffer_size);
            if (!camera_viewport || detail::is_left_out(texture_views, w, ent) || m_view_refresh->is_idle(w, ent)) {
                continue;
            }
            if (context.hierarchy_order && !places) {
                PROFILE_SCOPE("Extract.Hierarchy");
                places.emplace(reg);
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
            packet.camera.projection_matrix = scn::camera_projection_matrix(reg, ent, vp_rect);
            for (const res::tag& target : cam.color_targets) packet.camera.color_targets.push_back(m_own_targets->of(reg, ent, target));
            packet.camera.depth_target = m_own_targets->of(reg, ent, cam.depth_target);
            packet.camera.tp_accum_target = m_own_targets->of(reg, ent, cam.tp_accum_target);
            packet.camera.tp_reveal_target = m_own_targets->of(reg, ent, cam.tp_reveal_target);
            packet.camera.render_priority = cam.layer;
            packet.linear_output = std::ranges::any_of(texture_views, [&](const detail::texture_view& known) {
                return known.linear_output && known.world == &w && known.entity == ent;
            });
            packet.camera.clear = clear_mode_of(cam.clear);
            packet.camera.wireframe = cam.wireframe;
            packet.editor_camera = reg.all_of<scn::tool_camera>(ent);
            packet.window_camera = reg.all_of<scn::window_camera>(ent);
            packet.camera.time = rnd::shader_time(reg.ctx().get<scn::world_time>().seconds);
            auto* const view = reg.try_get<scn::camera_pipeline>(ent);
            // Left out of this packet because it still loads: the view asks again until it is there.
            bool waits = text_waits || (images != 0 && m_engine_files && (m_engine_files->straight.is_loading() || m_engine_files->premultiplied.is_loading()))
                || (lines != 0 && m_engine_files && m_engine_files->line.is_loading());
            if (view) {
                packet.camera.pipeline = view->pipeline;
                packet.camera.cull_mask = view->cull_mask.raw();
            }

            auto meshes_view = reg.view<scn::name_component, scn::mesh_component, scn::geometry_component, scn::material_desc_component, scn::world_transform, scn::renderable>();
            auto mesh_count = meshes_view.size_hint();
            const std::size_t text_draws = texts ? texts->draws() : 0;
            packet.opaque_draws.reserve(mesh_count + text_draws);
            packet.transparent_draws.reserve(mesh_count + images + lines + text_draws + emitters);
            packet.additive_draws.reserve(emitters);
            packet.per_draw.reserve(images + lines + text_draws + shown_textures.size() + emitters);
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
            packet.params.reserve(own_params.size() + (texts ? texts->layers() : 0));
            const auto layers = reg.view<scn::spatial_layers>();
            std::pmr::unordered_map<res::tag, uint32_t> geometry_ids(ds::frame_allocator());
            std::pmr::unordered_map<res::tag, uint32_t> skin_ids(ds::frame_allocator());
            geometry_ids.reserve(mesh_count + 1);
            const auto displays = reg.view<scn::world_display>();
            const auto intern = [](auto& ids, auto& table, const auto& value) {
                const auto [it, added] = ids.try_emplace(value, static_cast<uint32_t>(table.size()));
                if (added) {
                    table.push_back(value);
                }
                return it->second;
            };
            const glm::mat4 view_projection = packet.camera.projection_matrix * packet.camera.view_matrix;
            m_culler->set_view(view_projection);
            // Not in one comparison: the size could be read before the lights are put in.
            const std::size_t seen_lights = placed_lights.empty() ? 0
                : detail::pick_lights(placed_lights, ds::frustum_from(view_projection), packet.camera.view_position, packet.lights.points);
            const bool sees_too_many_lights = seen_lights > packet.lights.points.size();
            if (sees_too_many_lights) lights_left_out.emplace_back(&w, ent);
            std::optional<detail::shadow_fit> fit;
            if (casting && draws_shadows(context, packet.camera.pipeline)) {
                fit = detail::fit_shadow(packet.camera.view_matrix, packet.camera.projection_matrix, casting->direction, casting->distance);
            }
            // Open towards the light: what casts from anywhere between it and the covered part.
            ds::frustum cast_volume{};
            float highest_caster = std::numeric_limits<float>::lowest();
            if (fit) {
                cast_volume = ds::frustum_from(fit->projection(fit->centre.z + fit->radius + 1.0e5f) * fit->view);
                packet.shadow.emplace();
                const bool of_window = packet.window_camera || rnd::targets_backbuffer(cam.color_targets);
                // The camera of a window is drawn every frame whatever it asks, as view_refresh has it.
                const bool on_request = !of_window && view && view->refresh == scn::camera_refresh::on_request;
                shadowed.push_back({ packets.size(), &w, ent, on_request, of_window });
                packet.shadow_draws.reserve(mesh_count);
            }
            const auto* holds = reg.ctx().find<scn::geometry_holds>();
            for (auto&& [m_ent, name, mesh, geom, mat, m_trans] : meshes_view.each()) {

                const auto own_layers = layers.contains(m_ent) ? layers.get<scn::spatial_layers>(m_ent) : scn::spatial_layers{};
                const auto visible = rnd::visible_layers(own_layers.mask.raw(), packet.camera.cull_mask);
                if (!visible) {
                    continue;
                }

                const auto mlt_ptr = mat.mlt_desc.get();
                if (!mlt_ptr) {
                    waits = waits || is_loading(mat.mlt_desc);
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
                            reg.all_of<scn::bone_matrices_component>(skel_ent) &&
                            // Without a matrix the mesh is drawn without its skeleton: a count of 0 would check nothing.
                            !reg.get<scn::bone_matrices_component>(skel_ent).matrices.empty()) {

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

                if (const auto* shown = displays.contains(m_ent) ? detail::find_shown(shown_textures, w, m_ent) : nullptr) {
                    rnd::per_draw_params own;
                    own.texture = shown->texture;
                    own.uv_rect = shown->uv_rect;
                    if (shown->target && !rnd::targets_backbuffer(cam.color_targets) && *shown->target == packet.camera.color_targets[0]) {
                        // Reading the texture that is being drawn into gives nothing defined.
                        own.texture = detail::empty_slot(*context.textures);
                        view_rows.push_back({ &w, std::format("{} shows nothing in {}: that camera draws into the same texture",
                            detail::display_text(w, m_ent), detail::camera_text(w, ent)) });
                    }
                    dc.per_draw.index = static_cast<uint32_t>(packet.per_draw.size());
                    packet.per_draw.push_back(own);
                }

                const rnd::compiled_material* material = nullptr;
                {
                    PROFILE_SCOPE("Extract.ShaderDesc");
                    // Compiled (and its textures asked for) by the cache, and only when the desc, skinning or a texture changed.
                    dc.material = context.materials->acquire(mlt_ptr, has_skinning, mat.dirty);
                    mat.dirty = false;
                    material = &context.materials->get(dc.material);
                }
                const auto* held = holds ? holds->find(m_ent) : nullptr;
                // A geom_tag written without a patch is drawn at once; the hold still has the old geometry.
                if (held && held->get_tag() != geom.geom_tag) held = nullptr;

                bool casts = fit && (queue == scn::pass_queue::OPAQUE || queue == scn::pass_queue::MIX);
                if (casts) {
                    const auto box = held ? m_culler->world_box(held->get(), mesh.mesh, m_trans.world) : std::nullopt;
                    // Without a box that holds its vertices a caster may stand anywhere: the near plane is pulled all the way.
                    const bool bounded = box && !has_skinning && material->culled_by_bounds;
                    casts = !bounded || ds::test_frustum(cast_volume, *box) != ds::frustum_test::outside;
                    if (casts) {
                        highest_caster = (std::max)(highest_caster,
                            bounded ? ds::transformed(*box, fit->view).max.z : (std::numeric_limits<float>::max)());
                    }
                }
                // A skeleton moves vertices out of the box of the bind pose.
                const bool seen = !material->culled_by_bounds || has_skinning || !held
                    || !m_culler->outside(held->get(), mesh.mesh, m_trans.world);
                if (!seen && !casts) continue;

                if (auto* own = own_params.contains(m_ent) ? &own_params.get<scn::material_params_override>(m_ent) : nullptr; own && own->mask != 0 && own->block) {
                    rnd::object_params params;
                    if (own->block->layout == material->params_block->layout) {
                        params.mask = own->mask;
                        std::copy(std::begin(own->values), std::end(own->values), std::begin(params.values));
                    } else {
                        params.mask = rnd::move_object_params(*own->block, own->mask, own->values, *material->params_block, params.values);
                        // Once for a value nobody writes any more. One this block lacks stays where it is: the object may get
                        // back the material that has it.
                        if (std::popcount(params.mask) == std::popcount(own->mask)) {
                            own->block = material->params_block;
                            own->mask = params.mask;
                            std::copy(std::begin(params.values), std::end(params.values), std::begin(own->values));
                        }
                    }
                    if (params.mask != 0) {
                        dc.params.index = static_cast<uint32_t>(packet.params.size());
                        packet.params.push_back(params);
                    }
                }
                if (casts) {
                    rnd::draw_call_t caster = dc;
                    caster.variant = material->opaque;
                    caster.sort_key = rnd::make_sort_key(rnd::draw_pass::opaque, caster.variant.value, caster.material.index, 0.0f);
                    packet.shadow_draws.push_back(std::move(caster));
                }
                if (!seen) continue;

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

            if (fit) {
                rnd::sort_draws(packet.shadow_draws);
                // A view drawn on request keeps its picture: not one whose shadows may still change.
                waits = waits || m_culler->waited();
                packet.shadow->view = fit->view;
                packet.shadow->projection = fit->projection(highest_caster);
                packet.shadow->bias = casting->bias;
                packet.shadow->light = casting->index;
            }

            if (images != 0 && m_engine_files && context.textures) {
                PROFILE_SCOPE("Extract.UiImages");
                add_ui_images(reg, packet, rnd::geometry_id{ intern(geometry_ids, packet.geometries, m_engine_files->mesh) }, ui_materials,
                    *context.materials, *context.textures, places ? &*places : nullptr);
            }

            if (lines != 0 && m_engine_files && context.textures) {
                PROFILE_SCOPE("Extract.UiLines");
                add_ui_lines(reg, packet, rnd::geometry_id{ intern(geometry_ids, packet.geometries, m_engine_files->mesh) }, line_material,
                    *context.materials, places ? &*places : nullptr);
            }

            if (emitters != 0 && context.textures && context.data.has_value<rnd::frame_stream>()) {
                PROFILE_SCOPE("Extract.Particles");
                add_particles(reg, packet, context.data.require<rnd::frame_stream>(), particle_materials, *context.materials,
                    *context.textures, places ? &*places : nullptr);
                if (!packet.additive_draws.empty() && !draws_additive(context, packet.camera.pipeline)) {
                    std::string row = std::format("{} has no pass of the queue additive: additive particles are not drawn",
                        packet.camera.pipeline.view().empty() ? std::string_view{ "the default pipeline" } : packet.camera.pipeline.view());
                    if (std::ranges::none_of(view_rows, [&](const detail::view_row& each) { return each.world == &w && each.text == row; })) {
                        view_rows.push_back({ &w, std::move(row) });
                    }
                }
            }
            // A view drawn on request keeps its picture: not one without the particles whose material is on its way.
            if (emitters != 0 && m_engine_files) waits = waits || m_engine_files->particle.is_loading() || m_engine_files->particle_textured.is_loading();

            if (texts) {
                PROFILE_SCOPE("Extract.TextDraws");
                texts->add(reg, packet, context, *m_text, places ? &*places : nullptr);
                waits = waits || m_text->materials_are_loading();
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
                    // After acquire: it is what loads the cubemap.
                    const rnd::sky_light* light = sky.ambient > 0.f ? light_of_sky(context, *sky_desc) : nullptr;
                    packet.lights.sky = light ? light->colors : std::array<glm::vec3, 6>{};
                    packet.lights.sky_ambient = light ? sky.ambient : 0.f;
                    packet.lights.sky_mirror = {};
                    packet.lights.sky_reflection = sky.reflection;
                    if (sky.reflection > 0.f && context.mirrors && context.textures && !sky_desc->samplers_textures.empty()) {
                        const res::tag& cubemap = sky_desc->samplers_textures.front();
                        packet.lights.sky_mirror = context.mirrors->find(cubemap, context.textures->binding(cubemap_of_sky(*context.textures, *sky_desc)).handle);
                        waits = waits || context.mirrors->is_loading(cubemap);
                    }
                } else {
                    waits = waits || is_loading(mat.mlt_desc);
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
            detail::extract_debug_draw(reg, packet.debug_draws);
            packet.debug_draws.glyphs.assign(debug_glyphs.begin(), debug_glyphs.end());

            if (view) {
                view->redraw = waits;
            }
            if (context.content) {
                m_view_refresh->remember(w, ent, packet, !reg.view<scn::text_component>().empty(), sees_too_many_lights, context);
            }
            packets.push_back(std::move(packet));
            packet_cameras.push_back({ &set, &w, ent, cam.layer });
        }
    };
    m_contexts.for_each_set([&](scn::context_set& set) {
        set.for_each([&](scn::world_context& w) { extract_world(set, w); });
    });
    m_contexts.for_each([&](scn::world_context& w) {
        if (!w.extract()) return;
        if (context.textures) report_dark_skies(w, context, view_rows);
        for (const entt::entity camera : w.state().view<scn::camera_component>()) {
            const bool drawn_so = std::ranges::find(lights_left_out, std::pair{ static_cast<const scn::world_context*>(&w), camera }) != lights_left_out.end();
            if (drawn_so || m_view_refresh->keeps_lights_left_out(w, camera)) {
                view_rows.push_back({ &w, std::format("{} sees more than {} point and spot lights: only the nearest {} light it",
                    detail::camera_text(w, camera), rnd::lights_params::MAX_LIGHT_COUNT, rnd::lights_params::MAX_LIGHT_COUNT) });
            }
        }
    });

    const auto max_shadow_maps = static_cast<std::size_t>((std::max)(0, static_cast<int>(*cfg_max_shadow_maps)));
    if (limit_shadow_maps(m_contexts, packets, shadowed, max_shadow_maps) && !std::exchange(m_told_shadow_limit, true)) {
        egLOG_WARN("scene", "more than {} cameras have shadows in one frame: the rest draw without them (render/max_shadow_maps)",
            max_shadow_maps);
    }

    // In render order already here: render_frame sorts too, for packets that come from elsewhere, and then moves none.
    rnd::sort_packets_by_priority(packets);
    sort_like_packets(packet_cameras);
    detail::lay_screen_displays(m_contexts, context, packets, packet_cameras, shown_textures, view_rows);
    if (!shown_textures.empty()) {
        report_view_cycles(packets, packet_cameras, *context.textures, view_rows);
    }
    if (context.textures) {
        m_contexts.for_each([&](world_context& world) {
            if (const auto* bones = world.state().ctx().find<scn::bone_place_problems>()) {
                for (const std::string& row : bones->rows) view_rows.push_back({ &world, row });
            }
            if (const auto* sizes = world.state().ctx().find<scn::display_fit_problems>()) {
                for (const std::string& row : sizes->rows) view_rows.push_back({ &world, row });
            }
            if (const auto* pointers = world.state().ctx().find<scn::display_input_problems>()) {
                for (const std::string& row : pointers->rows) view_rows.push_back({ &world, row });
            }
        });
        detail::publish_view_rows(m_contexts, view_rows);
    }

    context.data.construct<std::pmr::vector<rnd::render_packet_t>>(std::move(packets));
}
