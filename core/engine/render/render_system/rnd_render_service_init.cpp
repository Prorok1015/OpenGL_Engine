#include <snk/common/ds/ds_task_system.hpp>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_render_init_backend.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_capture_commands.h>
#include <snk/render/rnd_capture_service.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/command/cmd_registry.h>
#include <snk/window/wnd_window_system.h>
#include <snk/driver_gl/rnd_gl_swapchain.h>
#include <snk/driver_null/rnd_null_swapchain.h>
#include <snk/driver_validation/rnd_validation_driver.h>
#include <snk/config/cfg_variables.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/engine_assert.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <system_error>
#include <string>
#include <string_view>
#include <vector>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <snk/project/prj_project.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include "geom/rnd_geometry_desc_adapter.h"
#include "rnd_memory_report.h"
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include "pipeline/rnd_number_setting.h"
#include "pipeline/rnd_pipeline_desc_adapter.h"
#include "pipeline/rnd_pipeline_library.h"
#include <snk/render/text/rnd_font_desc.h>
#include <snk/render/text/rnd_text_services.h>
#include "text/rnd_glyph_atlas_gpu.h"
#include "texture/rnd_texture_2d_desc.h"
#include "texture/rnd_texture_cubemap_desc.h"
#include "texture/rnd_texture_variant.h"
#include <snk/render/rnd_compiled_pipeline.h>
#include "rnd_texture_commands.h"
#include <snk/render/shader/rnd_material_compiler.h>
#include <utility>

namespace {
	// What the Inspector, validate_desc_tree and MCP read of a geometry desc (EPIC-79 PR5). Built by hand: geometry_desc
	// reads and writes its JSON itself (read_geometry_json, serialize) and its members are not that form, so it has no
	// Boost.Describe of them. "vertices" and "indices" are ranges of the binary file, or arrays in an older file.
	desc::type_schema geometry_schema(int version)
	{
		desc::type_schema schema;
		schema.name = "geometry_desc";
		schema.id = desc::schema_id(schema.name);
		schema.version = version;
		schema.kind = desc::schema_kind::desc;
		const auto add = [&schema](std::string name, desc::field_kind kind, std::string tooltip) -> desc::field_schema& {
			desc::field_schema& field = schema.fields.emplace_back();
			field.key = "/" + name;
			field.name = std::move(name);
			field.kind = kind;
			field.tooltip = std::move(tooltip);
			return field;
		};
		add("layout", desc::field_kind::custom, "Vertex attributes by name: {\"position\": \"vec3\", \"uv\": \"vec2\"}").read_only = true;
		add("indices", desc::field_kind::binary_ref, "u32 indices: a range of the binary file beside the desc");
		add("vertices", desc::field_kind::binary_ref, "Interleaved vertex bytes: a range of the binary file beside the desc");
		add("bounds", desc::field_kind::custom, "Built again from the data when loaded").editor_hidden = true;
		desc::field_schema& topology = add("topology", desc::field_kind::string, "lines or points; a desc without it holds triangles");
		topology.optional = true;
		topology.read_only = true;
		topology.default_value = boost::json::value(std::string_view{});
		return schema;
	}

	// What the editor reads of a texture_2d_desc (#1205): texture_desc reads its JSON itself, so the schema is written by
	// hand. "header" and "pixels" are custom values the texture window draws; the file format is unchanged.
	desc::type_schema texture_2d_schema(int version)
	{
		desc::type_schema schema;
		schema.name = "texture_2d_desc";
		schema.id = desc::schema_id(schema.name);
		schema.version = version;
		schema.kind = desc::schema_kind::desc;
		const auto add = [&schema](std::string name, desc::field_kind kind, std::string tooltip) -> desc::field_schema& {
			desc::field_schema& field = schema.fields.emplace_back();
			field.key = "/" + name;
			field.name = std::move(name);
			field.kind = kind;
			field.tooltip = std::move(tooltip);
			field.optional = true;
			return field;
		};
		add("name", desc::field_kind::string, "A name for the texture; the file's path is what refers to it").default_value =
			boost::json::value(std::string_view{});
		add("header", desc::field_kind::custom, "Sampling: wrap, min/mag filter, mip levels (only these apply to a 2D texture)")
			.editor_hidden = true;
		add("data", desc::field_kind::res_tag, "The picture file").filter = "png,jpg,jpeg,tga,bmp,pct,raw";
		add("pixels", desc::field_kind::custom, "Inline pixels (#1204)").read_only = true;
		return schema;
	}

