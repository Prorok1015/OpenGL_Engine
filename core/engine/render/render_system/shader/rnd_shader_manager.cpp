#include "rnd_shader_manager.h"
#include "rnd_program_stages.h"
#include "rnd_shader_source_map.h"
#include <snk/render/rnd_shader_desc.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/engine_assert.h>
#include <algorithm>
#include <iterator>


rnd::ShaderManager::ShaderManager(driver::driver_interface* ptr, res::resource_system& res_sys)
	: drv(ptr)
	, m_res_sys(res_sys)
{
	m_layouts.frame = drv->create_bind_group_layout(frame_layout_desc());
	m_layouts.composition = drv->create_bind_group_layout(composition_layout_desc());
	m_layouts.sky = drv->create_bind_group_layout(sky_layout_desc());
	m_layouts.material = drv->create_bind_group_layout(material_layout_desc());
	m_layouts.object = drv->create_bind_group_layout(object_layout_desc());

	driver::buffer_desc matrices;
	matrices.size = sizeof(global_params);
	matrices.usage = driver::buffer_usage::uniform;
	matrices.update = driver::buffer_update::dynamic;
	matrices.debug_name = "Matrices";
	m_matrices = drv->create_buffer(matrices);

	driver::buffer_desc lights;
	lights.size = sizeof(lights_params);
	lights.usage = driver::buffer_usage::uniform;
	lights.update = driver::buffer_update::dynamic;
	lights.debug_name = "GlobalLights";
	m_lights = drv->create_buffer(lights);

	driver::buffer_desc shadows;
	shadows.size = sizeof(shadow_params);
	shadows.usage = driver::buffer_usage::uniform;
	shadows.update = driver::buffer_update::dynamic;
	shadows.debug_name = "Shadows";
	m_shadows = drv->create_buffer(shadows);
	const shadow_params none;
	drv->update_buffer(m_shadows, 0, std::as_bytes(std::span{ &none, 1 }));

	driver::texture_header map;
	map.data.format = driver::texture_header::TYPE::D32F;
	map.usage = driver::texture_usage::depth_target | driver::texture_usage::sampled;
	map.depth_compare = true;
	m_no_shadow_map = drv->create_texture(map);
	// Lit everywhere, also for a shader that reads the map without asking the block whether there is one.
	const float far_depth = 1.0f;
	drv->update_texture(m_no_shadow_map, &far_depth, {});

	m_frame_group = drv->create_bind_group(frame_group_of(m_no_shadow_map), driver::lifetime::persistent);
}

rnd::driver::bind_group_desc rnd::ShaderManager::frame_group_of(driver::texture_handle shadow_map) const
{
	driver::bind_group_desc frame;
	frame.layout = m_layouts.frame;
	frame.entries.push_back({ driver::binding_type::ubo, bindings::matrices_slot, m_matrices, 0, sizeof(global_params), driver::texture_handle{} });
	frame.entries.push_back({ driver::binding_type::ubo, bindings::lights_slot, m_lights, 0, sizeof(lights_params), driver::texture_handle{} });
	frame.entries.push_back({ driver::binding_type::ubo, bindings::shadow_slot, m_shadows, 0, sizeof(shadow_params), driver::texture_handle{} });
	frame.entries.push_back({ driver::binding_type::texture, bindings::shadow_map_slot, {}, 0, 0, shadow_map });
	return frame;
}

rnd::ShaderManager::~ShaderManager()
{
	for (const auto& user : m_users) {
		m_res_sys.unwatch(user.first, this);
	}
	drv->destroy_bind_group(m_frame_group);
	drv->destroy_buffer(m_matrices);
	drv->destroy_buffer(m_lights);
	drv->destroy_buffer(m_shadows);
	drv->destroy(m_no_shadow_map);
}

void rnd::ShaderManager::begin_frame() const
{
	for (const auto& program : m_retired) {
		drv->destroy_pipelines_of(program.get());
	}
	m_retired.clear();
	++m_frame;
	// The group of a map lives for one frame.
	drop_shadow();
	for (program_slot& slot : m_programs) {
		if (!slot.hidden && slot.last_used + unused_frames < m_frame) {
			slot.hidden = true;
			if (!slot.problems.empty()) {
				++m_problems_generation;
			}
		}
	}
}

