#include "rnd_pipeline_primitives.h"
#include <snk/render/rnd_pass_desc.h>
#include "pipeline/rnd_pipeline_desc_adapter.h"
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include "rnd_frame_stream_buffer.h"
#include "rnd_pass_pipelines.h"
#include <snk/common/eng_profiler.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include "rnd_gpu_profiler.h"

#include <boost/json.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <utility>

namespace
{
	struct sky_vertex
	{
		glm::vec3 position;
		glm::vec3 normal;
		glm::vec2 uv;
	};

	const sky_vertex k_cube_vertices[8] = {
		{{-1.f, -1.f, -1.f}, {0.f, 0.f, 0.f}, {0.f, 0.f}},
		{{-1.f,  1.f, -1.f}, {0.f, 0.f, 0.f}, {0.f, 1.f}},
		{{ 1.f,  1.f, -1.f}, {0.f, 0.f, 0.f}, {1.f, 1.f}},
		{{ 1.f, -1.f, -1.f}, {0.f, 0.f, 0.f}, {1.f, 0.f}},
		{{-1.f, -1.f,  1.f}, {0.f, 0.f, 0.f}, {0.f, 0.f}},
		{{ 1.f, -1.f,  1.f}, {0.f, 0.f, 0.f}, {1.f, 0.f}},
		{{ 1.f,  1.f,  1.f}, {0.f, 0.f, 0.f}, {1.f, 1.f}},
		{{-1.f,  1.f,  1.f}, {0.f, 0.f, 0.f}, {0.f, 1.f}}
	};

	const unsigned int k_cube_indices[36] = {
		0, 1, 3,  3, 1, 2,
		4, 5, 7,  7, 5, 6,
		0, 4, 1,  1, 4, 7,
		2, 6, 3,  3, 6, 5,
		1, 7, 2,  2, 7, 6,
		0, 3, 4,  4, 3, 5
	};

	rnd::global_params view_params(const rnd::camera_render_data_t& camera)
	{
		rnd::global_params params;
		params.view = camera.view_matrix;
		params.projection = camera.projection_matrix;
		params.view_position = glm::vec4(camera.view_position, 1.0f);
		params.time = camera.time;
		return params;
	}

	// The matrix takes a position relative to `eye`: far from the origin the world's own has too few bits left for it.
	rnd::shadow_params receiver_params(const rnd::shadow_view_t& shadow, std::uint32_t side, const glm::vec3& eye)
	{
		rnd::shadow_params params;
		params.matrix = glm::mat4(glm::dmat4(shadow.projection_on(side)) * glm::dmat4(shadow.view)
			* glm::translate(glm::dmat4(1.0), glm::dvec3(eye)));
		// The projection is orthographic: a world unit along the light is half of -[2][2] of the depth range.
		const float depth_bias = shadow.bias * -0.5f * shadow.projection[2][2];
		params.values = { static_cast<float>(side), depth_bias, static_cast<float>(shadow.light), 1.0f };
		return params;
	}

	rnd::global_params light_params(const rnd::shadow_view_t& shadow, const rnd::camera_render_data_t& camera, int side)
	{
		rnd::global_params params = view_params(camera);
		params.view = shadow.view;
		params.projection = shadow.projection_on(static_cast<std::uint32_t>(side));
		return params;
	}

	bool turns_inside_out(const glm::mat4& matrix) { return glm::determinant(glm::mat3{ matrix }) < 0.f; }

	// Whether the matrices of the draw turn its triangles inside out. The shader takes those of the bones in place of its own;
	// the first one speaks for the whole skeleton.
	bool is_mirrored(const rnd::render_packet_t& packet, const rnd::draw_call_t& draw)
	{
		const bool skinned = draw.skin.is_valid() && draw.bone_count > 0 && draw.bone_offset < packet.bones.matrices.size();
		return turns_inside_out(skinned ? packet.bones.matrices[draw.bone_offset] : draw.transform);
	}