	// The custom fields of texture_2d_schema: texture_desc reads and writes them as JSON.
	constexpr std::array<std::string_view, 2> k_texture_2d_codec_fields{ "header", "pixels" };

	// "gl" (default) or "null". A window without a GL surface selects null regardless.
	// Unknown values warn and fall through to the surface check.
	CFG_VAR_DEF_STRING(cfg_render_backend, "render/backend", "gl");

	// Wraps the backend in the validation decorator (rule violations go to the "rnd.validate" log category).
	// Over GL only in builds without NDEBUG; over null in every build.
	CFG_VAR_DEF_BOOL(cfg_render_validate, "render/validate", false);
	// Per-frame creation budgets of the validation; 0 leaves a budget unlimited.
	CFG_VAR_DEF_INT(cfg_validate_max_frame_buffers, "render/validate_max_frame_buffers", 0);
	CFG_VAR_DEF_INT(cfg_validate_max_programs, "render/validate_max_programs", 0);
	CFG_VAR_DEF_INT(cfg_validate_max_textures, "render/validate_max_textures", 0);

	// The placeholders of a texture slot without a texture (#1609), "#RRGGBB" or "#RRGGBBAA".
	CFG_VAR_DEF_STRING(cfg_texture_placeholder_loading, "render/texture_placeholder_loading", "#808080");
	CFG_VAR_DEF_STRING(cfg_texture_placeholder_failed, "render/texture_placeholder_failed", "#FF00FF");

	std::optional<std::array<std::uint8_t, 4>> parse_rgba(std::string_view text)
	{
		if (!text.starts_with('#') || (text.size() != 7 && text.size() != 9)) {
			return std::nullopt;
		}
		std::array<std::uint8_t, 4> rgba{ 0, 0, 0, 255 };
		for (std::size_t channel = 0; channel * 2 + 1 < text.size(); ++channel) {
			unsigned value = 0;
			const char* first = text.data() + 1 + channel * 2;
			const auto [end, error] = std::from_chars(first, first + 2, value, 16);
			if (error != std::errc{} || end != first + 2) {
				return std::nullopt;
			}
			rgba[channel] = static_cast<std::uint8_t>(value);
		}
		return rgba;
	}

	std::array<std::uint8_t, 4> placeholder_color(const std::string& configured, const char* key, std::array<std::uint8_t, 4> fallback)
	{
		if (const auto rgba = parse_rgba(configured)) {
			return *rgba;
		}
		egLOG_WARN("render", "{} '{}' is not #RRGGBB or #RRGGBBAA; the default is used", key, configured);
		return fallback;
	}

	// The texture uploads a frame may make (#1607); 0 is no limit.
	CFG_VAR_DEF_INT(cfg_texture_uploads_per_frame, "render/texture_uploads_per_frame", 8);
	CFG_VAR_DEF_INT(cfg_texture_upload_mb_per_frame, "render/texture_upload_mb_per_frame", 64);
	// The frames a runtime image may wait before it goes first, over its half of the limit (#1610); 0 never.
	CFG_VAR_DEF_INT(cfg_runtime_image_max_wait_frames, "render/runtime_image_max_wait_frames", 30);
	// The video memory budget of the textures (#1608); 512 from the US-65-G benchmark (#1612), 0 is no budget.
	CFG_VAR_DEF_INT(cfg_texture_budget_mb, "render/texture_budget_mb", 512);
	CFG_VAR_DEF_INT(cfg_texture_evict_grace_frames, "render/texture_evict_grace_frames", 2);
	// The video memory of the glyph atlas (#1653): as many whole pages as fit, at least one.
	CFG_VAR_DEF_INT(cfg_fonts_atlas_max_bytes, "fonts/atlas_max_bytes", 16 * 1024 * 1024);
	// A text whose em is below this many screen pixels in a view is not drawn there (EPIC-68 section 4.7).
	CFG_VAR_DEF_INT(cfg_fonts_text_min_px, "fonts/text_min_px", static_cast<int>(rnd::k_default_text_min_px));

	// Whether a task_system was there when text_services was made: its worker port may run on it until the services go.
	struct text_services_pin
	{
		bool task_system_at_init = false;
	};

