#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include "shader/rnd_engine_material_compiler.h"
#include "shader/rnd_program_stages.h"
#include <snk/resource/res_system.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/render/shader/rnd_shader_includes.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/common/logger/engine_log.h>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace
{
	// A stage file of one layer put over by another layer's: what a desc promised of the file it was written for is not
	// known of this one. Layers of a pack cannot be told apart and count as one.
	bool is_put_over(const res::resource_system& resources, const res::tag& file)
	{
		if (!file.is_valid() || file.protocol() != res::tag::default_protocol()) return false;
		const std::filesystem::path relative = fs_paths::path_from_utf8(file.relative());
		int found = 0;
		for (const std::filesystem::path& layer : resources.get_resource_layers()) {
			std::error_code ec;
			if (std::filesystem::exists(layer / relative, ec)) ++found;
		}
		return found > 1;
	}

	bool is_stage_put_over(res::resource_system& resources, const res::tag& stage)
	{
		if (is_put_over(resources, stage)) return true;
		if (!resources.exists(stage)) return false;
		const res::res_handle<res::text_resource> text = resources.require_sync<res::text_resource>(stage);
		if (!text.is_ready() || text.has_error()) return false;
		std::string source = text.get()->str();
		std::vector<res::tag> included;
		rnd::expand_includes(source, stage, resources, &included);
		return std::ranges::any_of(included, [&](const res::tag& file) { return is_put_over(resources, file); });
	}


	constexpr std::string_view k_load_code = "shader/load";

	rnd::material_shader_state read_shader(const res::res_handle<rnd::shader_desc>& shader)
	{
		rnd::material_shader_state state;
		state.desc = shader.get();
		state.failed = !state.desc && shader.has_error();
		return state;
	}

	std::string_view macro_name(std::string_view define)
	{
		return define.substr(0, define.find_first_of(" \t"));
	}

	// `source` with the defines of a pass mode; one of a macro the variant defines already takes its place.
	rnd::variant_id with_mode_defines(rnd::shader_config_cache& variants, rnd::variant_id source, const std::vector<std::string>& defines)
	{
		if (!source.is_valid()) {
			return source;
		}
		// A copy: intern may move the variants.
		rnd::shader_config::constant_data cdata = variants.resolve(source);
		for (const std::string& define : defines) {
			std::erase_if(cdata.defines, [&](const std::string& had) { return macro_name(had) == macro_name(define); });
			cdata.defines.push_back(define);
		}
		return variants.intern(cdata);
	}

	std::string no_mode_message(std::string_view mode, bool engine_compiled)
	{
		return engine_compiled
			? std::format("the shader declares no pass mode '{}' and the engine has no program for it: the passes of this mode leave the material out", mode)
			: std::format("the engine has no program for the pass mode '{}', and the modes a shader declares do not reach a material a module's "
				"compiler made: the passes of this mode leave the material out", mode);
	}

	std::string no_stream_mode_message(std::string_view mode, bool engine_compiled)
	{
		return engine_compiled
			? std::format("the shader declares no pass mode '{}', which it must for frame stream geometry (text, UI): the engine's program reads "
				"the vertices of a scene mesh; the passes of this mode leave that geometry out", mode)
			: std::format("the modes a shader declares do not reach a material a module's compiler made, and frame stream geometry (text, UI) "
				"needs a declared pass mode '{}': the passes of this mode leave that geometry out", mode);
	}

	rnd::variant_id with_mode_program(rnd::shader_config_cache& variants, rnd::variant_id source, const rnd::shader_config::shader_program_data& program)
	{
		return source.is_valid() ? variants.with_program(source, program) : source;
	}
}

rnd::material_instance_cache::material_instance_cache(shader_config_cache& variants, texture_manager& textures, res::resource_system* resources)
	: m_variants(variants)
	, m_textures(textures)
	, m_resources(resources)
{}

void rnd::material_instance_cache::invalidate_compiled() noexcept
{
	++m_compiler_epoch;
}