rnd::ShaderManager::built_program rnd::ShaderManager::build_program(const shader_config::constant_data& cdata, bool quiet) const
{
	built_program out;
	auto source = shader_config::load(cdata, m_res_sys, drv->bindings(), shader_config::load_options{ quiet });
	note_object_params(cdata, source);
	out.files = source.files;
	out.name = source.program;
	out.problems = std::move(source.problems);
	if (source.ok()) {
		driver::shader_build_log log;
		out.program = drv->create_shader(source.headers, &log);
		if (!out.program) {
			// The load's problems are warnings here (it prepared the source); they stay next to the compiler's.
			std::vector<shader_problem> warnings = std::move(out.problems);
			out.problems = problems_of_build_log(log, source.headers, source.sources, source.program, cdata.constants.size());
			if (out.problems.empty()) {
				shader_problem unknown;
				unknown.file = source.sources.empty() || source.sources.front().empty() ? res::tag{} : source.sources.front().front();
				unknown.code = "shader/compile";
				unknown.message = "the driver did not build the program and said nothing";
				unknown.program = source.program;
				out.problems.push_back(std::move(unknown));
			}
			out.problems.insert(out.problems.end(), std::make_move_iterator(warnings.begin()), std::make_move_iterator(warnings.end()));
		}
	}
	return out;
}

void rnd::ShaderManager::note_object_params(const shader_config::constant_data& cdata, const shader_config::load_result& source) const
{
	if (!source.ok()) {
		if (const res::tag& fragment = cdata.program.get_fragment_shader(); fragment.is_valid()) {
			m_object_params.forget(fragment);
		}
		return;
	}
	// The defines the engine put in front name no reader and take no parameters, so the prepared text is read as it is.
	const std::string readers = material_readers_glsl(cdata.material.empty() ? phong_material_block() : cdata.material);
	object_param_reads reads;
	std::uint8_t per_draw = 0;
	res::tag fragment;
	for (std::size_t index = 0; index < source.headers.size(); ++index) {
		const driver::shader_header& stage = source.headers[index];
		per_draw |= per_draw_use_of(stage.body);
		reads.add(object_params_read(stage.body, readers));
		if (stage.type == driver::shader_header::shader_type::FRAGMENT) {
			if (index < source.sources.size() && !source.sources[index].empty()) {
				fragment = source.sources[index].front();
			}
		}
	}
	if (fragment.is_valid()) {
		m_object_params.remember(fragment, std::move(reads), per_draw);
	}
}

std::vector<rnd::shader_problem> rnd::ShaderManager::check(const res::tag& desc_tag, std::vector<res::tag>* files, std::string* program) const
{
	ASSERT_MSG(std::this_thread::get_id() == m_owner_thread, "ShaderManager::check: main thread only");
	auto handle = m_res_sys.require_sync<shader_desc>(desc_tag);
	const std::shared_ptr<shader_desc> desc = handle.is_ready() ? handle.get_sync() : nullptr;
	if (!desc) {
		shader_problem unreadable;
		unreadable.file = desc_tag;
		unreadable.code = "shader/load";
		unreadable.message = "the shader desc cannot be read";
		if (files) *files = { desc_tag };
		return { std::move(unreadable) };
	}
	return check(desc->config().cdata, files, program);
}

std::vector<rnd::shader_problem> rnd::ShaderManager::check(const shader_config::constant_data& cdata, std::vector<res::tag>* files, std::string* program) const
{
	ASSERT_MSG(std::this_thread::get_id() == m_owner_thread, "ShaderManager::check: main thread only");
	built_program built = build_program(cdata, true);
	if (files) *files = std::move(built.files);
	if (program) *program = std::move(built.name);
	return std::move(built.problems);
}