	rnd::glyph_atlas_options glyph_atlas_options_from_cfg()
	{
		rnd::glyph_atlas_options options;
		const std::uint64_t page_bytes = static_cast<std::uint64_t>(options.page_size) * static_cast<std::uint64_t>(options.page_size);
		const int configured = *cfg_fonts_atlas_max_bytes;
		if (configured < 0 || static_cast<std::uint64_t>(configured) < page_bytes) {
			egLOG_WARN("fonts", "fonts/atlas_max_bytes {} is below one atlas page of {} bytes; one page is used", configured, page_bytes);
			options.max_bytes = page_bytes;
		} else {
			options.max_bytes = static_cast<std::uint64_t>(configured);
		}
		return options;
	}

	// The commands the renderer offers; they leave the registry with this holder.
	struct render_commands
	{
		cmd::registration capture;
		cmd::registration compare;
		cmd::registration textures;
		ds::memory_registration memory;
	};

	std::size_t budget_of(int configured)
	{
		return configured > 0 ? static_cast<std::size_t>(configured) : rnd::driver::validation::limits::unlimited;
	}

	rnd::driver::validation::limits validation_budget()
	{
		return { budget_of(*cfg_validate_max_frame_buffers), budget_of(*cfg_validate_max_programs), budget_of(*cfg_validate_max_textures) };
	}

	bool validation_wanted(bool null_backend)
	{
		if (!*cfg_render_validate) {
			return false;
		}
#ifdef NDEBUG
		if (!null_backend) {
			egLOG_WARN("render", "render/validate over the GL backend needs a build without NDEBUG; ignored");
			return false;
		}
#else
		(void)null_backend;
#endif
		return true;
	}
}

namespace {
	// A schema built in code has no blob layout, and a structure nesting it cannot bind its dynamic factory without one.
	// Its enumerations come first: without them a link's override of an enum field is not checked.
	template <class T>
	void register_structure(desc::desc_system& desc_sys, const char* name)
	{
		for (desc::enum_schema& enumeration : desc::schema_generator<T>::enums()) {
			desc_sys.schemas().add_enum(std::move(enumeration));
		}
		desc::type_schema schema = desc::schema_generator<T>::make(name, 1, desc::schema_kind::structure);
		desc::compute_layout(schema, &desc_sys.schemas());
		desc_sys.register_schema(std::move(schema));
	}

	template <class... T>
	void remove_structure_enums(desc::desc_system& desc_sys)
	{
		const auto remove_of = [&]<class S>() {
			for (const desc::enum_schema& enumeration : desc::schema_generator<S>::enums()) {
				desc_sys.schemas().remove_enum(enumeration.name);
			}
		};
		(remove_of.template operator()<T>(), ...);
	}
}

