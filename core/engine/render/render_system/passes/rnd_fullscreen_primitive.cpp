#include "rnd_pipeline_primitives.h"
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_context.h>
#include <snk/render/rnd_bindings.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include "rnd_pass_pipelines.h"
#include <snk/common/eng_profiler.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include "pipeline/rnd_number_setting.h"
#include "pipeline/rnd_pipeline_desc_adapter.h"
#include "pipeline/rnd_view_rect.h"
#include "rnd_gpu_profiler.h"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace
{
	struct screen_vertex
	{
		glm::vec3 position;
		// xy: the size in texels of the view's rectangle in the first input. Not a vec2: the layout is that of the shapes.
		glm::vec3 input_size;
		// In texels of the inputs, not 0..1: the shader reads the input at the fragment's place in the view, whatever the
		// view's offset in the output is (#1688).
		glm::vec2 texel;
	};

	// The composition slots the inputs fill in order when they name none (EPIC-85 section 4, step 1).
	constexpr std::array<std::uint32_t, 2> k_default_input_slots{ rnd::bindings::accum_slot, rnd::bindings::reveal_slot };

	// The driver keeps a layout as long as it lives, so rebuilt pipelines take the same one for the same slots.
	using input_layouts = std::map<std::pair<std::vector<std::uint32_t>, bool>, rnd::driver::bind_group_layout_handle>;

	class fullscreen_pass final : public rnd::pass_instance
	{
	public:
		fullscreen_pass(const rnd::pass_desc& desc, const res::resource_system& resources, std::shared_ptr<input_layouts> layouts)
			: m_layouts(std::move(layouts))
		{
			// An engine:// shader is res:// where the engine root is not mounted, as the pass's __parent is.
			if (desc.shader) {
				m_program = rnd::shader_config::shader_program_data::build()
					.set_vertex_shader(rnd::resolve_pass_tag(resources, desc.shader->vertex.value_or(res::tag::null)))
					.set_fragment_shader(rnd::resolve_pass_tag(resources, desc.shader->fragment.value_or(res::tag::null)));
			}
			m_encodes = desc.encodes.value_or(false);
			if (desc.inputs) {
				for (std::size_t i = 0; i < desc.inputs->size(); ++i) {
					const auto& input = (*desc.inputs)[i];
					m_slots.push_back(input.slot.value_or(i < k_default_input_slots.size() ? k_default_input_slots[i] : static_cast<std::uint32_t>(i)));
				}
			}
			for (const auto& [name, value] : desc.params) {
				const std::size_t slot = m_defines.size();
				if (slot >= rnd::k_max_pass_params) break;
				m_defines.push_back(std::format("PASS_PARAM_{} {}", name, slot));
				if (std::optional<rnd::pipeline_setting_desc> declared = rnd::setting_of(value.json)) {
					m_settings.push_back({ slot, std::move(*declared) });
				}
				// The pipeline is checked: every other param of a fullscreen pass is numbers.
				const std::array<float, 4> numbers = value.numbers().value_or(std::array<float, 4>{});
				m_params[slot] = glm::vec4{ numbers[0], numbers[1], numbers[2], numbers[3] };
			}
			if (desc.state) {
				if (desc.state->depth) m_state.depth = desc.state->depth->to_driver();
				if (desc.state->blend) {
					for (const rnd::pass_blend_desc& blend : *desc.state->blend) m_state.blend.push_back(blend.to_driver());
				}
			}
		}

		~fullscreen_pass() override
		{
			if (m_drv) m_drv->destroy_buffer(m_param_buffer);
		}

		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Fullscreen");
			PROFILE_GPU_SCOPE("Pass.Fullscreen");
			// An input that was not written this frame leaves the pass out (the composition without transparent draws).
			std::array<rnd::driver::texture_handle, 8> inputs{};
			if (m_slots.size() > inputs.size()) return;
			for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
				inputs[i] = view.input(i);
				if (!inputs[i]) return;
			}

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			ensure_quad(drv);
			drv.begin_render_pass(pass);

			rnd::render_context& context = view.renderer();
			rnd::driver::pipeline_desc state = m_state;
			rnd::driver::set_target_formats(drv, state, pass);
			state.set_layouts = context.layouts().composite();
			const rnd::driver::bind_group_layout_handle inputs_layout = layout_of_inputs(drv, context);
			state.set_layouts[rnd::driver::pass_set] = inputs_layout;
			if (!m_defines.empty()) write_params(drv);
			rnd::pass_pipelines pipelines(drv, context, state);
			drv.set_viewport(view.render_area());

			screen_vertex screen[4]{};
			screen[0].position = glm::vec3{ -1.f, -1.f, 0.f };
			screen[1].position = glm::vec3{ -1.f, 1.f, 0.f };
			screen[2].position = glm::vec3{ 1.f, 1.f, 0.f };
			screen[3].position = glm::vec3{ 1.f, -1.f, 0.f };
			const glm::vec4 input = input_rect(view, drv, inputs[0]);
			for (screen_vertex& corner : screen) {
				const glm::vec2 at = (glm::vec2{ corner.position } + 1.f) * 0.5f;
				corner.texel = glm::vec2{ input.x, input.y } + at * glm::vec2{ input.z, input.w };
				corner.input_size = glm::vec3{ input.z, input.w, 0.f };
			}
			m_vertices->set_data_ptr(screen, 4);
			const unsigned int indices[]{ 0, 1, 2, 0, 3, 2 };
			m_indices->set_data_ptr(indices, std::size(indices));

			// Once: the variant names the program, and a changed shader file rebuilds the program under the same variant.
			const bool copies = m_encodes && view.packet().linear_output;
			rnd::variant_id& variant = m_variants[copies ? 1 : 0];
			if (!variant.is_valid()) {
				rnd::shader_config config;
				config.cdata.program = m_program;
				config.cdata.defines = m_defines;
				if (copies) config.cdata.defines.emplace_back("LINEAR_OUTPUT");
				variant = context.variants().intern(config.cdata);
			}
			if (pipelines.bind(variant)) {
				rnd::driver::bind_group_desc group;
				group.layout = inputs_layout;
				if (!m_defines.empty()) {
					group.entries.push_back({ rnd::driver::binding_type::ubo, k_params_slot, m_param_buffer, 0, sizeof(m_params), {} });
				}
				for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
					group.entries.push_back({ rnd::driver::binding_type::texture, m_slots[i], {}, 0, 0, inputs[i] });
				}
				drv.set_bind_group(rnd::driver::pass_set, drv.create_bind_group(group, rnd::driver::lifetime::transient));
				drv.draw_indices(m_quad, static_cast<unsigned int>(std::size(indices)));
			}
			drv.end_render_pass();
		}

	private:
		// The view's rectangle in its first input: another input may be of another size, the shader finds its place there.
		static glm::vec4 input_rect(const rnd::view_context& view, const rnd::driver::driver_interface& drv, rnd::driver::texture_handle input)
		{
			const glm::ivec4& viewport = view.packet().camera.viewport;
			if (!input) {
				return { 0.f, 0.f, static_cast<float>(viewport.z), static_cast<float>(viewport.w) };
			}
			const auto& header = drv.info(input);
			const auto& extent = header.data.extent;
			if (header.fixed_extent) return { 0.f, 0.f, static_cast<float>(extent.width), static_cast<float>(extent.height) };
			return glm::vec4{ rnd::view_rect_in({ static_cast<int>(extent.width), static_cast<int>(extent.height) }, viewport) };
		}

		rnd::driver::bind_group_layout_handle layout_of_inputs(rnd::driver::driver_interface& drv, rnd::render_context& context)
		{
			if (m_layout) return m_layout;
			const bool has_params = !m_defines.empty();
			if (!has_params && std::ranges::equal(m_slots, k_default_input_slots)) {
				return context.layouts().composition;
			}
			rnd::driver::bind_group_layout_handle& cached = (*m_layouts)[{ m_slots, has_params }];
			if (!cached) {
				rnd::driver::bind_group_layout_desc layout;
				for (const std::uint32_t slot : m_slots) {
					layout.entries.push_back({ rnd::driver::binding_type::texture, slot, rnd::driver::shader_stage::fragment, false });
				}
				if (has_params) {
					layout.entries.push_back({ rnd::driver::binding_type::ubo, k_params_slot, rnd::driver::shader_stage::all, false });
				}
				cached = drv.create_bind_group_layout(layout);
			}
			m_layout = cached;
			return m_layout;
		}

		// The block's values: written once, and again when a setting gives another number.
		void write_params(rnd::driver::driver_interface& drv)
		{
			bool changed = false;
			for (const setting_param& param : m_settings) {
				const float now = rnd::read_number_setting(param.declared).value;
				changed = changed || m_params[param.slot].x != now;
				m_params[param.slot].x = now;
			}
			if (m_drv) {
				if (changed) drv.update_buffer(m_param_buffer, 0, std::as_bytes(std::span(m_params)));
				return;
			}
			rnd::driver::buffer_desc buffer;
			buffer.size = sizeof(m_params);
			buffer.usage = rnd::driver::buffer_usage::uniform;
			buffer.update = m_settings.empty() ? rnd::driver::buffer_update::static_data : rnd::driver::buffer_update::dynamic;
			buffer.debug_name = "PassParams";
			m_param_buffer = drv.create_buffer(buffer);
			drv.update_buffer(m_param_buffer, 0, std::as_bytes(std::span(m_params)));
			m_drv = &drv;
		}

		void ensure_quad(rnd::driver::driver_interface& drv)
		{
			if (m_quad) return;
			m_quad = drv.create_vertex_array();
			m_vertices = drv.create_buffer();
			m_vertices->reserve(4 * sizeof(screen_vertex));
			m_vertices->set_layout({
				{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "position"},
				{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "input_size"},
				{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "texture_position"}
			});
			m_quad->add_vertex_buffer(m_vertices);
			m_indices = drv.create_buffer();
			m_quad->set_index_buffer(m_indices);
		}

		// SNK_UBO(1, 0): `vec4 pass_params[16]`.
		static constexpr std::uint32_t k_params_slot = 0;

		struct setting_param
		{
			std::size_t slot = 0;
			rnd::pipeline_setting_desc declared;
		};

		std::vector<std::string> m_defines;
		std::vector<setting_param> m_settings;
		std::array<glm::vec4, rnd::k_max_pass_params> m_params{};
		rnd::driver::driver_interface* m_drv = nullptr;
		std::shared_ptr<input_layouts> m_layouts;
		rnd::driver::bind_group_layout_handle m_layout;
		rnd::driver::buffer_handle m_param_buffer;
		rnd::shader_config::shader_program_data m_program = rnd::shader_config::shader_program_data::build();
		bool m_encodes = false;
		// The second: into a view that takes linear light (render_packet_t::linear_output).
		std::array<rnd::variant_id, 2> m_variants;
		std::vector<std::uint32_t> m_slots;
		rnd::driver::pipeline_desc m_state;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_quad;
		std::shared_ptr<rnd::driver::buffer_interface> m_vertices;
		std::shared_ptr<rnd::driver::buffer_interface> m_indices;
	};

	class fullscreen_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		fullscreen_pass_type(desc::desc_system& descs, const res::resource_system& resources) : m_descs(descs), m_resources(resources) {}

		std::string_view name() const override { return "fullscreen"; }
		std::string_view params_schema() const override { return {}; }

		void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
		{
			const rnd::pass_desc desc = read(pass);
			if (!desc.shader || !desc.shader->vertex || !desc.shader->fragment) {
				problems.push_back("a fullscreen pass names its own vertex and fragment shader");
			} else {
				rnd::check_shader_files(m_resources, rnd::shader_config::shader_program_data::build()
					.set_vertex_shader(rnd::resolve_pass_tag(m_resources, *desc.shader->vertex))
					.set_fragment_shader(rnd::resolve_pass_tag(m_resources, *desc.shader->fragment)), "its program", problems);
			}
			if (desc.inputs && desc.inputs->size() > 8) {
				problems.push_back("a fullscreen pass samples at most 8 inputs");
			}
		}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object& pass) const override
		{
			return std::make_unique<fullscreen_pass>(read(pass), m_resources, m_layouts);
		}

	private:
		rnd::pass_desc read(const boost::json::object& pass) const
		{
			rnd::pass_desc desc;
			desc.deserialize(m_descs, pass);
			return desc;
		}

		desc::desc_system& m_descs;
		const res::resource_system& m_resources;
		std::shared_ptr<input_layouts> m_layouts = std::make_shared<input_layouts>();
	};
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_fullscreen_pass_type(desc::desc_system& descs, const res::resource_system& resources)
{
	return std::make_shared<fullscreen_pass_type>(descs, resources);
}
