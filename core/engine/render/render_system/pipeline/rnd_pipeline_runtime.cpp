#include "rnd_pipeline_runtime.h"
#include "rnd_view_rect.h"
#include <snk/common/eng_profiler.h>

#include <boost/json.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace
{
	constexpr std::string_view k_view_color = "view.color";
	constexpr std::string_view k_view_depth = "view.depth";

	// The camera field a pipeline target is bound to, with the tag the old passes used when the camera names none.
	res::tag camera_target_tag(rnd::pipeline_camera_target_slot slot, const rnd::camera_render_data_t& camera)
	{
		switch (slot) {
		case rnd::pipeline_camera_target_slot::depth_target: return rnd::resolve_depth_target(camera);
		case rnd::pipeline_camera_target_slot::tp_accum_target: return rnd::resolve_tp_accum_target(camera);
		case rnd::pipeline_camera_target_slot::tp_reveal_target: return rnd::resolve_tp_reveal_target(camera);
		}
		return rnd::resolve_depth_target(camera);
	}

	rnd::driver::load_op color_load(rnd::pass_load_op op, const rnd::camera_render_data_t& camera)
	{
		switch (op) {
		case rnd::pass_load_op::clear: return rnd::driver::load_op::clear;
		case rnd::pass_load_op::camera: return rnd::clears_color(camera.clear) ? rnd::driver::load_op::clear : rnd::driver::load_op::load;
		case rnd::pass_load_op::load: break;
		}
		return rnd::driver::load_op::load;
	}

	rnd::driver::load_op depth_load(rnd::pass_load_op op, const rnd::camera_render_data_t& camera)
	{
		switch (op) {
		case rnd::pass_load_op::clear: return rnd::driver::load_op::clear;
		case rnd::pass_load_op::camera: return rnd::clears_depth(camera.clear) ? rnd::driver::load_op::clear : rnd::driver::load_op::load;
		case rnd::pass_load_op::load: break;
		}
		return rnd::driver::load_op::load;
	}
}

namespace rnd
{
	// One view of one pass while it runs; made on the stack for each, it allocates nothing.
	class frame_view_context final : public view_context
	{
	public:
		frame_view_context(const pipeline_runtime& runtime, const compiled_pipeline_pass& pass, const render_packet_t& packet,
			render_context& context, const driver::driver_interface& drv, bool target_is_texture)
			: m_runtime(runtime), m_pass(pass), m_packet(packet), m_context(context), m_driver(drv), m_target_is_texture(target_is_texture)
			, m_area(packet.camera.viewport)
		{
		}

		const render_packet_t& packet() const override { return m_packet; }
		render_context& renderer() override { return m_context; }
		bool target_is_texture() const override { return m_target_is_texture; }
		glm::ivec4 render_area() const override { return m_area; }

		bool attachments(driver::render_pass_desc& out) override
		{
			out.debug_name = m_pass.name.c_str();
			const auto& camera = m_packet.camera;
			// The window's own colour and depth are attached as the backbuffer; a pass that clears them (as the camera does) names
			// them. Every clear is of the view's rectangle only: cameras share the backbuffer, and may share a texture.
			bool clears = false;
			driver::texture_handle sized;
			if (!m_pass.pass.targets) {
				return true;
			}
			const pass_targets_desc& targets = *m_pass.pass.targets;
			if (targets.color) {
				for (const pass_color_target_desc& color : *targets.color) {
					if (color.name == k_view_color && !m_target_is_texture) {
						out.backbuffer = true;
						if (color.load != pass_load_op::load) {
							out.colors.push_back({ .load = color_load(color.load, camera), .clear_color = color.clear_value.value_or(glm::vec4{ 0.f }) });
							clears = true;
						}
						continue;
					}
					const driver::texture_handle texture = color_texture(color.name, color.load);
					if (!texture) {
						return false;
					}
					sized = texture;
					clears = clears || color.load != pass_load_op::load;
					out.colors.push_back({ .texture = texture, .load = color_load(color.load, camera),
						.clear_color = color.clear_value.value_or(glm::vec4{ 0.f }) });
				}
			}
			if (targets.depth && targets.depth->name) {
				const pass_depth_target_desc& depth = *targets.depth;
				const pass_load_op op = depth.load.value_or(pass_load_op::load);
				if (*depth.name == k_view_depth && !m_target_is_texture) {
					out.backbuffer = true;
					if (op != pass_load_op::load) {
						driver::attachment_desc attachment{ .load = depth_load(op, camera) };
						if (depth.clear_value) attachment.clear_depth = *depth.clear_value;
						out.depth_stencil = attachment;
						clears = true;
					}
				} else if (const driver::texture_handle texture = depth_texture(*depth.name, op)) {
					sized = texture;
					clears = clears || op != pass_load_op::load;
					driver::attachment_desc attachment{ .texture = texture, .load = depth_load(op, camera) };
					if (depth.clear_value) attachment.clear_depth = *depth.clear_value;
					out.depth_stencil = attachment;
				}
			}
			if (sized && !out.backbuffer) {
				const auto& extent = m_driver.info(sized).data.extent;
				m_area = view_rect_in({ static_cast<int>(extent.width), static_cast<int>(extent.height) }, camera.viewport);
			}
			if (clears) {
				out.render_area = m_area;
			}
			return true;
		}

		driver::texture_handle input(std::uint32_t index) override
		{
			if (!m_pass.pass.inputs || index >= m_pass.pass.inputs->size()) {
				return {};
			}
			const auto* target = m_runtime.find_target((*m_pass.pass.inputs)[index].name);
			return target ? m_context.find_texture(tag_of(*target)) : driver::texture_handle{};
		}

		driver::vertex_array_interface* frame_stream() override { return nullptr; }