	class draw_pass final : public rnd::pass_instance
	{
	public:
		// `mode`: the index of the pass's `shader_pass` in `instances`; none draws with the materials' own variants.
		draw_pass(const rnd::pass_desc& desc, rnd::material_instance_cache& instances,
			rnd::material_texture_binder bind_with_texture, const rnd::frame_stream_buffer& stream, std::optional<std::uint32_t> mode,
			std::optional<rnd::shader_config::shader_program_data> override_program)
			: m_instances(instances), m_bind_with_texture(std::move(bind_with_texture)), m_stream(stream), m_mode(mode)
			, m_override(std::move(override_program))
		{
			if (desc.filter) {
				m_queue = desc.filter->queue.value_or(m_queue);
				m_sort = desc.filter->sort.value_or(m_sort);
				if (desc.filter->layers) m_layers = rnd::layer_mask_of(*desc.filter->layers).value_or(m_layers);
			}
			m_skip_empty = desc.when_empty.value_or(rnd::pass_when_empty::run) == rnd::pass_when_empty::skip;
			m_reads_shadow = desc.inputs && !desc.inputs->empty();
			if (desc.state) {
				if (desc.state->depth) m_state.depth = desc.state->depth->to_driver();
				if (desc.state->blend) {
					for (const rnd::pass_blend_desc& blend : *desc.state->blend) m_state.blend.push_back(blend.to_driver());
				}
				if (desc.state->cull) m_state.cull = rnd::to_driver_cull_state(*desc.state->cull);
				m_polygon = desc.state->polygon.value_or(rnd::pass_polygon_mode::fill);
			}
		}

		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Draw");
			PROFILE_GPU_SCOPE("Pass.Draw");
			const rnd::render_packet_t& packet = view.packet();
			rnd::render_context& context = view.renderer();
			// Also when the pass is left out. Those that write no colour read them too: the alpha they test is the lit one.
			const bool casts = m_queue == rnd::pass_filter_queue::shadow;
			// Without a light that casts the pass does not run at all; with one it clears its map also when nothing casts.
			if (casts && !packet.shadow) return;
			rnd::lights_params lights;
			if (m_queue != rnd::pass_filter_queue::sky) {
				lights = packet.lights.to_gpu_params(packet.linear_color);
				context.write_lights(lights);
			}
			if (m_queue == rnd::pass_filter_queue::sky) {
				if (!packet.skybox_material.has_value()) return;
			} else if (m_skip_empty && !any_wanted(opaque_draws(packet)) && !any_wanted(transparent_draws(packet))) {
				return;
			}

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			drv.begin_render_pass(pass);

			rnd::driver::pipeline_desc state = m_state;
			state.polygon = m_polygon == rnd::pass_polygon_mode::camera ? rnd::scene_polygon(packet.camera)
				: m_polygon == rnd::pass_polygon_mode::line ? rnd::driver::polygon_mode::LINE : rnd::driver::polygon_mode::FILL;
			rnd::driver::set_target_formats(drv, state, pass);
			// The rects of clipped draws are pixels of the view: a target of its own size has none of them.
			const auto fixed = [&drv](const rnd::driver::attachment_desc& attachment) {
				return attachment.texture && drv.info(attachment.texture).fixed_extent;
			};
			const bool whole_target = std::ranges::any_of(pass.colors, fixed) || (pass.depth_stencil && fixed(*pass.depth_stencil));
			const bool clips = m_queue != rnd::pass_filter_queue::sky && !casts && !whole_target
				&& std::ranges::any_of(packet.per_draw, [](const rnd::per_draw_params& own) { return own.clipped != 0; });
			state.scissor_test = clips;
			const bool mirrors = m_queue != rnd::pass_filter_queue::sky && !casts && packet.lights.sky_mirror;
			state.set_layouts = m_queue == rnd::pass_filter_queue::sky ? context.layouts().skybox()
				: mirrors ? context.layouts().scene_with_sky() : context.layouts().scene();
			rnd::pass_pipelines pipelines(drv, context, state);

			context.write_view(casts ? light_params(*packet.shadow, packet.camera, view.render_area().z) : view_params(packet.camera));
			if (m_reads_shadow && !casts && packet.shadow) {
				// A draw pass may name a colour target as its input, to run after its writer: only a depth that compares is a map.
				if (const rnd::driver::texture_handle map = view.input(0); map && drv.info(map).depth_compare) {
					context.write_shadow(receiver_params(*packet.shadow, drv.info(map).data.extent.width, packet.camera.view_position), map);
				}
			}
			context.bind_frame();
			if (mirrors) {
				bind_sky(packet.lights.sky_mirror, packet.linear_color, context, drv);
				lights.sky[0].w = packet.lights.sky_reflection;
				context.write_lights(lights);
			}
			drv.set_viewport(view.render_area());

