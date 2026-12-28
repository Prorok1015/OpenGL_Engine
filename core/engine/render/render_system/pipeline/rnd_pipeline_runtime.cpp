#include "rnd_pipeline_runtime.h"
#include "rnd_frame_stream_buffer.h"
#include "rnd_overlay_texture.h"
#include "rnd_pass_times.h"
#include "rnd_view_rect.h"
#include <snk/render/rnd_color_space.h>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_operation.h>

#include <boost/json.hpp>

#include <algorithm>
#include <exception>
#include <format>
#include <utility>

namespace
{
	constexpr std::string_view k_view_color = "view.color";
	constexpr std::string_view k_view_depth = "view.depth";

	// The target the camera names itself for a pipeline target bound to one of its fields; null when it names none, and the
	// pipeline's comes from the pool. Points into `camera`.
	const res::tag* own_target_of(const std::optional<rnd::pipeline_camera_target_slot>& slot, const rnd::camera_render_data_t& camera)
	{
		if (!slot) {
			return nullptr;
		}
		const res::tag* own = nullptr;
		switch (*slot) {
		case rnd::pipeline_camera_target_slot::depth_target: own = &camera.depth_target; break;
		case rnd::pipeline_camera_target_slot::tp_accum_target: own = &camera.tp_accum_target; break;
		case rnd::pipeline_camera_target_slot::tp_reveal_target: own = &camera.tp_reveal_target; break;
		}
		return own && own->is_valid() ? own : nullptr;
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
			render_context& context, const driver::driver_interface& drv, target_pool& pool, std::span<pipeline_runtime::view_target> targets,
			bool target_is_texture, glm::ivec2 target_size, bool linear)
			: m_runtime(runtime), m_pass(pass), m_packet(packet), m_context(context), m_driver(drv), m_pool(pool), m_targets(targets)
			, m_target_is_texture(target_is_texture)
			, m_linear(linear)
			, m_target_size(target_size)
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
					const auto load = holds_nothing(color.name, color.load) ? driver::load_op::clear : color_load(color.load, camera);
					const glm::vec4 clear = color.clear_value.value_or(glm::vec4{ 0.f });
					out.colors.push_back({ .texture = texture, .load = load, .clear_color = m_linear ? linear_of(clear) : clear });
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
					const auto load = holds_nothing(*depth.name, op) ? driver::load_op::clear : depth_load(op, camera);
					driver::attachment_desc attachment{ .texture = texture, .load = load };
					if (depth.clear_value) attachment.clear_depth = *depth.clear_value;
					out.depth_stencil = attachment;
				} else if (op != pass_load_op::load) {
					// Not made: the pass writes nothing, and no later one may take the target for written.
					return false;
				}
			}
			if (sized && !out.backbuffer) {
				const auto& extent = m_driver.info(sized).data.extent;
				const glm::ivec2 size{ static_cast<int>(extent.width), static_cast<int>(extent.height) };
				// A target of its own size is drawn whole, no other view has a part of it.
				m_area = draws_own_size(targets) ? glm::ivec4{ 0, 0, size } : view_rect_in(size, camera.viewport);
			}
			if (clears) {
				out.render_area = m_area;
			}
			if (targets.color) {
				for (const pass_color_target_desc& color : *targets.color) {
					set_written(color.name, color.load);
					m_drew_output = m_drew_output || color.name == k_view_color;
				}
			}
			if (targets.depth && targets.depth->name) {
				set_written(*targets.depth->name, targets.depth->load.value_or(pass_load_op::load));
			}
			return true;
		}

		driver::texture_handle input(std::uint32_t index) override
		{
			if (!m_pass.pass.inputs || index >= m_pass.pass.inputs->size()) {
				return {};
			}
			const auto* target = m_runtime.find_target((*m_pass.pass.inputs)[index].name);
			return target ? target_texture(*target, pass_load_op::load) : driver::texture_handle{};
		}

		// Whether the pass began with the camera's colour target attached.
		bool drew_output() const { return m_drew_output; }

		driver::vertex_array_interface* frame_stream() override { return m_runtime.m_stream.vertex_array(); }

	private:
		using view_target = pipeline_runtime::view_target;

		bool draws_own_size(const pass_targets_desc& targets) const
		{
			const auto own = [this](std::string_view name) {
				const auto* target = named_target(name);
				return target && target->has_own_size();
			};
			return (targets.depth && targets.depth->name && own(*targets.depth->name))
				|| (targets.color && std::ranges::any_of(*targets.color, own, &pass_color_target_desc::name));
		}

		glm::ivec2 size_of(const pipeline_runtime::target& target) const
		{
			if (target.side > 0) return glm::ivec2{ target.side };
			const glm::ivec4& viewport = m_packet.camera.viewport;
			if (target.height > 0) return fixed_height_extent({ viewport.z, viewport.w }, target.height);
			if (target.scale <= 0.f) return m_target_size;
			const glm::vec2 whole{ target.of ? size_of(m_runtime.m_targets[*target.of]) : glm::ivec2{ viewport.z, viewport.w } };
			// 0.1 of 300 is a little more than 30 in floats, and no 31.
			constexpr float rounding = 1e-3f;
			return glm::max(glm::ivec2{ glm::ceil(whole * target.scale - rounding) }, glm::ivec2{ 1 });
		}

		view_target& state_of(const pipeline_runtime::target& target) const
		{
			return m_targets[static_cast<std::size_t>(&target - m_runtime.m_targets.data())];
		}

		// Where the view's picture goes: the camera's colour target, null for the window.
		const res::tag& output() const { return m_target_is_texture ? m_packet.camera.color_targets[0] : res::tag::null; }

		// The texture of a pipeline target in this view. One that is loaded must have been written by an earlier pass of the
		// view: what another view left there is not this one's.
		driver::texture_handle target_texture(const pipeline_runtime::target& target, pass_load_op op)
		{
			view_target& state = state_of(target);
			if (op == pass_load_op::load && !state.written) {
				return {};
			}
			if (const res::tag* own = own_target_of(target.camera, m_packet.camera)) {
				return op == pass_load_op::load ? m_context.find_texture(*own)
					: m_context.ensure_render_target(*own, size_of(target), target.format, target.usage, target.sampling);
			}
			if (state.pooled == target_pool::none) {
				state.pooled = m_pool.take({ .name = target.name, .format = target.format, .usage = target.usage, .size = size_of(target),
					.sampling = target.sampling, .output = &output(), .rect = m_packet.camera.viewport });
			}
			return state.pooled == target_pool::none ? driver::texture_handle{} : m_pool.texture(state.pooled);
		}

		// Whether a target of the pool that the pass is about to write first in this view holds nothing defined. A camera that
		// clears nothing (camera_clear::none) keeps what a view of the same rectangle of the same output drew before it in this
		// frame: they are layers of one picture. Without such a view the target is cleared: a depth of another picture or of an
		// older frame is not this view's.
		bool holds_nothing(std::string_view name, pass_load_op op) const
		{
			const auto* target = op == pass_load_op::load ? nullptr : named_target(name);
			if (!target) {
				return false;
			}
			const view_target& state = state_of(*target);
			return !state.written && state.pooled != target_pool::none && !m_pool.holds_layer_of(state.pooled, output(), m_packet.camera.viewport);
		}

		void set_written(std::string_view name, pass_load_op op)
		{
			// The window's own depth is no target of the pipeline.
			if (name == k_view_depth && !m_target_is_texture) {
				return;
			}
			if (const auto* target = named_target(name); target && op != pass_load_op::load) {
				view_target& state = state_of(*target);
				state.written = true;
				if (state.pooled != target_pool::none) {
					m_pool.set_written(state.pooled, output(), m_packet.camera.viewport);
				}
			}
		}

		// `view.depth` of a view that draws into a texture is the pipeline's target for the camera's depth.
		const pipeline_runtime::target* named_target(std::string_view name) const
		{
			if (name == k_view_depth) {
				const auto found = std::ranges::find(m_runtime.m_targets, std::optional{ pipeline_camera_target_slot::depth_target }, &pipeline_runtime::target::camera);
				return found == m_runtime.m_targets.end() ? nullptr : &*found;
			}
			return m_runtime.find_target(name);
		}

		driver::texture_handle color_texture(std::string_view name, pass_load_op op)
		{
			if (name == k_view_color) {
				const res::tag& tag = m_packet.camera.color_targets[0];
				if (op == pass_load_op::load) {
					return m_context.find_texture(tag);
				}
				return m_context.ensure_render_target(tag, m_target_size,
					m_packet.linear_output ? driver::texture_header::TYPE::RGBA16F : driver::texture_header::TYPE::RGBA8,
					driver::texture_usage::color_target | driver::texture_usage::sampled);
			}
			const auto* target = m_runtime.find_target(name);
			return target ? target_texture(*target, op) : driver::texture_handle{};
		}

		driver::texture_handle depth_texture(std::string_view name, pass_load_op op)
		{
			const auto* target = named_target(name);
			return target ? target_texture(*target, op) : driver::texture_handle{};
		}

		const pipeline_runtime& m_runtime;
		const compiled_pipeline_pass& m_pass;
		const render_packet_t& m_packet;
		render_context& m_context;
		const driver::driver_interface& m_driver;
		target_pool& m_pool;
		std::span<pipeline_runtime::view_target> m_targets;
		bool m_target_is_texture;
		// The clear colours of the pass are decoded.
		bool m_linear;
		bool m_drew_output = false;
		// Of the targets made for the view: all attachments of a pass are of one size, that of the view's output.
		glm::ivec2 m_target_size;
		// The view's rectangle in the targets of the pass; the camera's viewport until attachments() knows them.
		glm::ivec4 m_area;
	};
}