void engine::render::register_render_descs(desc::desc_system& desc_sys)
{
	desc_sys.register_desc<rnd::geometry_desc>("geometry_desc");
	// Version 2 may keep "vertices" and "indices" in the binary file next to the desc (EPIC-79): an older engine
	// refuses such a file instead of reading ranges as arrays. Arrays stay valid, so the step changes nothing.
	desc_sys.register_migration("geometry_desc", 1, "nothing: arrays stay valid, version 2 may also hold binary ranges",
		[](json::object&, desc::migration_context&) {});
	desc_sys.register_schema(geometry_schema(desc_sys.current_version("geometry_desc")));
	desc_sys.register_desc<rnd::texture_desc>("texture_desc");
	desc_sys.register_desc<rnd::texture_2d_desc>("texture_2d_desc");
	// A document (#1205): the editor opens a .txm.desc in the texture window.
	desc_sys.register_schema(texture_2d_schema(desc_sys.current_version("texture_2d_desc")));
	desc_sys.mark_document("texture_2d_desc", k_texture_2d_codec_fields);
	desc_sys.register_desc<rnd::texture_cubemap_desc>("texture_cubemap_desc");
	// A document: every field is on the schema, so the editor opens a .shader.desc as data. The structure of "backends"
	// (#1203) comes first: a document's nested schemas must be known when it is marked.
	desc_sys.register_schema(desc::schema_generator<rnd::shader_stage_sources>::make("shader_stage_sources", 1, desc::schema_kind::structure));
	desc_sys.register_schema(desc::schema_generator<rnd::shader_pass_entry>::make("shader_pass_entry", 1, desc::schema_kind::structure));
	desc_sys.register_document<rnd::shader_desc>("shader_desc");

	register_structure<rnd::pass_filter_desc>(desc_sys, "pass_filter_desc");
	register_structure<rnd::pass_shader_desc>(desc_sys, "pass_shader_desc");
	register_structure<rnd::pass_input_desc>(desc_sys, "pass_input_desc");
	register_structure<rnd::pass_blend_desc>(desc_sys, "pass_blend_desc");
	register_structure<rnd::pass_depth_desc>(desc_sys, "pass_depth_desc");
	register_structure<rnd::pass_state_desc>(desc_sys, "pass_state_desc");
	register_structure<rnd::pass_color_target_desc>(desc_sys, "pass_color_target_desc");
	register_structure<rnd::pass_depth_target_desc>(desc_sys, "pass_depth_target_desc");
	register_structure<rnd::pass_targets_desc>(desc_sys, "pass_targets_desc");
	// Documents: the editor opens a .pass.desc and a .pipeline.desc as data (#1628); `passes` is the one custom field, with its json_codec.
	desc_sys.register_document<rnd::pass_desc>("pass_desc");

	register_structure<rnd::pipeline_sampler_desc>(desc_sys, "pipeline_sampler_desc");
	register_structure<rnd::pipeline_target_desc>(desc_sys, "pipeline_target_desc");
	register_structure<rnd::pipeline_setting_desc>(desc_sys, "pipeline_setting_desc");
	register_structure<rnd::pass_view_condition_desc>(desc_sys, "pass_view_condition_desc");
	register_structure<rnd::pass_setting_condition_desc>(desc_sys, "pass_setting_condition_desc");
	register_structure<rnd::pass_when_desc>(desc_sys, "pass_when_desc");
	desc_sys.register_document<rnd::pipeline_desc>("pipeline_desc");
	// A document: the editor opens a .font.desc as data. Read with or without the font library; loaded only with it (#1652).
	desc_sys.register_document<rnd::font_desc>("font_desc");
}

void engine::render::unregister_render_descs(desc::desc_system& desc_sys)
{
	desc_sys.unregister_desc("font_desc");
	desc_sys.unregister_desc("pipeline_desc");
	desc_sys.unregister_desc("pass_when_desc");
	desc_sys.unregister_desc("pass_setting_condition_desc");
	desc_sys.unregister_desc("pass_view_condition_desc");
	desc_sys.unregister_desc("pipeline_setting_desc");
	desc_sys.unregister_desc("pipeline_target_desc");
	desc_sys.unregister_desc("pipeline_sampler_desc");

	desc_sys.unregister_desc("pass_desc");
	desc_sys.unregister_desc("pass_targets_desc");
	desc_sys.unregister_desc("pass_depth_target_desc");
	desc_sys.unregister_desc("pass_color_target_desc");
	desc_sys.unregister_desc("pass_state_desc");
	desc_sys.unregister_desc("pass_depth_desc");
	desc_sys.unregister_desc("pass_blend_desc");
	desc_sys.unregister_desc("pass_input_desc");
	desc_sys.unregister_desc("pass_shader_desc");
	desc_sys.unregister_desc("pass_filter_desc");
	remove_structure_enums<rnd::pass_filter_desc, rnd::pass_shader_desc, rnd::pass_input_desc, rnd::pass_blend_desc,
		rnd::pass_depth_desc, rnd::pass_state_desc, rnd::pass_color_target_desc, rnd::pass_depth_target_desc,
		rnd::pass_targets_desc, rnd::pipeline_sampler_desc, rnd::pipeline_target_desc, rnd::pass_view_condition_desc,
		rnd::pass_setting_condition_desc,
		rnd::pass_when_desc>(desc_sys);

	desc_sys.unregister_desc("shader_desc");
	desc_sys.unregister_desc("shader_pass_entry");
	desc_sys.unregister_desc("shader_stage_sources");
	desc_sys.unregister_desc("texture_cubemap_desc");
	desc_sys.unregister_desc("texture_2d_desc");
	desc_sys.unregister_desc("texture_desc");
	desc_sys.unregister_migrations("geometry_desc");
	desc_sys.unregister_desc("geometry_desc");
}

namespace {
	void init_render(ds::app_data_storage& data, std::unique_ptr<rnd::driver::swapchain_interface> backend, bool null_backend);
}