bool rnd::material_instance_cache::moves_by_a_put_over_file(const shader_desc& desc)
{
	// One layer, or a pack with none: nothing is put over anything, and no source is read to say so.
	if (m_resources->get_resource_layers().size() < 2) return false;
	const auto put_over = [this](const res::tag& stage) {
		if (!stage.is_valid() || stage.protocol() != res::tag::default_protocol()) return false;
		const auto [found, added] = m_put_over_stages.try_emplace(stage, false);
		if (added) found->second = is_stage_put_over(*m_resources, stage);
		return found->second;
	};
	return put_over(desc.vertex) || put_over(desc.geometry);
}

void rnd::material_instance_cache::recheck_culling()
{
	if (!m_resources) return;
	m_put_over_stages.clear();
	for (const auto& entry : m_by_key) {
		slot& s = m_slots[entry.second];
		if (!s.engine_compiled || !s.compiled_shader || s.compiled_shader->culling != shader_culling::bounds) continue;
		s.material->culled_by_bounds = !moves_by_a_put_over_file(*s.compiled_shader);
	}
}

void rnd::material_instance_cache::begin_frame(material_compiler_interface* compiler)
{
	if (compiler != m_compiler) {
		invalidate_compiled();
	}
	m_compiler = compiler;
	m_engine_compiler = compiler && is_engine_material_compiler(*compiler);
	++m_frame;
	drop_instances([this](const slot& s) { return s.last_used + grace_frames < m_frame; });
}

void rnd::material_instance_cache::release_instances()
{
	drop_instances([](const slot&) { return true; });
	// The layers may be others after this.
	m_put_over_stages.clear();
}

template<class Pred>
void rnd::material_instance_cache::drop_instances(Pred unwanted)
{
	std::vector<std::pair<res::tag, std::string>> dropped;
	for (auto it = m_by_key.begin(); it != m_by_key.end();) {
		slot& s = m_slots[it->second];
		if (unwanted(s)) {
			dropped.emplace_back(s.shader.get_tag(), std::move(s.material_tag));
			set_shader(s, {});
			s = slot{};
			m_free.push_back(it->second);
			it = m_by_key.erase(it);
		} else {
			++it;
		}
	}
	// A material nobody draws any more has no problem to show; its static and skinned instances share the entry.
	for (const auto& [shader, material] : dropped) {
		if (!any_slot(shader, material, false)) {
			clear_problem(shader, material);
		}
		const bool drawn = std::ranges::any_of(m_by_key, [&](const auto& entry) { return m_slots[entry.second].material_tag == material; });
		if (!drawn) {
			set_param_problems(res::tag{}, material, {});
		}
	}
}

bool rnd::material_instance_cache::any_slot(const res::tag& shader, std::string_view material, bool reload_failed_only) const
{
	return std::ranges::any_of(m_by_key, [&](const auto& entry) {
		const slot& s = m_slots[entry.second];
		return s.shader.get_tag() == shader && s.material_tag == material && (!reload_failed_only || s.reload_failed);
	});
}