			if (m_queue == rnd::pass_filter_queue::sky) {
				draw_sky(packet, context, drv, pipelines);
			} else {
				draw_queue(view, drv, pipelines, clips);
			}
			drv.end_render_pass();
			if (mirrors) {
				// The passes after this one, a module's too, may bind no mirror.
				lights.sky[0].w = 0.f;
				context.write_lights(lights);
			}
		}

	private:
		// Where the object of the i-th draw of opaque_draws() lies in the frame's ring.
		std::uint32_t opaque_object(const rnd::render_packet_t& packet, std::size_t i) const
		{
			return m_queue == rnd::pass_filter_queue::shadow ? packet.shadow_object(i) : packet.opaque_object(i);
		}

		std::span<const rnd::draw_call_t> opaque_draws(const rnd::render_packet_t& packet) const
		{
			if (m_queue == rnd::pass_filter_queue::shadow) return packet.shadow_draws;
			const bool wanted = m_queue == rnd::pass_filter_queue::opaque || m_queue == rnd::pass_filter_queue::all;
			return wanted ? std::span<const rnd::draw_call_t>(packet.opaque_draws) : std::span<const rnd::draw_call_t>{};
		}

		// Where the object of the i-th draw of transparent_draws() lies.
		std::uint32_t transparent_object(const rnd::render_packet_t& packet, std::size_t i) const
		{
			return m_queue == rnd::pass_filter_queue::additive ? packet.additive_object(i) : packet.transparent_object(i);
		}

		std::span<const rnd::draw_call_t> transparent_draws(const rnd::render_packet_t& packet) const
		{
			if (m_queue == rnd::pass_filter_queue::additive) return packet.additive_draws;
			const bool wanted = m_queue == rnd::pass_filter_queue::transparent || m_queue == rnd::pass_filter_queue::all;
			return wanted ? std::span<const rnd::draw_call_t>(packet.transparent_draws) : std::span<const rnd::draw_call_t>{};
		}

		// "all" filters nothing, an entity on no layer included.
		bool wanted(const rnd::draw_call_t& draw) const { return m_layers == rnd::k_all_layers || (draw.layers & m_layers) != 0; }
		bool any_wanted(std::span<const rnd::draw_call_t> draws) const
		{
			return m_layers == rnd::k_all_layers ? !draws.empty()
				: std::ranges::any_of(draws, [this](const rnd::draw_call_t& draw) { return wanted(draw); });
		}

		// The part of `area`, the view's rectangle in the target, a draw may touch; none for a draw that may touch nothing.
		static std::optional<glm::ivec4> scissor_of(const rnd::per_draw_params* own, const glm::ivec4& area, const glm::ivec4& viewport)
		{
			if (!own || own->clipped == 0) return area;
			// 64 bits: a rect may be "no limit" on a side.
			const glm::i64vec2 from = glm::i64vec2{ own->clip_rect } - glm::i64vec2{ viewport } + glm::i64vec2{ area };
			const glm::i64vec2 low = glm::max(from, glm::i64vec2{ area });
			const glm::i64vec2 high = glm::min(from + glm::i64vec2{ own->clip_rect.z, own->clip_rect.w },
				glm::i64vec2{ area } + glm::i64vec2{ area.z, area.w });
			if (high.x <= low.x || high.y <= low.y) return std::nullopt;
			return glm::ivec4{ glm::ivec2{ low }, glm::ivec2{ high - low } };
		}