void engine::render::render_init(ds::app_data_storage& data)
{
	auto& window_system = data.require<wnd::window_system>();
	const auto window = window_system.get_active_window();
	rnd::driver::gl_surface* surface = window ? window->gl_surface_ptr() : nullptr;
	const std::string& backend = *cfg_render_backend;
	if (backend != "gl" && backend != "null") {
		egLOG_WARN("render", "Unknown render/backend '{}', expected 'gl' or 'null'", backend);
	}
	const bool use_null = backend == "null" || !surface;
	if (use_null) {
		if (backend == "null") {
			egLOG_INFO("render", "Render backend: null (render/backend = null)");
		} else {
			egLOG_WARN("render", "render/backend is gl but the window has no GL surface; falling back to the null backend");
		}
	}
	std::unique_ptr<rnd::driver::swapchain_interface> chosen;
	if (use_null) {
		chosen = std::make_unique<rnd::driver::null::swapchain>();
	} else {
		chosen = std::make_unique<rnd::driver::gl::swapchain>(*surface);
	}
	init_render(data, std::move(chosen), use_null);
}

void engine::render::render_init_with_backend(ds::app_data_storage& data, std::unique_ptr<rnd::driver::swapchain_interface> backend)
{
	ASSERT_MSG(backend, "render_init_with_backend: a backend swapchain is required");
	init_render(data, std::move(backend), true);
}