	private:
		res::tag tag_of(const pipeline_runtime::target& target) const
		{
			return target.camera ? camera_target_tag(*target.camera, m_packet.camera) : target.tag;
		}

		glm::ivec2 view_size() const { return { m_packet.camera.viewport.z, m_packet.camera.viewport.w }; }

		// A target the pass loads must be there already; one it clears is made at the view's size.
		driver::texture_handle color_texture(std::string_view name, pass_load_op op)
		{
			if (name == k_view_color) {
				const res::tag& tag = select_camera_target(m_packet.camera).texture;
				if (op == pass_load_op::load) {
					return m_context.find_texture(tag);
				}
				return m_context.ensure_render_target(tag, view_size(), driver::texture_header::TYPE::RGBA8,
					driver::texture_usage::color_target | driver::texture_usage::sampled);
			}
			const auto* target = m_runtime.find_target(name);
			if (!target) {
				return {};
			}
			if (op == pass_load_op::load) {
				return m_context.find_texture(tag_of(*target));
			}
			return m_context.ensure_render_target(tag_of(*target), view_size(), target->format, target->usage, target->sampling);
		}

		driver::texture_handle depth_texture(std::string_view name, pass_load_op op)
		{
			const res::tag tag = name == k_view_depth ? resolve_depth_target(m_packet.camera) : res::tag{};
			const auto* target = name == k_view_depth ? nullptr : m_runtime.find_target(name);
			if (!target && name != k_view_depth) {
				return {};
			}
			const res::tag& resolved = target ? tag_of(*target) : tag;
			if (op == pass_load_op::load) {
				return m_context.find_texture(resolved);
			}
			if (target) {
				return m_context.ensure_render_target(resolved, view_size(), target->format, target->usage, target->sampling);
			}
			return m_context.ensure_render_target(resolved, view_size(), driver::texture_header::TYPE::D32, driver::texture_usage::depth_target);
		}

		const pipeline_runtime& m_runtime;
		const compiled_pipeline_pass& m_pass;
		const render_packet_t& m_packet;
		render_context& m_context;
		const driver::driver_interface& m_driver;
		bool m_target_is_texture;
		// The view's rectangle in the targets of the pass; the camera's viewport until attachments() knows them.
		glm::ivec4 m_area;
	};
}

rnd::pipeline_runtime::pipeline_runtime(compiled_pipeline pipeline, const pipeline_pass_registry& registry)
	: m_pipeline(std::move(pipeline))
{
	m_targets.reserve(m_pipeline.targets.size());
	for (const auto& [name, desc] : m_pipeline.targets) {
		target& t = m_targets.emplace_back();
		t.name = name;
		t.camera = desc.camera;
		t.tag = res::tag(res::tag::memory, std::format("__pipeline_{}_rt", name));
		t.format = to_driver_format(desc.format);
		t.usage = is_depth_target_format(desc.format) ? driver::texture_usage::depth_target
			: driver::texture_usage::color_target | driver::texture_usage::sampled;
		t.sampling = desc.sampler.value_or(pipeline_sampler_desc{}).to_sampling();
	}

	m_passes.reserve(m_pipeline.passes.size());
	for (const compiled_pipeline_pass& pass : m_pipeline.passes) {
		pass_entry& entry = m_passes.emplace_back();
		entry.pass = &pass;
		if (pass.when && pass.when->view) {
			entry.target_is_texture = pass.when->view->target_is_texture;
		}
		// A disabled pass never runs: its type is not asked, so a missing shader or type of it fails nothing.
		if (!pass.enabled) {
			continue;
		}
		const std::string primitive = pass.pass.primitive.value_or(std::string{});
		const pipeline_pass_type* type = registry.find(primitive);
		if (!type) {
			m_problems.push_back(std::format("pass '{}': no pass type '{}'", pass.name, primitive));
			continue;
		}
		json::object params;
		pass.pass.serialize(params);
		std::vector<std::string> type_problems;
		type->validate(params, type_problems);
		for (std::string& problem : type_problems) {
			m_problems.push_back(std::format("pass '{}': {}", pass.name, problem));
		}
		entry.instance = type->create(params);
		if (!entry.instance && type_problems.empty()) {
			m_problems.push_back(std::format("pass '{}': its type '{}' made no pass", pass.name, primitive));
		}
	}
}

rnd::pipeline_runtime::~pipeline_runtime() = default;

const rnd::pipeline_runtime::target* rnd::pipeline_runtime::find_target(std::string_view name) const
{
	const auto it = std::ranges::find_if(m_targets, [&](const target& t) { return t.name == name; });
	return it == m_targets.end() ? nullptr : &*it;
}

void rnd::pipeline_runtime::execute_group(std::span<render_packet_t> group, render_context& context, driver::driver_interface& drv)
{
	PROFILE_SCOPE("Pipeline.Group");
	// The per-view array: what the passes' conditions read of each view, filled once per group.
	m_views.clear();
	for (const render_packet_t& packet : group) {
		view_state& view = m_views.emplace_back();
		view.target_is_texture = select_camera_target(packet.camera).kind == render_target_kind::texture;
		view.drawable = packet.camera.viewport.z >= 1 && packet.camera.viewport.w >= 1;
	}

	for (pass_entry& entry : m_passes) {
		if (!entry.instance) {
			continue;
		}
		for (std::size_t i = 0; i < group.size(); ++i) {
			const view_state& view = m_views[i];
			if (!view.drawable) {
				continue;
			}
			if (entry.target_is_texture && *entry.target_is_texture != view.target_is_texture) {
				continue;
			}
			frame_view_context view_context(*this, *entry.pass, group[i], context, drv, view.target_is_texture);
			entry.instance->execute(view_context, drv);
		}
	}
}