		// `clips`: the pipelines of the pass test the scissor, so every draw sets one.
		void draw_queue(rnd::view_context& view, rnd::driver::driver_interface& drv, rnd::pass_pipelines& pipelines, bool clips)
		{
			const rnd::render_packet_t& packet = view.packet();
			rnd::render_context& context = view.renderer();
			const auto opaque = opaque_draws(packet);
			const auto transparent = transparent_draws(packet);
			const auto variant_of = [&](rnd::material_instance_id id, bool opaque) {
				if (m_mode) return m_instances.pass_mode_variant(id, *m_mode, opaque);
				const rnd::compiled_material& material = context.material(id);
				const rnd::variant_id own = opaque ? material.opaque : material.base;
				return m_override && own.is_valid() ? context.variants().with_program(own, *m_override) : own;
			};
			const bool sided = pipelines.culls_one_side();
			const bool view_mirrors = sided && turns_inside_out(m_queue == rnd::pass_filter_queue::shadow ? packet.shadow->view : packet.camera.view_matrix);
			std::optional<glm::ivec4> scissor_set;
			const auto draw = [&](const rnd::draw_call_t& dc, std::uint32_t object, bool opaque) {
				if (!wanted(dc)) return;
				const rnd::per_draw_params* own = packet.per_draw_of(dc);
				const auto scissor = clips ? scissor_of(own, view.render_area(), packet.camera.viewport) : std::nullopt;
				if (clips && !scissor) return;
				const bool from_stream = dc.geometry == rnd::frame_stream_geometry;
				auto* va = from_stream ? view.frame_stream() : context.geometry(packet.geometry_of(dc));
				if (!va) return;
				const bool fits = from_stream ? m_stream.fits(dc.indices_count, dc.vx_begin, dc.ind_begin)
					: context.draw_fits(packet.geometry_of(dc), dc.indices_count, dc.vx_begin, dc.ind_begin);
				if (!fits) return;
				// The engine's program of a mode reads the vertex of a scene mesh, not the stream's.
				if (from_stream && m_mode && !m_instances.declares_pass_mode(dc.material, *m_mode)) {
					m_instances.report_stream_left_out(dc.material, *m_mode);
					return;
				}
				// An override reads the vertex of a scene mesh too.
				if (from_stream && m_override) return;
				// The variant comes from the instance, not from the draw: the instance may have been compiled again after the draw was made.
				const rnd::variant_id variant = variant_of(dc.material, opaque);
				if (m_mode && !variant.is_valid()) {
					m_instances.report_left_out(dc.material, *m_mode);
					return;
				}
				const bool mirrored = sided && is_mirrored(packet, dc) != view_mirrors;
				if (!(mirrored ? pipelines.bind_mirrored(variant) : pipelines.bind(variant))) return;
				if (scissor && scissor != scissor_set) {
					drv.set_scissor(*scissor);
					scissor_set = scissor;
				}
				if (own && own->texture.is_valid()) {
					m_bind_with_texture(context.material(dc.material), own->texture);
				} else {
					rnd::configure_pass(context, dc.material);
				}
				context.bind_object(object, packet.skin_of(dc));
				drv.draw_indices(va, dc.indices_count, dc.vx_begin, dc.ind_begin);
			};
			if (m_sort != rnd::pass_sort_mode::state) {
				draw_sorted(packet, opaque, transparent, draw);
				return;
			}
			for (std::size_t i = 0; i < opaque.size(); ++i) draw(opaque[i], opaque_object(packet, i), true);
			for (std::size_t i = 0; i < transparent.size(); ++i) draw(transparent[i], transparent_object(packet, i), false);
		}

		std::uint32_t order_of(const rnd::draw_call_t& draw) const
		{
			switch (m_sort) {
			case rnd::pass_sort_mode::front_to_back: return rnd::depth_of_sort_key(draw.sort_key);
			case rnd::pass_sort_mode::back_to_front: return ~rnd::depth_of_sort_key(draw.sort_key);
			case rnd::pass_sort_mode::hierarchy: return draw.hierarchy_order;
			case rnd::pass_sort_mode::state: break;
			}
			return 0;
		}