namespace {
// Here, not where it is read: a variable of a function is gone before cfg::warn_unused_layers looks for typos.
CFG_VAR_DEF_STRING(cfg_default_pipeline, "render/default_pipeline", "");

res::tag project_pipeline_of(ds::app_data_storage& data)
{
	const std::string manifest = data.has_value<prj::project_context>() ? data.require<prj::project_context>().default_pipeline : std::string{};
	return rnd::default_pipeline_of(*cfg_default_pipeline, manifest);
}

void init_render(ds::app_data_storage& data, std::unique_ptr<rnd::driver::swapchain_interface> backend, bool null_backend)
{
	auto& desc_sys = data.require<desc::desc_system>();
	auto& res_sys = data.require<res::resource_system>();
	// Destroyed in render_term after the render system, before the window (core shutdown).
	rnd::driver::swapchain_interface* swapchain_ptr = nullptr;
	if (validation_wanted(null_backend)) {
		egLOG_INFO("render", "Render validation is on (render/validate)");
		swapchain_ptr = &data.construct<rnd::driver::swapchain_interface, rnd::driver::validation::swapchain>(std::move(backend), validation_budget());
	} else {
		swapchain_ptr = &data.attach<rnd::driver::swapchain_interface>(std::shared_ptr<rnd::driver::swapchain_interface>(std::move(backend)));
	}
	auto& swapchain = *swapchain_ptr;
	auto& render_system = data.construct<rnd::render_system>(swapchain.create_driver(), desc_sys, res_sys);
	if (data.has_value<ds::frame_metrics>()) {
		render_system.set_metrics(&data.require<ds::frame_metrics>());
	}
	// Per-frame render data shared by the extract and render stages; reset at the end of each frame.
	data.construct<rnd::frame_context>();
	engine::render::register_render_descs(desc_sys);
	res_sys.registrate_adapter<rnd::geometry_desc_adapter>(rnd::geometry_desc_adapter::INFO, std::ref(res_sys),
		std::ref(desc_sys));
	res_sys.registrate_adapter<rnd::pass_desc_adapter>(rnd::pass_desc_adapter::INFO, std::ref(res_sys),
		std::ref(desc_sys));
	res_sys.registrate_adapter<rnd::pipeline_desc_adapter>(rnd::pipeline_desc_adapter::INFO, std::ref(res_sys),
		std::ref(desc_sys));
	rnd::set_project_bloom(data.has_value<prj::project_context>() ? data.require<prj::project_context>().bloom : std::nullopt);
	// The frame is the default pipeline's (EPIC-85, #1620); it and its passes are engine files, read once here.
	const auto pipeline = res_sys.require_sync<rnd::pipeline_desc>(res_sys.engine_file("pipelines/default.pipeline.desc"));
	(void)pipeline.get_sync();
	const std::vector<std::string> pipeline_problems = render_system.set_pipeline(rnd::compile_pipeline(res_sys, desc_sys, pipeline));
	ASSERT_MSG(pipeline_problems.empty(), "the default render pipeline has problems (see the log): the frame draws no pipeline pass");
	{
		// Loaded now and built by set_default_pipeline, so that the first frame draws with it.
		const res::tag project = project_pipeline_of(data);
		const res::tag file = rnd::resolve_pass_tag(res_sys, project);
		const auto held = project.is_valid() ? res_sys.require_sync<rnd::pipeline_desc>(file) : res::res_handle<rnd::pipeline_desc>{};
		render_system.set_default_pipeline(project);
	}
	render_system.set_material_compiler(rnd::make_default_material_compiler());
	render_system.get_texture_manager().set_upload_limits(static_cast<std::uint32_t>(std::max(*cfg_texture_uploads_per_frame, 0)),
		static_cast<std::uint64_t>(std::max(*cfg_texture_upload_mb_per_frame, 0)) * 1024u * 1024u);
	render_system.get_texture_manager().set_runtime_image_max_wait(static_cast<std::uint32_t>(std::max(*cfg_runtime_image_max_wait_frames, 0)));
	if (data.has_value<ds::task_system>()) {
		render_system.get_texture_manager().set_decode_tasks(&data.require<ds::task_system>());
	}
	render_system.get_texture_manager().set_texture_budget(static_cast<std::uint64_t>(std::max(*cfg_texture_budget_mb, 0)) * 1024u * 1024u,
		static_cast<std::uint32_t>(std::max(*cfg_texture_evict_grace_frames, 1)));
	if (data.has_value<ds::task_system>()) rnd::variant_access::set_task_system(render_system.get_texture_manager(), &data.require<ds::task_system>());
	render_system.get_texture_manager().set_placeholder_colors(
		placeholder_color(*cfg_texture_placeholder_loading, "render/texture_placeholder_loading", { 128, 128, 128, 255 }),
		placeholder_color(*cfg_texture_placeholder_failed, "render/texture_placeholder_failed", { 255, 0, 255, 255 }));
	auto& glyph_pages = data.construct<rnd::glyph_atlas_gpu_pages>(render_system.get_texture_manager());
	data.construct<text_services_pin>().task_system_at_init = data.has_value<ds::task_system>();
	auto& text = data.construct<rnd::text_services>(res_sys, rnd::k_layout_cache_entries, glyph_atlas_options_from_cfg(), glyph_pages.ports());
	text.set_min_pixels(static_cast<float>(*cfg_fonts_text_min_px));
	// Views are named by their owners (the editor registers "scene" and "game"); the command is there for the
	// game without an editor too.
	auto& capture = data.construct<rnd::capture_service>(*render_system.get_driver());
	auto& commands = data.construct<render_commands>();
	if (data.has_value<cmd::command_registry>()) {
		commands.capture = rnd::register_capture_commands(data.require<cmd::command_registry>(), capture);
		commands.compare = rnd::register_capture_compare_command(data.require<cmd::command_registry>(), capture, res_sys);
		commands.textures = rnd::register_texture_commands(data.require<cmd::command_registry>(), render_system.get_texture_manager());
	}
	if (data.has_value<res::resource_sizes>()) {
		data.require<res::resource_sizes>().add(&rnd::size_of_render_resource);
	}
	if (data.has_value<ds::frame_metrics>()) {
		commands.memory = data.require<ds::frame_metrics>().memory().add("render",
			[&render_system](ds::memory_rows& rows) { render_system.report_memory(rows); });
	}
}
}

void engine::render::render_term(ds::app_data_storage& data)
{
	auto& desc_sys = data.require<desc::desc_system>();
	auto& res_sys = data.require<res::resource_system>();
	res_sys.unregistrate_adapter(rnd::pipeline_desc_adapter::INFO);
	res_sys.unregistrate_adapter(rnd::pass_desc_adapter::INFO);
	res_sys.unregistrate_adapter(rnd::geometry_desc_adapter::INFO);
	unregister_render_descs(desc_sys);

	data.destruct<render_commands>();
	data.destruct<rnd::capture_service>();
	ASSERT_MSG(!data.require<text_services_pin>().task_system_at_init || data.has_value<ds::task_system>(),
		"render_term: the task_system went before text_services, whose worker port runs on it");
	data.destruct<rnd::text_services>();
	data.destruct<text_services_pin>();
	// After the atlas that uploads to them, before the texture manager of render_system.
	data.destruct<rnd::glyph_atlas_gpu_pages>();
	data.destruct<rnd::frame_context>();
	data.destruct<rnd::render_system>();
	data.destruct<rnd::driver::swapchain_interface>();
}