void rnd::material_instance_cache::compile(slot& s, const std::shared_ptr<material_desc>& desc, bool skinned)
{
	if (!s.shader.is_valid() || desc->shader.get_tag() != s.shader.get_tag()) {
		const res::tag old_shader = s.shader.get_tag();
		set_shader(s, desc->shader);
		// A material pointed at another shader no longer has the old one's problem (filed under the last compile's tag; under no
		// file when it had no shader).
		if (!any_slot(old_shader, s.material_tag, false)) {
			clear_problem(old_shader, s.material_tag);
		}
	}
	s.material_tag = desc->get_tag().view();
	const material_shader_state shader = read_shader(s.shader);
	// The compiler resolves the maps (texture_manager::require, which gives the id): the only place a material asks for a texture.
	s.material = build_compiled_material(*m_compiler, m_variants, m_textures, desc, skinned, shader);
	if (s.material->culled_by_bounds && m_resources && moves_by_a_put_over_file(*shader.desc)) {
		s.material->culled_by_bounds = false;
	}
	s.texture_generations.clear();
	for (const texture_id sampler : s.material->runtime.samplers) {
		s.texture_generations.push_back(m_textures.generation_of(sampler));
	}
	s.built_frame = m_frame;
	s.compiler_epoch = m_compiler_epoch;
	s.compiled_shader = shader.desc;
	s.engine_compiled = m_engine_compiler;
	++m_compilations;
	resolve_pass_modes(static_cast<std::uint32_t>(&s - m_slots.data()));
	// Without its shader the block is not known yet: the values are checked once it has loaded.
	if (shader.desc) {
		if (m_object_params && s.shader.get_tag().is_valid()) {
			m_object_params->remember_block(desc, s.shader.get_tag(), s.material->params_block);
		}
		set_param_problems(desc->get_tag(), s.material_tag, material_param_problems(*desc, m_variants.resolve(s.material->base).material));
	}
	const bool shader_settled = shader.desc || !s.shader.is_valid();
	if (shader.failed) {
		report_problem(s.shader.get_tag(), s.material_tag, s.shader.error_text(), false);
	} else if (shader_settled && !has_stages(m_variants.resolve(s.material->base))) {
		report_problem(s.shader.get_tag(), s.material_tag, shader.desc ? "its program has no stage" : "the material has no shader", false);
	} else if (shader_settled && !s.reload_failed && !any_slot(s.shader.get_tag(), s.material_tag, true)) {
		clear_problem(s.shader.get_tag(), s.material_tag, k_load_code);
	}
	check_transparent_path(s, *desc, shader);
}

void rnd::material_instance_cache::check_transparent_path(const slot& s, const material_desc& desc, const material_shader_state& shader)
{
	if (!shader.desc) {
		return;
	}
	const bool blended = desc.queue == pass_queue::TRANSPARENT || desc.queue == pass_queue::MIX;
	if (!blended || shader.desc->transparent) {
		clear_problem(s.shader.get_tag(), s.material_tag, k_no_transparent_path_code);
		return;
	}
	const auto known = std::ranges::find_if(m_problems, [&](const shader_problem& p) {
		return p.file == s.shader.get_tag() && p.program == s.material_tag && p.code == k_no_transparent_path_code;
	});
	if (known != m_problems.end()) {
		return;
	}
	const std::string message = std::format("the queue {} needs a shader with a transparent path (\"transparent\": true, e.g. "
		"res://shaders/mix_opaque_trans_scene.shader.desc" "); the transparent pass gets nothing it can blend",
		desc.queue == pass_queue::MIX ? "mix" : "transparent");
	egLOG_WARN("render/material", "'{}': {}", s.material_tag, message);
	m_problems.push_back(shader_problem{ s.shader.get_tag(), 0, 0, std::string(k_no_transparent_path_code), message, s.material_tag });
	++m_problems_generation;
}

void rnd::material_instance_cache::set_object_params(shader_object_params* params) noexcept
{
	m_object_params = params;
}

void rnd::material_instance_cache::set_pass_modes(std::vector<shader_pass_mode> modes)
{
	if (modes == m_pass_modes) {
		return;
	}
	m_pass_modes = std::move(modes);
	m_pass_mode_variants.clear();
	m_pass_mode_variants.resize(m_slots.size() * m_pass_modes.size());
	for (const auto& entry : m_by_key) {
		resolve_pass_modes(entry.second);
	}
}

void rnd::material_instance_cache::set_live_pass_modes(std::vector<bool> live)
{
	if (live == m_live_pass_modes) {
		return;
	}
	m_live_pass_modes = std::move(live);
	for (const auto& entry : m_by_key) {
		resolve_pass_modes(entry.second);
	}
}

std::optional<std::uint32_t> rnd::material_instance_cache::pass_mode_index(std::string_view name) const noexcept
{
	const auto found = std::ranges::find(m_pass_modes, name, &shader_pass_mode::name);
	if (found == m_pass_modes.end()) {
		return std::nullopt;
	}
	return static_cast<std::uint32_t>(found - m_pass_modes.begin());
}