		// Both queues as one list, by order_of. Draws of one order keep the packet's, the opaque ones first. std::sort and the
		// object as the tie-break: std::stable_sort takes the heap.
		template<class Draw>
		void draw_sorted(const rnd::render_packet_t& packet, std::span<const rnd::draw_call_t> opaque,
			std::span<const rnd::draw_call_t> transparent, const Draw& draw) const
		{
			struct queued
			{
				std::uint32_t order;
				std::uint32_t object;
				const rnd::draw_call_t* draw;
				bool opaque;
			};
			std::pmr::vector<queued> draws(ds::frame_allocator());
			draws.reserve(opaque.size() + transparent.size());
			for (std::size_t i = 0; i < opaque.size(); ++i) {
				draws.push_back({ order_of(opaque[i]), opaque_object(packet, i), &opaque[i], true });
			}
			for (std::size_t i = 0; i < transparent.size(); ++i) {
				draws.push_back({ order_of(transparent[i]), transparent_object(packet, i), &transparent[i], false });
			}
			std::ranges::sort(draws, [](const queued& a, const queued& b) {
				return a.order != b.order ? a.order < b.order : a.object < b.object;
			});
			for (const queued& next : draws) draw(*next.draw, next.object, next.opaque);
		}

		static void bind_sky(rnd::driver::texture_handle cubemap, bool decodes, rnd::render_context& context, rnd::driver::driver_interface& drv)
		{
			rnd::driver::bind_group_desc inputs;
			inputs.layout = context.layouts().sky;
			inputs.entries.push_back({ rnd::driver::binding_type::texture, rnd::bindings::sky_slot, {}, 0, 0, cubemap, decodes });
			drv.set_bind_group(rnd::driver::pass_set, drv.create_bind_group(inputs, rnd::driver::lifetime::transient));
		}

		// The sky contract (EPIC-85 section 4): the packet's sky material on the cube, its cubemap (the material's first
		// sampler) in the pass set; no draw while the cubemap is still loading.
		void draw_sky(const rnd::render_packet_t& packet, rnd::render_context& context, rnd::driver::driver_interface& drv,
			rnd::pass_pipelines& pipelines)
		{
			if (!m_cube) {
				m_cube = drv.create_vertex_array();
				m_cube_vertices = drv.create_buffer();
				m_cube_vertices->reserve(sizeof(k_cube_vertices));
				m_cube_vertices->set_layout({
					{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "position"},
					{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "normal"},
					{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "texture_position"}
				});
				m_cube->add_vertex_buffer(m_cube_vertices);
				m_cube_indices = drv.create_buffer();
				m_cube->set_index_buffer(m_cube_indices);
			}
			m_cube_vertices->set_data_ptr(k_cube_vertices, 8);
			m_cube_indices->set_data_ptr(k_cube_indices, 36);

			const rnd::compiled_material& material = context.material(packet.skybox_material->material);
			const rnd::driver::texture_handle cubemap = material.runtime.samplers.empty() ? rnd::driver::texture_handle{}
				: context.texture(material.runtime.samplers[0]);
			// The cube stands around the eye: only the view may mirror it.
			const bool mirrored = turns_inside_out(packet.camera.view_matrix);
			if (cubemap && (mirrored ? pipelines.bind_mirrored(material.base) : pipelines.bind(material.base))) {
				bind_sky(cubemap, packet.linear_color && (material.color_slots & 1u) != 0, context, drv);
				drv.draw_indices(m_cube, 36);
			}
		}