rnd::pipeline_runtime::pipeline_runtime(compiled_pipeline pipeline, const pipeline_pass_registry& registry,
	const frame_stream_buffer& stream)
	: m_pipeline(std::move(pipeline)), m_stream(stream)
{
	m_targets.reserve(m_pipeline.targets.size());
	for (const auto& [name, desc] : m_pipeline.targets) {
		target& t = m_targets.emplace_back();
		t.name = name;
		t.camera = desc.camera;
		t.format = to_driver_format(desc.format);
		const bool read = desc.sampler.has_value() || std::ranges::any_of(m_pipeline.passes, [&name](const compiled_pipeline_pass& pass) {
			return pass.pass.inputs && std::ranges::find(*pass.pass.inputs, name, &pass_input_desc::name) != pass.pass.inputs->end();
		});
		t.usage = !is_depth_target_format(desc.format) ? driver::texture_usage::color_target | driver::texture_usage::sampled
			: read ? driver::texture_usage::depth_target | driver::texture_usage::sampled : driver::texture_usage::depth_target;
		t.sampling = desc.sampler.value_or(pipeline_sampler_desc{}).to_sampling();
		t.side = desc.size == pipeline_target_size_mode::fixed ? static_cast<int>(desc.resolution) : 0;
		t.scale = desc.size == pipeline_target_size_mode::scaled ? desc.scale : 0.f;
		t.height = desc.size == pipeline_target_size_mode::fixed_height ? static_cast<int>(desc.height) : 0;
		t.sampling.fixed_extent = t.has_own_size();
	}
	// The pipeline is checked: `of` names a scaled or a fixed_height target and no chain of them closes.
	for (target& t : m_targets) {
		const std::string& of = m_pipeline.targets.at(t.name).of;
		if (t.scale <= 0.f || of.empty()) continue;
		t.of = static_cast<std::size_t>(std::ranges::find(m_targets, of, &target::name) - m_targets.begin());
	}

	m_view_targets.resize(m_targets.size());
	m_passes.reserve(m_pipeline.passes.size());
	for (const compiled_pipeline_pass& pass : m_pipeline.passes) {
		pass_entry& entry = m_passes.emplace_back();
		entry.pass = &pass;
		// A disabled pass never runs: its type is not asked, so a missing shader or type of it fails nothing.
		if (!pass.enabled) {
			continue;
		}
		const std::string primitive = pass.pass.primitive.value_or(std::string{});
		const bool shows = pass.pass.targets && pass.pass.targets->color
			&& std::ranges::find(*pass.pass.targets->color, k_view_color, &pass_color_target_desc::name) != pass.pass.targets->color->end();
		entry.linear = m_pipeline.color == pipeline_color::linear && !shows;
		entry.draws_objects = primitive == "draw" || is_module_pass_type(primitive);
		m_shows_objects = m_shows_objects || (m_pipeline.color == pipeline_color::linear && shows && entry.draws_objects);
		if (is_module_pass_type(primitive)) {
			entry.instance = make_module_pass(pass, registry);
			continue;
		}
		entry.lays_overlays = primitive == "composite" && pass.pass.source == pass_composite_source::overlays;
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

	choose_views();
}

rnd::pipeline_runtime::~pipeline_runtime() = default;

std::unique_ptr<rnd::pass_instance> rnd::pipeline_runtime::make_module_pass(const compiled_pipeline_pass& pass,
	const pipeline_pass_registry& registry)
{
	const std::string& primitive = *pass.pass.primitive;
	const pipeline_pass_type* type = registry.find(primitive);
	if (!type && std::ranges::find(m_missing_types, primitive) == m_missing_types.end()) {
		m_missing_types.push_back(primitive);
	}
	std::vector<pipeline_problem> problems = module_pass_problems(m_pipeline.source, pass, registry);
	std::unique_ptr<pass_instance> made;
	if (type && problems.empty()) {
		std::string why = std::format("its type '{}' made no pass", primitive);
		// Only the text leaves the handlers: the type of the exception may be the module's.
		try {
			json::object merged;
			pass.pass.serialize(merged);
			const pipeline_pass_registry::running_scope asking(registry);
			made = type->create(merged);
		} catch (const std::exception& error) {
			why = std::format("its type '{}' threw: {}", primitive, error.what());
		} catch (...) {
			why = std::format("its type '{}' threw", primitive);
		}
		if (!made) {
			pipeline_problem& problem = problems.emplace_back();
			problem.scope = m_pipeline.source;
			problem.code = "pipeline/pass";
			problem.json_pointer = pass.pointer;
			problem.message = std::format("pass '{}' is left out: {}", pass.link_name, why);
		}
	}
	for (pipeline_problem& problem : problems) {
		add_left_out(std::move(problem));
	}
	return made;
}

bool rnd::pipeline_runtime::drop_passes(std::string_view type)
{
	bool named = false;
	for (pass_entry& entry : m_passes) {
		if (entry.pass->enabled && entry.pass->pass.primitive == type) {
			entry.instance.reset();
			named = true;
		}
	}
	if (named) {
		if (std::ranges::find(m_missing_types, type) == m_missing_types.end()) {
			m_missing_types.emplace_back(type);
		}
		choose_views();
	}
	return named;
}

void rnd::pipeline_runtime::choose_views()
{
	std::vector<std::uint32_t> views;
	views.reserve(m_passes.size());
	for (const pass_entry& entry : m_passes) {
		views.push_back(entry.instance ? views_of(*entry.pass) : 0u);
	}
	for (pipeline_problem& problem : leave_out_readers(m_pipeline, views)) {
		add_left_out(std::move(problem));
	}
	for (std::size_t i = 0; i < m_passes.size(); ++i) {
		m_passes[i].views = views[i];
		m_pipeline.passes[i].left_out = views_of(m_pipeline.passes[i]) & ~views[i];
	}
}

void rnd::pipeline_runtime::add_left_out(pipeline_problem problem)
{
	// The runs of a repeated pass say the same thing of one place in the file.
	if (std::ranges::find(m_left_out, problem) == m_left_out.end()) {
		m_left_out.push_back(std::move(problem));
	}
}

void rnd::pipeline_runtime::tell_undrawn_debug_lines(const render_packet_t& packet)
{
	if (m_debug_lines_told || packet.debug_draws.empty()) {
		return;
	}
	const std::uint32_t this_view = view_of(packet);
	const bool drawn = std::ranges::any_of(m_passes, [this_view](const pass_entry& entry) {
		return (entry.views & this_view) != 0u && entry.pass->pass.primitive == "debug_lines";
	});
	if (!drawn) {
		m_debug_lines_told = true;
		egLOG_WARN("render", "pipeline '{}' has no debug_lines pass for a view: its debug lines are not drawn", m_pipeline.source.view());
	}
}

const rnd::pipeline_runtime::target* rnd::pipeline_runtime::find_target(std::string_view name) const
{
	const auto it = std::ranges::find_if(m_targets, [&](const target& t) { return t.name == name; });
	return it == m_targets.end() ? nullptr : &*it;
}

bool rnd::pipeline_runtime::execute_view(const render_packet_t& packet, render_context& context, driver::driver_interface& drv, target_pool& pool,
	const std::function<void()>& under_overlays, const std::function<void(bool)>& use_colors, pass_times* times)
{
	PROFILE_SCOPE("Pipeline.View");
	if (packet.camera.viewport.z < 1 || packet.camera.viewport.w < 1) {
		return false;
	}
	// The view gives back what it took whatever its passes did.
	struct taken_targets
	{
		std::vector<view_target>& targets;
		target_pool& pool;
		~taken_targets()
		{
			for (view_target& target : targets) {
				if (target.pooled != target_pool::none) {
					pool.give_back(target.pooled);
				}
				target = view_target{};
			}
		}
	};
	const taken_targets taken{ m_view_targets, pool };

	const bool target_is_texture = !targets_backbuffer(packet.camera.color_targets);
	glm::ivec2 target_size{ packet.camera.viewport.z, packet.camera.viewport.w };
	if (target_is_texture && render_targets::sized_by_desc(packet.camera.color_targets[0])) {
		const driver::texture_handle output = context.find_texture(packet.camera.color_targets[0]);
		if (!output) {
			return false;
		}
		const auto& extent = drv.info(output).data.extent;
		target_size = { static_cast<int>(extent.width), static_cast<int>(extent.height) };
	}
	tell_undrawn_debug_lines(packet);
	bool drew = false;
	const std::uint32_t this_view = view_of(packet);
	bool overlays_begun = false;
	for (pass_entry& entry : m_passes) {
		if ((entry.views & this_view) == 0u) {
			continue;
		}
		if (entry.lays_overlays && !overlays_begun) {
			overlays_begun = true;
			const bool draws = std::ranges::any_of(packet.overlays, [&](const view_overlay& overlay) {
				return static_cast<bool>(overlay_texture(context, packet, overlay));
			});
			if (draws && under_overlays) under_overlays();
		}
		const bool linear = entry.linear || (m_pipeline.color == pipeline_color::linear && packet.linear_output);
		if (use_colors && entry.draws_objects) use_colors(linear);
		frame_view_context view(*this, *entry.pass, packet, context, drv, pool, m_view_targets, target_is_texture, target_size, linear);
		const engine::log_operation operation("pass", entry.pass->name, "pipeline", m_pipeline.source.view());
		{
			const pass_times::scope timed(times, m_pipeline.source.view(), entry.pass->name);
			entry.instance->execute(view, drv);
		}
		drew = drew || view.drew_output();
	}
	return drew;
}