rnd::variant_id rnd::material_instance_cache::pass_mode_variant(material_instance_id id, std::uint32_t mode, bool opaque) const
{
	ASSERT_MSG(contains(id), "material instance {} is not in the cache", id.index);
	ASSERT_MSG(mode < m_pass_modes.size(), "pass mode {} is not one of the pipeline's {}", mode, m_pass_modes.size());
	const pass_mode_variants& variants = m_pass_mode_variants[id.index * m_pass_modes.size() + mode];
	return opaque ? variants.opaque : variants.base;
}

void rnd::material_instance_cache::resolve_pass_modes(std::uint32_t index)
{
	const slot& s = m_slots[index];
	const std::size_t row = index * m_pass_modes.size();
	if (m_pass_mode_variants.size() < row + m_pass_modes.size()) {
		m_pass_mode_variants.resize(row + m_pass_modes.size());
	}
	std::vector<std::string> still_missing;
	for (std::size_t mode = 0; mode < m_pass_modes.size(); ++mode) {
		const shader_pass_mode& wanted = m_pass_modes[mode];
		pass_mode_variants& out = m_pass_mode_variants[row + mode];
		out = pass_mode_variants{};
		if (mode < m_live_pass_modes.size() && !m_live_pass_modes[mode]) {
			continue;
		}
		const shader_pass_entry* declared = s.compiled_shader && s.engine_compiled ? s.compiled_shader->pass(wanted.name) : nullptr;
		out.declared = declared != nullptr;
		if (declared) {
			out.opaque = with_mode_defines(m_variants, s.material->opaque, declared->defines);
			out.base = with_mode_defines(m_variants, s.material->base, declared->defines);
			continue;
		}
		still_missing.push_back(no_stream_mode_message(wanted.name, s.engine_compiled));
		if (wanted.fallback) {
			out.opaque = with_mode_program(m_variants, s.material->opaque, *wanted.fallback);
			out.base = with_mode_program(m_variants, s.material->base, *wanted.fallback);
		} else {
			still_missing.push_back(no_mode_message(wanted.name, s.engine_compiled));
		}
	}
	const auto solved = [&](const shader_problem& p) {
		return p.code == k_no_pass_mode_code && p.file == s.shader.get_tag() && p.program == s.material_tag
			&& std::ranges::find(still_missing, p.message) == still_missing.end();
	};
	if (std::erase_if(m_problems, solved) != 0) {
		++m_problems_generation;
	}
}

void rnd::material_instance_cache::report_left_out(material_instance_id id, std::uint32_t mode)
{
	ASSERT_MSG(contains(id) && mode < m_pass_modes.size(), "no pass mode {} of material instance {}", mode, id.index);
	report_mode_problem(m_slots[id.index], m_pass_mode_variants[id.index * m_pass_modes.size() + mode].reported, &no_mode_message,
		m_pass_modes[mode].name);
}

bool rnd::material_instance_cache::declares_pass_mode(material_instance_id id, std::uint32_t mode) const
{
	ASSERT_MSG(contains(id) && mode < m_pass_modes.size(), "no pass mode {} of material instance {}", mode, id.index);
	return m_pass_mode_variants[id.index * m_pass_modes.size() + mode].declared;
}

void rnd::material_instance_cache::report_stream_left_out(material_instance_id id, std::uint32_t mode)
{
	ASSERT_MSG(contains(id) && mode < m_pass_modes.size(), "no pass mode {} of material instance {}", mode, id.index);
	report_mode_problem(m_slots[id.index], m_pass_mode_variants[id.index * m_pass_modes.size() + mode].stream_reported,
		&no_stream_mode_message, m_pass_modes[mode].name);
}

void rnd::material_instance_cache::report_mode_problem(const slot& s, bool& reported,
	std::string (*message)(std::string_view mode, bool engine_compiled), std::string_view mode)
{
	if (reported) {
		return;
	}
	// A shader that is loading may still declare the mode, and one that failed has a row of its own. Without a shader desc the
	// engine's compiler gives nothing to draw in any pass; a module's may give a program, and that one is reported.
	if (!s.compiled_shader && (s.engine_compiled || s.shader.is_valid())) {
		return;
	}
	reported = true;
	std::string text = message(mode, s.engine_compiled);
	const bool known = std::ranges::any_of(m_problems, [&](const shader_problem& p) {
		return p.code == k_no_pass_mode_code && p.file == s.shader.get_tag() && p.program == s.material_tag && p.message == text;
	});
	if (known) {
		return;
	}
	egLOG_WARN("render/material", "'{}': {}", s.material_tag, text);
	m_problems.push_back(shader_problem{ s.shader.get_tag(), 0, 0, std::string(k_no_pass_mode_code), std::move(text), s.material_tag });
	++m_problems_generation;
}