		rnd::pass_filter_queue m_queue = rnd::pass_filter_queue::opaque;
		bool m_skip_empty = false;
		bool m_reads_shadow = false;
		rnd::pass_sort_mode m_sort = rnd::pass_sort_mode::state;
		std::uint32_t m_layers = rnd::k_all_layers;
		rnd::pass_polygon_mode m_polygon = rnd::pass_polygon_mode::fill;
		rnd::driver::pipeline_desc m_state;
		rnd::material_instance_cache& m_instances;
		rnd::material_texture_binder m_bind_with_texture;
		const rnd::frame_stream_buffer& m_stream;
		std::optional<std::uint32_t> m_mode;
		std::optional<rnd::shader_config::shader_program_data> m_override;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_cube;
		std::shared_ptr<rnd::driver::buffer_interface> m_cube_vertices;
		std::shared_ptr<rnd::driver::buffer_interface> m_cube_indices;
	};

	class draw_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		draw_pass_type(desc::desc_system& descs, res::resource_system& resources, const rnd::shader_pass_fallbacks& fallbacks,
			rnd::material_instance_cache& instances, rnd::material_texture_binder bind_with_texture,
			const rnd::frame_stream_buffer& stream)
			: m_descs(descs), m_resources(resources), m_fallbacks(fallbacks), m_instances(instances),
			  m_bind_with_texture(std::move(bind_with_texture)), m_stream(stream)
		{
		}

		std::string_view name() const override { return "draw"; }
		std::string_view params_schema() const override { return {}; }

		void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
		{
			const rnd::pass_desc desc = read(pass);
			if (desc.inputs && desc.inputs->size() > 1) {
				problems.push_back("a draw pass reads one input, the shadow map");
			}
			if (desc.shader && desc.shader->shader_override) {
				const auto shader = override_of(desc);
				if (!shader.is_ready() || shader.has_error()) {
					problems.push_back(std::format("'shader_override' '{}' does not load: {}", desc.shader->shader_override->view(),
						shader.error_text()));
				}
				if (desc.shader->source.value_or(rnd::pass_shader_source::material) != rnd::pass_shader_source::material) {
					problems.push_back("a pass with 'shader_override' has no 'source' of its own");
				}
				if (desc.filter && desc.filter->queue == rnd::pass_filter_queue::sky) {
					problems.push_back("the sky has its own contract: no 'shader_override'");
				}
			}
			if (const auto mode = shader_pass_of(desc)) {
				// A mode without an engine program is fine: the shaders declare it, and a material whose shader does not is reported.
				if (const auto it = m_fallbacks.find(*mode); it != m_fallbacks.end()) {
					rnd::check_shader_files(m_resources, it->second, std::format("the engine program of mode '{}'", *mode), problems);
				}
			}
		}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object& pass) const override
		{
			const rnd::pass_desc desc = read(pass);
			std::optional<std::uint32_t> mode;
			if (const auto name = shader_pass_of(desc)) {
				mode = m_instances.pass_mode_index(*name);
				if (!mode) return nullptr;
			}
			std::optional<rnd::shader_config::shader_program_data> program;
			if (desc.shader && desc.shader->shader_override) {
				const auto shader = override_of(desc);
				if (!shader.is_ready() || shader.has_error()) return nullptr;
				program = shader->config().cdata.program;
			}
			return std::make_unique<draw_pass>(desc, m_instances, m_bind_with_texture, m_stream, mode, std::move(program));
		}

	private:
		rnd::pass_desc read(const boost::json::object& pass) const
		{
			rnd::pass_desc desc;
			desc.deserialize(m_descs, pass);
			return desc;
		}

		res::res_handle<rnd::shader_desc> override_of(const rnd::pass_desc& desc) const
		{
			return m_resources.require_sync<rnd::shader_desc>(rnd::resolve_pass_tag(m_resources, *desc.shader->shader_override));
		}

		static std::optional<std::string> shader_pass_of(const rnd::pass_desc& desc)
		{
			if (!desc.shader || desc.shader->source.value_or(rnd::pass_shader_source::material) != rnd::pass_shader_source::shader_pass) {
				return std::nullopt;
			}
			return desc.shader->shader_pass.value_or(std::string{});
		}

		desc::desc_system& m_descs;
		res::resource_system& m_resources;
		const rnd::shader_pass_fallbacks& m_fallbacks;
		rnd::material_instance_cache& m_instances;
		rnd::material_texture_binder m_bind_with_texture;
		const rnd::frame_stream_buffer& m_stream;
	};
}

void rnd::check_shader_files(const res::resource_system& resources, const shader_config::shader_program_data& program,
	std::string_view what, std::vector<std::string>& problems)
{
	for (const res::tag& file : { program.get_vertex_shader(), program.get_fragment_shader() }) {
		// Resolved as a load resolves it (require_sync), so an aliased path is not reported missing.
		if (file != res::tag::null && !resources.exists(resources.resolve_alias(file))) {
			problems.push_back(std::format("{}: the shader file '{}' is not there", what, file.view()));
		}
	}
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_draw_pass_type(desc::desc_system& descs, res::resource_system& resources,
	const shader_pass_fallbacks& fallbacks, material_instance_cache& instances,
	material_texture_binder bind_with_texture, const frame_stream_buffer& stream)
{
	return std::make_shared<draw_pass_type>(descs, resources, fallbacks, instances, std::move(bind_with_texture), stream);
}