rnd::driver::shader_interface* rnd::ShaderManager::require_program(variant_id variant) const
{
	// A material whose shader is still loading or failed: material_instance_cache reports the second (#2189).
	if (!has_stages(m_variants.resolve(variant))) {
		return nullptr;
	}
	if (variant.value >= m_programs.size()) {
		m_programs.resize(variant.value + 1);
	}

	auto& slot = m_programs[variant.value];
	slot.last_used = m_frame;
	if (slot.hidden) {
		slot.hidden = false;
		if (!slot.problems.empty()) {
			++m_problems_generation;
		}
	}
	if (slot.stale || (!slot.program && !slot.failed)) {
		slot.stale = false;
		built_program built = build_program(m_variants.resolve(variant), false);
		track_files(variant, built.files);
		std::vector<shader_problem> problems = std::move(built.problems);
		std::unique_ptr<driver::shader_interface> fresh = std::move(built.program);
		if (fresh) {
			if (slot.program) {
				m_retired.push_back(std::move(slot.program));
			}
			slot.program = std::move(fresh);
		}
		slot.failed = !slot.program;
		// Even when the program it had stays in place: the file as it is now does not build.
		set_problems(slot, std::move(problems));
	}
	return slot.program.get();
}

void rnd::ShaderManager::set_problems(program_slot& slot, std::vector<shader_problem> problems) const
{
	if (slot.problems == problems) {
		return;
	}
	slot.problems = std::move(problems);
	++m_problems_generation;
}

void rnd::ShaderManager::clear_cache() const
{
	const bool had_problems = std::ranges::any_of(m_programs, [](const program_slot& slot) { return !slot.problems.empty(); });
	m_programs.clear();
	if (had_problems) {
		++m_problems_generation;
	}
}

std::vector<rnd::shader_problem> rnd::ShaderManager::problems() const
{
	std::vector<shader_problem> out;
	for (const program_slot& slot : m_programs) {
		if (!slot.hidden) {
			out.insert(out.end(), slot.problems.begin(), slot.problems.end());
		}
	}
	return out;
}

void rnd::ShaderManager::track_files(variant_id variant, const std::vector<res::tag>& files) const
{
	for (const res::tag& file : files) {
		auto [it, added] = m_users.try_emplace(file);
		if (added) {
			// The users are keyed by the tag watched: after a rename the resource system tells the file's new path (#1387).
			m_res_sys.watch(file, const_cast<ShaderManager*>(this), [this, file](const res::tag&) { on_file_changed(file); });
		}
		if (std::ranges::find(it->second, variant.value) == it->second.end()) {
			it->second.push_back(variant.value);
		}
	}
}

void rnd::ShaderManager::on_file_changed(const res::tag& file) const
{
	const auto users = m_users.find(file);
	if (users == m_users.end()) {
		return;
	}
	egLOG_INFO("shader/reload", "'{}' changed: {} program(s) will be compiled again", file.view(), users->second.size());
	++m_file_changes;
	for (const std::uint32_t variant : users->second) {
		m_programs[variant].stale = true;
	}
}

void rnd::ShaderManager::update_global_uniform(const global_params& val) const
{
	drv->update_buffer(m_matrices, 0, std::as_bytes(std::span{ &val, 1 }));
	drop_shadow();
}

void rnd::ShaderManager::drop_shadow() const
{
	if (!m_shadow_group) return;
	m_shadow_group = {};
	const shadow_params none;
	drv->update_buffer(m_shadows, 0, std::as_bytes(std::span{ &none, 1 }));
}

void rnd::ShaderManager::set_shadow(const shadow_params& val, driver::texture_handle map) const
{
	drv->update_buffer(m_shadows, 0, std::as_bytes(std::span{ &val, 1 }));
	m_shadow_group = drv->create_bind_group(frame_group_of(map), driver::lifetime::transient);
}

void rnd::ShaderManager::update_global_sun(const lights_params& val) const
{
	drv->update_buffer(m_lights, 0, std::as_bytes(std::span{ &val, 1 }));
}

void rnd::ShaderManager::set_linear_view(bool linear) const
{
	const float value = linear ? 1.f : 0.f;
	drv->update_buffer(m_matrices, offsetof(global_params, linear_view), std::as_bytes(std::span{ &value, 1 }));
}

void rnd::ShaderManager::bind_frame() const
{
	drv->set_bind_group(driver::frame_set, m_shadow_group ? m_shadow_group : m_frame_group);
}