bool rnd::material_instance_cache::reload_shader(slot& s)
{
	if (!s.pending.is_valid()) {
		s.pending = m_resources->require<shader_desc>(s.shader.get_tag());
	}
	if (s.pending.is_ready()) {
		s.shader = std::exchange(s.pending, {});
		s.shader_changed = false;
		s.reload_failed = false;
		return true;
	}
	if (s.pending.has_error()) {
		report_problem(s.shader.get_tag(), s.material_tag, s.pending.error_text(), true);
		s.pending = {};
		s.shader_changed = false;
		s.reload_failed = true;
	}
	return false;
}

void rnd::material_instance_cache::set_shader(slot& s, res::res_handle<shader_desc> shader)
{
	const res::tag& old_tag = s.shader.get_tag();
	if (m_resources && old_tag.is_valid()) {
		if (const auto users = m_shader_users.find(old_tag); users != m_shader_users.end() && --users->second == 0) {
			m_resources->unwatch(old_tag, this);
			m_shader_users.erase(users);
		}
	}
	s.shader = std::move(shader);
	s.pending = {};
	s.shader_changed = false;
	s.reload_failed = false;
	const res::tag& tag = s.shader.get_tag();
	if (m_resources && tag.is_valid() && ++m_shader_users[tag] == 1) {
		// The captured tag, not the signalled one: a file with an asset ID may be signalled under it.
		m_resources->watch(tag, this, [this, tag](const res::tag&) { on_shader_changed(tag); });
	}
}

void rnd::material_instance_cache::on_shader_changed(const res::tag& shader)
{
	for (const auto& entry : m_by_key) {
		slot& s = m_slots[entry.second];
		if (s.shader.get_tag() == shader) {
			s.shader_changed = true;
			// A request made before this change may hold the previous file.
			s.pending = {};
		}
	}
}

void rnd::material_instance_cache::report_problem(const res::tag& shader, std::string_view material, const std::string& error, bool reload)
{
	const auto known = std::ranges::find_if(m_problems, [&](const shader_problem& p) {
		return p.file == shader && p.program == material && p.code == k_load_code;
	});
	if (known != m_problems.end()) {
		// Logged once per pair; the panel still shows the latest reason.
		if (known->message != error) {
			known->message = error;
			++m_problems_generation;
		}
		return;
	}
	if (reload) {
		egLOG_ERROR("render/material", "the shader '{}' of '{}' did not reload, the material keeps its previous program: {}",
			shader.view(), material, error);
	} else if (!shader.is_valid()) {
		egLOG_ERROR("render/material", "'{}' is not drawn: {}", material, error);
	} else {
		egLOG_ERROR("render/material", "the shader '{}' of '{}' gives no program, the material is not drawn: {}",
			shader.view(), material, error);
	}
	m_problems.push_back(shader_problem{ shader, 0, 0, std::string(k_load_code), error, std::string{ material } });
	++m_problems_generation;
}

void rnd::material_instance_cache::set_param_problems(const res::tag& file, std::string_view material, std::vector<std::string> lines)
{
	const auto of_material = [&](const shader_problem& p) { return p.code == material_params_code && p.program == material; };
	std::vector<shader_problem> rows;
	rows.reserve(lines.size());
	for (std::string& line : lines) {
		rows.push_back(shader_problem{ file, 0, 0, std::string{ material_params_code }, std::move(line), std::string{ material } });
	}
	std::vector<shader_problem> had;
	std::ranges::copy_if(m_problems, std::back_inserter(had), of_material);
	if (had == rows) {
		return;
	}
	std::erase_if(m_problems, of_material);
	m_problems.insert(m_problems.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
	++m_problems_generation;
}

void rnd::material_instance_cache::clear_problem(const res::tag& shader, std::string_view material, std::string_view code)
{
	const auto of_pair = [&](const shader_problem& p) {
		return p.code != material_params_code && p.file == shader && p.program == material && (code.empty() || p.code == code);
	};
	if (std::erase_if(m_problems, of_pair) != 0) {
		++m_problems_generation;
	}
}

bool rnd::material_instance_cache::use_textures(const slot& s) const noexcept
{
	// Every sampler, not up to the first change: the texture budget keeps what a live instance samples (#1608), drawn or
	// not (a pass may skip the draw of a mesh without geometry; unloading it would reload it every few frames).
	const auto& samplers = s.material->runtime.samplers;
	bool changed = false;
	for (std::size_t i = 0; i < samplers.size(); ++i) {
		changed = m_textures.use(samplers[i]) != s.texture_generations[i] || changed;
	}
	return changed;
}

rnd::material_instance_id rnd::material_instance_cache::acquire(const std::shared_ptr<material_desc>& desc, bool skinned, bool desc_changed)
{
	ASSERT_MSG(desc, "a material instance needs a loaded material");
	ASSERT_MSG(m_compiler, "material_instance_cache::begin_frame must run before acquire");
	const key identity{ desc.get(), skinned };

	// An edit of the description reaches every instance made from it (the static and the skinned one), not only
	// the one of the mesh that was marked.
	if (desc_changed) {
		if (const auto sibling = m_by_key.find(key{ desc.get(), !skinned }); sibling != m_by_key.end()) {
			slot& other = m_slots[sibling->second];
			if (other.built_frame != m_frame) {
				compile(other, desc, !skinned);
			}
		}
	}

	if (const auto found = m_by_key.find(identity); found != m_by_key.end()) {
		slot& s = m_slots[found->second];
		s.last_used = m_frame;
		if (s.built_frame != m_frame) {
			// While a changed shader loads, or after it failed, the instance stays as it is unless something else stales it.
			const bool reloaded = s.shader_changed && reload_shader(s);
			const bool textures_changed = use_textures(s);
			const bool stale = !s.material->is_current(desc.get(), skinned, m_textures.generation()) || textures_changed
				|| s.compiler_epoch != m_compiler_epoch;
			if (reloaded || stale || desc_changed) {
				compile(s, desc, skinned);
			}
		}
		return material_instance_id{ found->second };
	}

	std::uint32_t index = 0;
	if (!m_free.empty()) {
		index = m_free.back();
		m_free.pop_back();
	} else {
		index = static_cast<std::uint32_t>(m_slots.size());
		m_slots.emplace_back();
	}
	slot& s = m_slots[index];
	s.last_used = m_frame;
	compile(s, desc, skinned);
	m_by_key.emplace(identity, index);
	return material_instance_id{ index };
}

bool rnd::material_instance_cache::contains(material_instance_id id) const noexcept
{
	return id.is_valid() && id.index < m_slots.size() && m_slots[id.index].material != nullptr;
}

const rnd::compiled_material& rnd::material_instance_cache::get(material_instance_id id) const
{
	ASSERT_MSG(contains(id), "material instance {} is not in the cache", id.index);
	return *m_slots[id.index].material;
}

std::size_t rnd::material_instance_cache::size() const noexcept
{
	return m_by_key.size();
}

std::uint64_t rnd::material_instance_cache::compilations() const noexcept
{
	return m_compilations;
}

std::vector<rnd::shader_problem> rnd::material_instance_cache::problems() const
{
	return m_problems;
}

std::uint64_t rnd::material_instance_cache::problems_generation() const noexcept
{
	return m_problems_generation;
}

rnd::material_instance_cache::~material_instance_cache()
{
	if (!m_resources) {
		return;
	}
	for (const auto& entry : m_shader_users) {
		m_resources->unwatch(entry.first, this);
	}
}

bool rnd::material_instance_cache::key::operator==(const key& other) const
{
	return desc == other.desc && skinned == other.skinned;
}
