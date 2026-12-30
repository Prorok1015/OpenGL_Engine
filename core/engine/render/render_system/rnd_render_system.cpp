#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_view_content.h>
#include <snk/render/rnd_view_order.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_material_groups.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_per_draw_data.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_sky_light.h>
#include <snk/render/rnd_sky_mirror.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include "rnd_frame_stream_buffer.h"
#include "geom/rnd_geom_manager.h"
#include "passes/rnd_frame_upload_pass.h"
#include "passes/rnd_pipeline_primitives.h"
#include "pipeline/rnd_pipeline_library.h"
#include "pipeline/rnd_pipeline_runtime.h"
#include "shader/rnd_shader_manager.h"
#include "texture/rnd_texture_2d_desc.h"
#include "texture/rnd_texture_cubemap_desc.h"
#include "texture/rnd_texture_variant.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/eng_profiler.h>
#include <snk/image/img_downscale.h>
#include <snk/image/img_ktx2.h>
#include <snk/resource/resources/res_compressed_picture.h>
#include "rnd_gpu_profiler.h"
#include "rnd_pass_times.h"
#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
	// The renderer as the passes of one frame see it: every call goes to the manager that owns the thing, the
	// passes never get the managers themselves.
	class frame_render_context final : public rnd::render_context
	{
	public:
		frame_render_context(rnd::frame_context& frame, rnd::texture_manager& textures, rnd::render_targets::registry& targets, rnd::ShaderManager& shaders,
			rnd::geom_manager& geometry, rnd::per_draw_data& draw_data, rnd::material_groups& materials,
			rnd::material_instance_cache& instances, const rnd::skinning_manager* skins)
			: m_frame(frame), m_textures(textures), m_targets(targets), m_shaders(shaders), m_geometry(geometry), m_draw_data(draw_data), m_materials(materials), m_instances(instances), m_skins(skins)
		{}

		std::span<rnd::render_packet_t> packets() override
		{
			if (m_group) {
				return *m_group;
			}
			if (!m_frame.data.has_value<std::pmr::vector<rnd::render_packet_t>>()) {
				return {};
			}
			return m_frame.data.require<std::pmr::vector<rnd::render_packet_t>>();
		}

		// From now on the passes see only `group`; use_all_packets() gives the whole frame back.
		void use_group(std::span<rnd::render_packet_t> group) { m_group = group; }
		void use_all_packets() { m_group.reset(); }

		rnd::driver::texture_handle find_texture(const res::tag& tag) const override { return m_textures.binding(m_textures.id_of(tag)).handle; }

		rnd::driver::texture_handle texture(rnd::texture_id id) const override { return m_textures.binding(id).handle; }

		rnd::driver::texture_handle ensure_render_target(const res::tag& tag, glm::ivec2 size,
			rnd::driver::texture_header::TYPE format, rnd::driver::texture_usage usage, const rnd::render_targets::sampling& params) override
		{
			return m_targets.resolve(m_targets.ensure(m_textures, tag, size, format, usage, params));
		}

		rnd::driver::vertex_array_interface* geometry(const res::tag& tag) override { return m_geometry.require_geometry(tag); }
		bool draw_fits(const res::tag& tag, std::uint32_t count, std::uint32_t base_vertex, std::uint32_t base_index) override
		{
			return m_geometry.draw_fits(tag, count, base_vertex, base_index);
		}

		rnd::shader_config_cache& variants() override { return m_shaders.variants(); }
		rnd::driver::shader_interface* program(rnd::variant_id variant) override { return m_shaders.program(variant); }
		const rnd::set_layouts& layouts() const override { return m_shaders.layouts(); }

		void write_view(const rnd::global_params& view) override
		{
			rnd::global_params written = view;
			written.linear_view = m_materials.linear() ? 1.f : 0.f;
			m_shaders.update_global_uniform(written);
		}
		void write_lights(const rnd::lights_params& lights) override { m_shaders.update_global_sun(lights); }
		void bind_frame() override { m_shaders.bind_frame(); }
		void write_shadow(const rnd::shadow_params& shadow, rnd::driver::texture_handle map) override { m_shaders.set_shadow(shadow, map); }

		const rnd::compiled_material& material(rnd::material_instance_id id) const override { return m_instances.get(id); }
		void bind_material(rnd::material_instance_id id) override { m_materials.bind(m_instances.get(id)); }

		void upload_objects(std::span<const rnd::object_data> objects, std::span<const glm::mat4> bones) override { m_draw_data.upload(objects, bones); }
		void bind_object(std::uint32_t index, const res::tag& skin) override { m_draw_data.bind_object(index, skin, m_skins); }

	private:
		std::optional<std::span<rnd::render_packet_t>> m_group;
		rnd::frame_context& m_frame;
		rnd::texture_manager& m_textures;
		rnd::render_targets::registry& m_targets;
		rnd::ShaderManager& m_shaders;
		rnd::geom_manager& m_geometry;
		rnd::per_draw_data& m_draw_data;
		rnd::material_groups& m_materials;
		rnd::material_instance_cache& m_instances;
		const rnd::skinning_manager* m_skins;
	};
}

namespace {

	// The pixels of a decoded picture as a driver takes them: rows one after another without padding, in a format of
	// exactly as many channels as the picture has. `data` is the picture's own, or `converted` when it had to be made.
	struct upload_pixels
	{
		rnd::driver::texture_header::TYPE format = rnd::driver::texture_header::TYPE::RGBA8;
		uint32_t width = 0;
		uint32_t height = 0;
		const unsigned char* data = nullptr;
		std::vector<unsigned char> converted;
	};

	// None for a picture a driver cannot be given: the format must say how many bytes a pixel has, or the driver reads
	// past the picture (#926). Two channels (grey and alpha) have no format here and become four.
	std::optional<upload_pixels> pixels_of(const res::picture_resource& picture)
	{
		if (picture.size().x <= 0 || picture.size().y <= 0 || picture.data() == nullptr) return std::nullopt;
		upload_pixels out;
		out.width = static_cast<uint32_t>(picture.size().x);
		out.height = static_cast<uint32_t>(picture.size().y);
		out.data = picture.data();
		switch (picture.channels()) {
		case 1: out.format = rnd::driver::texture_header::TYPE::R8; return out;
		case 3: out.format = rnd::driver::texture_header::TYPE::RGB8; return out;
		case 4: out.format = rnd::driver::texture_header::TYPE::RGBA8; return out;
		case 2: {
			const std::size_t count = static_cast<std::size_t>(out.width) * out.height;
			out.converted.resize(count * 4);
			for (std::size_t i = 0; i < count; ++i) {
				const unsigned char grey = picture.data()[i * 2];
				out.converted[i * 4 + 0] = grey;
				out.converted[i * 4 + 1] = grey;
				out.converted[i * 4 + 2] = grey;
				out.converted[i * 4 + 3] = picture.data()[i * 2 + 1];
			}
			out.format = rnd::driver::texture_header::TYPE::RGBA8;
			out.data = out.converted.data();
			return out;
		}
		default: return std::nullopt;
		}
	}

	// What pixels_of tests, without the copy it makes for two channels: the worker of a variant makes that one.
	bool has_pixels(const res::picture_resource& picture)
	{
		return picture.size().x > 0 && picture.size().y > 0 && picture.data() != nullptr && picture.channels() >= 1 && picture.channels() <= 4;
	}

	uint32_t full_mip_chain(uint32_t width, uint32_t height)
	{
		uint32_t levels = 1;
		for (uint32_t side = std::max(width, height); side > 1; side /= 2) ++levels;
		return levels;
	}

	// The file says how the texture is sampled; what it is made of comes from the pixels alone. A type, a depth or a layer
	// count from the file would make the driver read that many pictures out of the one buffer (#926).
	rnd::driver::texture_owner upload_2d(rnd::driver::driver_interface& drv, rnd::driver::texture_header header, const upload_pixels& pixels)
	{
		header.type = rnd::driver::TEXTURE_TYPE::TEXTURE_2D;
		header.usage = rnd::driver::texture_usage::sampled; // the desc file may say none or a render target: a loaded texture is only sampled
		header.data.extent = rnd::driver::texture_header::texture_extent{ .width = pixels.width, .height = pixels.height };
		header.data.format = pixels.format;
		header.data.mip_levels = std::clamp<uint32_t>(header.data.mip_levels, 1, full_mip_chain(pixels.width, pixels.height));
		header.data.initial_data = pixels.data;
		return rnd::driver::make_texture(drv, header);
	}

	// The levels of a compressed picture from `first_level` on, as many as the file asks for: none can be made of the others here.
	rnd::driver::texture_owner upload_blocks(rnd::driver::driver_interface& drv, rnd::driver::texture_header header, const img::block_image& blocks,
		std::uint32_t first_level)
	{
		const auto available = static_cast<std::uint32_t>(blocks.levels.size());
		if (first_level >= available) return {};
		header.type = rnd::driver::TEXTURE_TYPE::TEXTURE_2D;
		header.usage = rnd::driver::texture_usage::sampled;
		header.data.extent = rnd::driver::texture_header::texture_extent{ .width = img::mip_side(blocks.width, first_level),
			.height = img::mip_side(blocks.height, first_level) };
		header.data.format = blocks.format == img::block_format::bc5 ? rnd::driver::texture_header::TYPE::BC5 : rnd::driver::texture_header::TYPE::BC7;
		header.data.mip_levels = std::clamp<uint32_t>(header.data.mip_levels, 1, available - first_level);
		header.data.initial_data = nullptr;
		rnd::driver::texture_owner texture = rnd::driver::make_texture(drv, header);
		for (std::uint32_t level = 0; level < header.data.mip_levels; ++level) {
			drv.update_texture(texture.handle(), blocks.levels[first_level + level].data(),
				rnd::driver::texture_region{ .width = img::mip_side(blocks.width, first_level + level),
					.height = img::mip_side(blocks.height, first_level + level), .level = level });
		}
		return texture;
	}

	void warn_once(std::unordered_set<std::string>& told, const res::tag& texture, std::string_view why)
	{
		if (!told.emplace(texture.view()).second) return;
		egLOG_WARN("render/texture", "texture '{}' is not loaded: {}", texture.view(), why);
	}

}

struct rnd::render_system::pipeline_parts
{
	pipeline_parts(desc::desc_system& descs, res::resource_system& resources, material_instance_cache& instances,
		material_groups& groups, texture_manager& textures)
		: instances(instances)
		, resources(resources)
		, targets(textures)
		, library(resources, descs, registry, stream, [this](const compiled_pipeline& pipeline) { add_modes(pipeline); })
	{
		// The z-prepass's program, for a material whose shader declares no "depth_only" of its own (#1620).
		fallbacks.emplace("depth_only", shader_config::shader_program_data::build()
			.set_vertex_shader(resources.engine_file("shaders/z_prepass.vert"))
			.set_fragment_shader(resources.engine_file("shaders/z_prepass.frag")));
		types.push_back(registry.add_engine_type(make_draw_pass_type(descs, resources, fallbacks, instances,
			[&groups, &textures](const compiled_material& material, texture_id sampler0) {
				groups.bind(material, sampler0, textures.binding_or_placeholder(sampler0));
			}, stream)));
		types.push_back(registry.add_engine_type(make_fullscreen_pass_type(descs, resources)));
		types.push_back(registry.add_engine_type(make_debug_lines_pass_type(descs, resources)));
		types.push_back(registry.add_engine_type(make_clear_pass_type()));
		types.push_back(registry.add_engine_type(make_composite_pass_type(descs, resources)));
		registry.set_before_remove([this](std::string_view type) {
			ASSERT_MSG(!registry.running(), "pass type '{}' goes while a frame is drawn or a pipeline is built", type);
			library.drop_type(type);
			if (runtime && runtime->drop_passes(type)) {
				++replaced;
			}
		});
	}

	// The engine's types go after the library and the runtime.
	~pipeline_parts() { registry.set_before_remove({}); }

	// The `shader_pass` modes the passes of `pipeline` that run name, each once, in pass order.
	static std::vector<std::string> mode_names(const compiled_pipeline& pipeline)
	{
		std::vector<std::string> names;
		for (const compiled_pipeline_pass& pass : pipeline.passes) {
			const auto& shader = pass.pass.shader;
			if (!pass.enabled || !shader || shader->source != pass_shader_source::shader_pass) {
				continue;
			}
			const std::string name = shader->shader_pass.value_or(std::string{});
			if (std::ranges::find(names, name) == names.end()) {
				names.push_back(name);
			}
		}
		return names;
	}

	// The modes of the engine's own pipelines that have no program in `fallbacks` on purpose: only the shaders can say what
	// they draw there (`ui`: one premultiplied output; `additive`: what a draw adds to the picture).
	static bool is_declared_by_shaders(std::string_view mode)
	{
		return mode == "ui" || mode == "additive";
	}

	// A mode keeps its index while the renderer lives, since the draw passes of every built pipeline hold theirs: the list
	// only grows, by the distinct names met. Before the passes of `pipeline` are made.
	void add_modes(const compiled_pipeline& pipeline)
	{
		for (const std::string& name : mode_names(pipeline)) {
			if (std::ranges::find(modes, name, &shader_pass_mode::name) != modes.end()) {
				continue;
			}
			shader_pass_mode& mode = modes.emplace_back();
			mode.name = name;
			if (const auto fallback = fallbacks.find(name); fallback != fallbacks.end()) {
				mode.fallback = fallback->second;
			} else if (!is_declared_by_shaders(name)) {
				// Fine when the shaders declare it; a misspelt mode would otherwise only show as an empty pass.
				const auto first = std::ranges::find_if(pipeline.passes, [&name](const compiled_pipeline_pass& pass) {
					return pass.enabled && pass.pass.shader && pass.pass.shader->shader_pass == name;
				});
				egLOG_WARN("render", "pipeline {}: the engine has no program for the shader_pass mode '{}' of pass '{}': it draws only the "
					"materials whose shader declares the mode", pipeline.source.view(), name,
					first == pipeline.passes.end() ? std::string{} : first->name);
			}
		}
		instances.set_pass_modes(modes);
	}

	void refresh_live_modes()
	{
		std::vector<bool> live(modes.size(), false);
		bool sorted = false;
		const auto mark = [&](const pipeline_runtime& built) {
			sorted = sorted || built.pipeline().sorts_by_hierarchy();
			for (const std::string& name : mode_names(built.pipeline())) {
				const auto found = std::ranges::find(modes, name, &shader_pass_mode::name);
				if (found != modes.end()) {
					live[static_cast<std::size_t>(found - modes.begin())] = true;
				}
			}
		};
		if (runtime) {
			mark(*runtime);
		}
		library.for_each_runtime([&](const res::tag&, pipeline_runtime& built) { mark(built); });
		instances.set_live_pass_modes(std::move(live));
		hierarchy_order = sorted;
		seen_generation = library.generation();
	}

	void append_mode_warnings(const res::tag& tag, const compiled_pipeline& pipeline, std::vector<pipeline_problem>& out) const
	{
		for (std::size_t i = 0; i < pipeline.passes.size(); ++i) {
			const compiled_pipeline_pass& pass = pipeline.passes[i];
			const auto& shader = pass.pass.shader;
			if (!pass.enabled || !shader || shader->source != pass_shader_source::shader_pass) {
				continue;
			}
			const std::string name = shader->shader_pass.value_or(std::string{});
			// The runs of a repeated pass are one place of the file.
			const auto earlier = pipeline.passes.begin() + static_cast<std::ptrdiff_t>(i);
			if (fallbacks.contains(name) || is_declared_by_shaders(name)
				|| std::ranges::find(pipeline.passes.begin(), earlier, pass.pointer, &compiled_pipeline_pass::pointer) != earlier) {
				continue;
			}
			pipeline_problem& warning = out.emplace_back();
			warning.scope = tag;
			warning.code = std::string(k_mode_without_program_code);
			warning.json_pointer = pass.pointer + "/shader/shader_pass";
			warning.message = std::format("the engine has no program for the mode '{}' of pass '{}': it draws only the materials whose "
				"shader declares the mode", name, pass.name);
		}
	}

	struct live_pipeline
	{
		res::tag file;
		res::tag copy;
		std::string key;
	};

	// The same for two tags of one file: its ID when the asset index knows it, else the path without "." and "//".
	std::string file_key(const res::tag& tag) const
	{
		if (const std::optional<res::asset_id> id = resources.asset_id_of(tag)) {
			return res::to_text(*id);
		}
		return std::format("{}://{}", tag.protocol(), fs_paths::generic_utf8_of(fs_paths::path_from_utf8(tag.relative()).lexically_normal()));
	}

	// By the tag the copy was set with first: the file may have been renamed, deleted or given an ID since.
	const live_pipeline* live_of(const res::tag& file) const
	{
		auto found = std::ranges::find(live, file, &live_pipeline::file);
		if (found == live.end()) {
			found = std::ranges::find(live, file_key(file), &live_pipeline::key);
		}
		return found == live.end() ? nullptr : &*found;
	}

	// The keys and the kept answers hold for one state of the asset index.
	void follow_asset_index()
	{
		if (const std::uint64_t epoch = resources.asset_index_epoch(); epoch != live_index_epoch) {
			live_index_epoch = epoch;
			for (live_pipeline& shadow : live) {
				shadow.key = file_key(shadow.file);
			}
			live_by_asked.clear();
		}
	}

	// The copy that stands for the tag a view asks with, or an empty one. The answer is kept, so a frame allocates nothing.
	const res::tag& live_copy_of(const res::tag& asked)
	{
		follow_asset_index();
		auto found = live_by_asked.find(asked);
		if (found == live_by_asked.end()) {
			const live_pipeline* shadow = live_of(asked);
			found = live_by_asked.emplace(asked, shadow ? shadow->copy : res::tag{}).first;
		}
		return found->second;
	}

	// The runtime of a pipeline a view names: its live copy's when that has one. Both are asked for, so both are held.
	pipeline_runtime* built_of(const res::tag& file)
	{
		pipeline_runtime* built = library.find(file);
		if (!live.empty()) {
			if (const res::tag& copy = live_copy_of(file); copy.is_valid()) {
				if (pipeline_runtime* edited = library.find(copy)) {
					return edited;
				}
			}
		}
		return built;
	}

	// What draws a view whose camera names `own`: its pipeline, else the project's, else the one of set_pipeline; null
	// when none of them built.
	pipeline_runtime* runtime_of(const res::tag& own)
	{
		// The first ask builds it, during extraction too.
		const pipeline_pass_registry::running_scope building(registry);
		if (own.is_valid()) {
			if (pipeline_runtime* built = built_of(own)) {
				return built;
			}
		}
		if (project.is_valid()) {
			if (pipeline_runtime* built = built_of(project)) {
				return built;
			}
		}
		return runtime.get();
	}

	struct content_source final : view_content
	{
		content_source(pipeline_parts& parts, geom_manager& geometries, const ShaderManager& shaders)
			: m_parts(parts), m_geometries(geometries), m_shaders(shaders) {}

		std::uint64_t geometry(const res::tag& tag) override { return tag.is_valid() ? m_geometries.version_of(tag) : 0; }
		std::uint64_t pipeline(const res::tag& tag) override
		{
			(void)m_parts.runtime_of(tag);
			return m_parts.library.generation() + m_parts.replaced;
		}
		std::uint64_t shader_files() const override { return m_shaders.file_changes(); }

	private:
		pipeline_parts& m_parts;
		geom_manager& m_geometries;
		const ShaderManager& m_shaders;
	};

	std::optional<content_source> content;
	// Times set_pipeline or set_default_pipeline put another pipeline behind the cameras that name none.
	std::uint64_t replaced = 0;
	// runtime_of without asking the library for anything.
	const compiled_pipeline* built_pipeline(const res::tag& own) const
	{
		for (const res::tag* tag : { &own, &project }) {
			if (const pipeline_runtime* built = tag->is_valid() ? library.built(*tag) : nullptr) {
				return &built->pipeline();
			}
		}
		return runtime ? &runtime->pipeline() : nullptr;
	}

	// Declared before the registrations and the runtimes, which refer to them.
	material_instance_cache& instances;
	res::resource_system& resources;
	std::vector<live_pipeline> live;
	std::unordered_map<res::tag, res::tag> live_by_asked;
	std::uint64_t live_index_epoch = 0;
	rnd::sky_lights skies;
	std::optional<rnd::sky_mirrors> mirrors;
	std::vector<shader_pass_mode> modes;
	shader_pass_fallbacks fallbacks;
	frame_stream_buffer stream;
	pipeline_pass_registry registry;
	std::vector<pass_type_registration> types;
	frame_upload_pass upload;
	// The temporary targets of the views; kept when the pipeline is replaced.
	target_pool targets;
	// Null while no pipeline is set (a test's bare render system) and after one that failed: then no pipeline pass runs.
	std::unique_ptr<pipeline_runtime> runtime;
	res::tag project;
	pipeline_library library;
	std::uint64_t seen_generation = 0;
	std::uint64_t seen_shader_files = 0;
	// Whether a built pipeline sorts its draws by hierarchy: the extractors then give each draw its place.
	bool hierarchy_order = false;
	std::optional<pass_times> times;
	ds::frame_metrics* metrics = nullptr;
};

rnd::render_system::render_system(std::unique_ptr<rnd::driver::driver_interface> driver, desc::desc_system& d, res::resource_system& res_sys)
	: drv(std::move(driver))
	, m_textures(std::make_unique<rnd::texture_manager>(drv.get(), d, res_sys))
	, m_targets(std::make_unique<rnd::render_targets::registry>(*drv))
	, m_shaders(std::make_unique<rnd::ShaderManager>(drv.get(), res_sys))
	, m_geometry(std::make_unique<rnd::geom_manager>(drv.get(), res_sys))
	, m_draw_data(std::make_unique<rnd::per_draw_data>(*drv))
	, m_materials(std::make_unique<rnd::material_groups>(*drv, *m_textures))
	, m_instances(std::make_unique<rnd::material_instance_cache>(m_shaders->variants(), *m_textures, &res_sys))
	, m_pipeline(std::make_unique<pipeline_parts>(d, res_sys, *m_instances, *m_materials, *m_textures))
{
	m_pipeline->times.emplace(*drv);
	m_pipeline->mirrors.emplace(*drv, res_sys);
	m_instances->set_object_params(&m_shaders->object_params());
	auto& texture_manager = *m_textures;
	// A loader that gives nothing is asked again every frame: what it could not load is said once.
	const auto told = std::make_shared<std::unordered_set<std::string>>();
	texture_manager.register_loader("texture_2d_desc", [told](driver::driver_interface* drv, const rnd::texture_desc& desc) -> rnd::driver::texture_owner {
		const rnd::texture_2d_desc& tex_2d_desc = static_cast<const rnd::texture_2d_desc&>(desc);
		if (const auto& own = tex_2d_desc.get_inline_pixels()) {
			// Checked when the desc was read: the bytes are exactly width x height pixels of the format (#1204). The file
			// holds its top row first, as a PNG does; a decoded picture (pct_adapter) is uploaded bottom row first.
			upload_pixels pixels;
			pixels.format = own->format;
			pixels.width = own->width;
			pixels.height = own->height;
			const std::size_t row = own->bytes.size() / own->height;
			pixels.converted.reserve(own->bytes.size());
			for (uint32_t y = own->height; y-- > 0;) {
				const auto first = own->bytes.begin() + static_cast<std::ptrdiff_t>(y * row);
				pixels.converted.insert(pixels.converted.end(), first, first + static_cast<std::ptrdiff_t>(row));
			}
			pixels.data = pixels.converted.data();
			return upload_2d(*drv, desc.get_header(), pixels);
		}
		auto picture_handle = tex_2d_desc.get_picture_handle();
		if (!picture_handle.is_ready()) {
			// Still loading in the background: the texture manager asks again next frame.
			if (picture_handle.has_error()) {
				egLOG_WARN("render/texture", "Failed to load texture: picture resource of {0} failed to load", tex_2d_desc.get_tag().view());
			}
			return {};
		}
		auto picture = picture_handle.get();
		if (const auto* compressed = dynamic_cast<const res::compressed_picture*>(picture.get())) {
			return upload_blocks(*drv, desc.get_header(), *compressed->image(), 0);
		}
		const std::optional<upload_pixels> pixels = pixels_of(*picture);
		if (!pixels) {
			warn_once(*told, desc.get_tag(), "its picture has no pixels the driver takes (1 to 4 channels, a size above zero)");
			return {};
		}
		return upload_2d(*drv, desc.get_header(), *pixels);
	});

	rnd::variant_access::register_loader(texture_manager, "texture_2d_desc",
		[told](const res::res_handle<rnd::texture_desc>& handle, std::uint32_t max_side) -> rnd::variant_plan {
			const rnd::texture_desc& desc = *handle;
			const rnd::texture_2d_desc& tex_2d_desc = static_cast<const rnd::texture_2d_desc&>(desc);
			rnd::variant_plan plan;
			const auto shrink = [max_side](const upload_pixels& pixels, img::row_order input) -> std::optional<rnd::variant_image> {
				const int channels = pixels.format == rnd::driver::texture_header::TYPE::R8 ? 1 : pixels.format == rnd::driver::texture_header::TYPE::RGB8 ? 3 : 4;
				rnd::variant_image out;
				out.format = pixels.format;
				int width = 0;
				int height = 0;
				const std::size_t size = static_cast<std::size_t>(pixels.width) * pixels.height * channels;
				if (!img::downscale_box(std::span<const unsigned char>(pixels.data, size), static_cast<int>(pixels.width), static_cast<int>(pixels.height),
						channels, input, static_cast<int>(max_side), img::row_order::bottom_first, out.bytes, width, height)) {
					return std::nullopt;
				}
				out.width = static_cast<std::uint32_t>(width);
				out.height = static_cast<std::uint32_t>(height);
				return out;
			};
			if (tex_2d_desc.get_inline_pixels()) {
				plan.what = rnd::variant_plan::state::work;
				// The handle keeps the desc, and its bytes, alive for the worker: nothing is copied.
				plan.work = [handle, shrink]() {
					const auto& own = static_cast<const rnd::texture_2d_desc&>(*handle).get_inline_pixels();
					upload_pixels pixels;
					pixels.format = own->format;
					pixels.width = own->width;
					pixels.height = own->height;
					pixels.data = own->bytes.data();
					return shrink(pixels, img::row_order::top_first);
				};
				return plan;
			}
			auto picture_handle = tex_2d_desc.get_picture_handle();
			if (!picture_handle.is_ready()) {
				plan.what = picture_handle.has_error() ? rnd::variant_plan::state::failed : rnd::variant_plan::state::waiting;
				return plan;
			}
			const auto picture = picture_handle.get();
			if (const auto* compressed = dynamic_cast<const res::compressed_picture*>(picture.get())) {
				// The largest level within the side: up to half of it when the picture is no power of two times it.
				plan.what = rnd::variant_plan::state::work;
				plan.work = [blocks = compressed->image(), max_side]() -> std::optional<rnd::variant_image> {
					rnd::variant_image out;
					out.blocks = blocks;
					const auto last = static_cast<std::uint32_t>(blocks->levels.size() - 1);
					while (out.first_level < last
						&& std::max(img::mip_side(blocks->width, out.first_level), img::mip_side(blocks->height, out.first_level)) > max_side) {
						++out.first_level;
					}
					out.width = img::mip_side(blocks->width, out.first_level);
					out.height = img::mip_side(blocks->height, out.first_level);
					return out;
				};
				return plan;
			}
			if (!has_pixels(*picture)) {
				warn_once(*told, desc.get_tag(), "its picture has no pixels the driver takes (1 to 4 channels, a size above zero)");
				plan.what = rnd::variant_plan::state::failed;
				return plan;
			}
			plan.what = rnd::variant_plan::state::work;
			plan.work = [picture, shrink]() {
				const std::optional<upload_pixels> pixels = pixels_of(*picture);
				if (!pixels) return std::optional<rnd::variant_image>{};
				return shrink(*pixels, img::row_order::bottom_first);
			};
			return plan;
		},
		[](driver::driver_interface* drv, const rnd::texture_desc& desc, rnd::variant_image&& image) -> rnd::driver::texture_owner {
			if (image.blocks) return upload_blocks(*drv, desc.get_header(), *image.blocks, image.first_level);
			upload_pixels pixels;
			pixels.format = image.format;
			pixels.width = image.width;
			pixels.height = image.height;
			pixels.converted = std::move(image.bytes);
			pixels.data = pixels.converted.data();
			return upload_2d(*drv, desc.get_header(), pixels);
		});

	rnd::get_gpu_profiler().init(*drv.get());

	texture_manager.register_loader("texture_cubemap_desc", [told, skies = &m_pipeline->skies, mirrors = &*m_pipeline->mirrors](driver::driver_interface* drv, const rnd::texture_desc& desc) -> rnd::driver::texture_owner {
		const auto& tex_cubmap_desc = static_cast<const rnd::texture_cubemap_desc&>(desc);

		if (tex_cubmap_desc.get_source_type() == rnd::texture_cubemap_desc::SOURCE_TYPE::SINGLE_FILE) {
			egLOG_WARN("render/texture", "Cubemap texture loading from single file is not implemented yet (tag: {0})", desc.get_tag().view());
			return {};
		}

		// The faces load in the background: come back next frame instead of caching a texture with holes.
		const auto& awaited = tex_cubmap_desc.get_faces();
		for (const auto* face : { &awaited.right, &awaited.left, &awaited.top, &awaited.bottom, &awaited.front, &awaited.back }) {
			if (!face->is_ready()) {
				if (face->has_error()) {
					egLOG_WARN("render/texture", "Failed to load cubemap face '{}'", face->get_tag().view());
				}
				return {};
			}
		}

		// Every face is uploaded with the size and the format of the texture: one that differs would be read past its end.
		const auto& faces = tex_cubmap_desc.get_faces();
		std::vector<upload_pixels> sides;
		sides.reserve(6);
		for (const auto* face : { &faces.right, &faces.left, &faces.bottom, &faces.top, &faces.front, &faces.back }) {
			std::optional<upload_pixels> pixels = pixels_of(*face->get());
			if (!pixels) {
				warn_once(*told, desc.get_tag(), std::format("its face '{}' has no pixels the driver takes", face->get_tag().view()));
				return {};
			}
			if (pixels->width != pixels->height) {
				warn_once(*told, desc.get_tag(), std::format("its face '{}' is {}x{}: a face of a cubemap is square", face->get_tag().view(),
					pixels->width, pixels->height));
				return {};
			}
			if (!sides.empty() && (pixels->width != sides.front().width || pixels->format != sides.front().format)) {
				warn_once(*told, desc.get_tag(), std::format("its face '{}' has another size or number of channels than '{}'",
					face->get_tag().view(), faces.right.get_tag().view()));
				return {};
			}
			sides.push_back(std::move(*pixels));
		}

		rnd::driver::texture_header header;
		header.data.extent.width = sides.front().width;
		header.data.extent.height = sides.front().height;
		header.data.format = sides.front().format;
		header.data.extent.faces = 6;

		header.wrap = rnd::driver::texture_header::WRAPPING::CLAMP_TO_EDGE;
		header.min = rnd::driver::texture_header::FILTERING::LINEAR;
		header.mag = rnd::driver::texture_header::FILTERING::LINEAR;
		header.type = rnd::driver::TEXTURE_TYPE::TEXTURE_CUBE_MAP;
		header.usage = rnd::driver::texture_usage::sampled;
		header.data.mip_levels = 1;

		auto texture = rnd::driver::make_texture(*drv, header);
		for (uint32_t face = 0; face < sides.size(); ++face) {
			drv->update_texture(texture.handle(), sides[face].data,
				rnd::driver::texture_region{ .width = sides[face].width, .height = sides[face].height, .face = face });
		}
		std::array<rnd::sky_face, 6> sky;
		std::ranges::transform(sides, sky.begin(), [](const upload_pixels& side) {
			return rnd::sky_face{ side.data, static_cast<int>(side.width), side.format == rnd::driver::texture_header::TYPE::R8 ? 1
				: side.format == rnd::driver::texture_header::TYPE::RGB8 ? 3 : 4 };
		});
		skies->add(*drv, texture.handle(), rnd::sky_light_of(sky));
		mirrors->on_loaded(desc, texture.handle());
		return texture;
	});
}

rnd::render_system::~render_system() = default;

void rnd::render_system::begin_frame(frame_context& context)
{
	// Between frames: the pipelines that changed or finished loading are built here.
	{
		const pipeline_pass_registry::running_scope building(m_pipeline->registry);
		m_pipeline->library.update();
	}
	if (m_pipeline->seen_generation != m_pipeline->library.generation()) {
		m_pipeline->refresh_live_modes();
	}
	context.textures = m_textures.get();
	context.variants = &m_shaders->variants();
	context.material_compiler = m_material_compiler.get();
	refresh_material_params();
	m_textures->begin_upload_frame();
	m_textures->evict_to_budget();
	if (m_pipeline->seen_shader_files != m_shaders->file_changes()) {
		m_pipeline->seen_shader_files = m_shaders->file_changes();
		m_instances->recheck_culling();
	}
	m_instances->begin_frame(m_material_compiler.get());
	context.materials = m_instances.get();
	context.hierarchy_order = m_pipeline->hierarchy_order;
	context.shader_reads = &m_shaders->object_params();
	if (!m_pipeline->content) {
		m_pipeline->content.emplace(*m_pipeline, *m_geometry, *m_shaders);
	}
	context.content = &*m_pipeline->content;
	context.skies = &m_pipeline->skies;
	context.mirrors = &*m_pipeline->mirrors;
	context.built_pipeline = [parts = m_pipeline.get()](const res::tag& own) { return parts->built_pipeline(own); };

	// A frame that was extracted and not dropped left its stream here.
	if (context.data.has_value<frame_stream>()) {
		context.data.destruct<frame_stream>();
	}
	context.data.construct<frame_stream>(ds::frame_allocator())
		.reserve(m_pipeline->stream.vertex_count(), m_pipeline->stream.index_count());
}

void rnd::render_system::render_frame(frame_context& context) const
{
	PROFILE_SCOPE("RenderFrame");
	if (!drv) return;
	const pipeline_pass_registry::running_scope drawing(m_pipeline->registry);
	// After build_frame: the materials have asked for their textures, the runtime images take what is left (EPIC-65 4.2).
	m_textures->end_upload_frame();

	drv->begin_frame();
	m_shaders->begin_frame();
	// ImGui renders between two frames and leaves its own state behind.
	drv->invalidate_state_cache();
	m_materials->begin_frame();
	m_geometry->begin_frame();
	m_pipeline->targets.begin_frame();
	m_textures->clear_new_targets();

	m_pipeline->times->begin_frame(m_pipeline->metrics);
	const driver::draw_totals drawn_before = drv->drawn();
	auto& gpu = rnd::get_gpu_profiler();
	gpu.begin_frame(ds::profiler_current_frame());

	frame_render_context pass_context(context, *m_textures, *m_targets, *m_shaders, *m_geometry, *m_draw_data, *m_materials, *m_instances, m_skinning_manager);

	// Render layers (W4): the passes that work on the whole frame go first, then the packets are drawn one group
	// of equal render_priority after the other, lowest first, each group through all the remaining passes. So the
	// skybox and the transparent draws of a lower layer are done before a higher layer (an overlay) starts.
	const auto all_packets = pass_context.packets();
	rnd::sort_packets_by_priority(all_packets);
	const bool has_added = std::ranges::any_of(render_passes, [](const auto& pass) { return !pass->once_per_frame(); });
	// A pipeline met for the first time is built here, before the frame's first pass.
	for (rnd::render_packet_t& packet : all_packets) {
		rnd::sort_overlays_by_z(packet.overlays);
		const pipeline_runtime* built = m_pipeline->runtime_of(packet.camera.pipeline);
		packet.linear_color = built && built->pipeline().color == pipeline_color::linear;
		packet.has_display_objects = packet.linear_color && !packet.linear_output && (built->shows_objects() || (has_added && rnd::is_window_view(packet)));
		if (!rnd::clears_depth(packet.camera.clear)) {
			m_pipeline->targets.keep_depth_of(rnd::targets_backbuffer(packet.camera.color_targets) ? res::tag::null : packet.camera.color_targets[0],
				packet.camera.viewport);
		}
	}
	if (m_pipeline->seen_generation != m_pipeline->library.generation()) {
		m_pipeline->refresh_live_modes();
	}
	m_pipeline->stream.upload(*drv, context.data.has_value<frame_stream>() ? &context.data.require<frame_stream>() : nullptr);
	m_pipeline->upload.execute(pass_context, *drv);
	for (auto& pass : render_passes) {
		if (pass->once_per_frame()) {
			pass->execute(pass_context, *drv);
		}
	}
	// Between the passes of a view's pipeline or after them, once: the picture is what the view has so far, without its overlays.
	// Whether something may have drawn into the view's output: what an added pass does is not known.
	const auto draw_view = [&](rnd::render_packet_t& packet, std::span<rnd::render_packet_t> group) {
		bool drew = false;
		bool added_left = rnd::is_window_view(packet);
		// What the next pass reads of the view: materials, objects, lights and `linearView`.
		const auto use_colors = [&](bool linear) {
			m_materials->set_linear(linear);
			if (std::exchange(packet.linear_color, linear) == linear) return;
			if (packet.has_display_objects) std::swap(packet.object_base, packet.other_object_base);
			m_shaders->set_linear_view(linear);
			pass_context.write_lights(packet.lights.to_gpu_params(linear));
		};
		const auto run_added = [&] {
			if (!std::exchange(added_left, false) || !has_added) return;
			use_colors(false);
			pass_context.use_group({ &packet, 1 });
			for (auto& pass : render_passes) {
				if (!pass->once_per_frame()) {
					pass->execute(pass_context, *drv);
					drew = true;
				}
			}
			pass_context.use_group(group);
		};
		m_materials->set_linear(packet.linear_color);
		if (pipeline_runtime* built = m_pipeline->runtime_of(packet.camera.pipeline)) {
			const bool pipeline_drew = built->execute_view(packet, pass_context, *drv, m_pipeline->targets, std::ref(run_added), std::ref(use_colors), &*m_pipeline->times);
			drew = drew || pipeline_drew;
		}
		m_materials->set_linear(false);
		run_added();
		return drew;
	};
	rnd::view_order order(all_packets, *m_textures);
	std::size_t first_of_group = 0;
	rnd::for_each_priority_group(all_packets, [&](std::span<rnd::render_packet_t> group) {
		pass_context.use_group(group);
		// A view another one shows is drawn before it, from whatever group.
		for (std::size_t i = 0; i < group.size(); ++i) {
			order.draw(first_of_group + i, [&](std::size_t view) {
				if (draw_view(all_packets[view], group)) {
					order.set_drawn(view);
				}
				m_textures->build_target_mips(order.finished_texture(view));
			});
		}
		first_of_group += group.size();
	});
	pass_context.use_all_packets();

	gpu.end_frame();
	if (m_pipeline->metrics && m_pipeline->metrics->watched()) {
		const driver::draw_totals drawn = drv->drawn();
		m_pipeline->metrics->add_draws(drawn.draws - drawn_before.draws, drawn.triangles - drawn_before.triangles);
	}
}

void rnd::render_system::set_metrics(ds::frame_metrics* metrics)
{
	m_pipeline->metrics = metrics;
}

void rnd::render_system::report_memory(ds::memory_rows& rows) const
{
	m_textures->report_memory(rows);
	m_geometry->report_memory(rows);
	m_draw_data->report_memory(rows);
	m_pipeline->stream.report_memory(rows);
	m_materials->report_memory(rows);
}

std::uint64_t rnd::render_system::shader_problems_generation() const
{
	// A valid change signal only because neither generation ever decreases.
	return m_shaders->problems_generation() + m_instances->problems_generation();
}

std::vector<rnd::shader_problem> rnd::render_system::shader_problems() const
{
	std::vector<rnd::shader_problem> problems = m_shaders->problems();
	const std::vector<rnd::shader_problem> materials = m_instances->problems();
	problems.insert(problems.end(), materials.begin(), materials.end());
	return problems;
}

std::vector<rnd::shader_problem> rnd::render_system::check_shader_program(const res::tag& desc, std::vector<res::tag>* files, std::string* program) const
{
	return m_shaders->check(desc, files, program);
}

const rnd::texture_manager& rnd::render_system::get_texture_manager() const
{
	return *m_textures;
}

rnd::texture_manager& rnd::render_system::get_texture_manager()
{
	return *m_textures;
}

const rnd::render_targets::registry& rnd::render_system::get_render_targets() const
{
	return *m_targets;
}

rnd::render_targets::registry& rnd::render_system::get_render_targets()
{
	return *m_targets;
}

void rnd::render_system::add_render_pass(std::shared_ptr<render_pass_interface> pass)
{
	render_passes.push_back(std::move(pass));
}

void rnd::render_system::remove_render_pass(std::shared_ptr<render_pass_interface> pass)
{
	std::erase(render_passes, pass);
}

rnd::pipeline_pass_registry& rnd::render_system::pass_registry()
{
	return m_pipeline->registry;
}

bool rnd::render_system::running_passes() const
{
	return m_pipeline->registry.running();
}

std::vector<std::string> rnd::render_system::set_pipeline(const compiled_pipeline& pipeline)
{
	const pipeline_pass_registry::running_scope building(m_pipeline->registry);
	m_pipeline->runtime.reset();
	++m_pipeline->replaced;
	std::vector<std::string> problems;
	problems.reserve(pipeline.problems.size());
	for (const pipeline_problem& problem : pipeline.problems) {
		problems.push_back(std::format("{} at {}: {}", problem.code, problem.json_pointer, problem.message));
	}
	// A pipeline that did not compile is not made runnable: its unresolved links would only add noise ("no pass type ''").
	if (problems.empty()) {
		m_pipeline->add_modes(pipeline);
		auto runtime = std::make_unique<pipeline_runtime>(pipeline, m_pipeline->registry, m_pipeline->stream);
		problems = runtime->problems();
		if (problems.empty()) {
			for (const pipeline_problem& problem : runtime->left_out()) {
				egLOG_ERROR("render", "pipeline {} {}: {}", pipeline.source.view(), problem.json_pointer, problem.message);
			}
			m_pipeline->runtime = std::move(runtime);
			m_pipeline->refresh_live_modes();
			return problems;
		}
	}
	// No pass of a mode of this pipeline runs: no material is missing one.
	m_pipeline->refresh_live_modes();
	for (const std::string& problem : problems) {
		egLOG_ERROR("render", "pipeline {}: {}", pipeline.source.view(), problem);
	}
	egLOG_ERROR("render", "pipeline {} is not used: no pipeline pass runs", pipeline.source.view());
	return problems;
}

namespace
{
	void append_setting_warnings(const res::tag& tag, const rnd::compiled_pipeline& pipeline, std::vector<rnd::pipeline_problem>& out)
	{
		for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
			if (!pass.when) continue;
			for (std::size_t m = 0; m < pass.when->settings.size(); ++m) {
				const rnd::pass_setting_condition_desc& condition = pass.when->settings[m];
				if (condition.key.empty()) continue;
				const bool known = std::ranges::any_of(pipeline.settings, [&condition](const rnd::setting_condition& read) {
					return read.key == condition.key && read.matched.has_value();
				});
				if (known) continue;
				rnd::pipeline_problem warning;
				warning.scope = tag;
				warning.code = std::string(rnd::k_unknown_setting_code);
				warning.json_pointer = std::format("{}/when/settings/{}/key", pass.pointer, m);
				warning.message = std::format("there is no setting '{}': pass '{}' is off", condition.key, pass.name);
				// The runs of a repeated pass are one place of the file.
				if (std::ranges::find(out, warning.json_pointer, &rnd::pipeline_problem::json_pointer) == out.end()) {
					out.push_back(std::move(warning));
				}
			}
		}
	}

	void append_number_warnings(const res::tag& tag, const rnd::compiled_pipeline& pipeline, std::vector<rnd::pipeline_problem>& out)
	{
		for (const rnd::number_condition& number : pipeline.numbers) {
			if (number.read.problem == rnd::setting_problem::none) continue;
			rnd::pipeline_problem warning;
			warning.scope = tag;
			const bool unknown = number.read.problem == rnd::setting_problem::no_variable;
			warning.code = std::string(unknown ? rnd::k_unknown_setting_code : rnd::k_setting_value_code);
			warning.json_pointer = std::format("/settings/{}/key", res::json_pointer_token(number.name));
			warning.message = unknown ? std::format("there is no setting '{}': {} is used", number.declared.key, number.declared.default_value)
				: std::format("the value of '{}' is no number from {} to {}: {} is used", number.declared.key, number.declared.min,
					number.declared.max, number.declared.default_value);
			out.push_back(std::move(warning));
		}
	}

	// What a fullscreen pass carries from a target of linear colours into view.color without encoding it. Objects drawn into
	// view.color are in the screen's colours.
	void append_color_warnings(const res::tag& tag, const rnd::compiled_pipeline& pipeline, std::vector<rnd::pipeline_problem>& out)
	{
		if (pipeline.color != rnd::pipeline_color::linear) return;
		std::set<std::string_view> linear;
		for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
			if (!pass.enabled || !pass.pass.targets || !pass.pass.targets->color) continue;
			const std::string_view primitive = pass.pass.primitive ? std::string_view{ *pass.pass.primitive } : std::string_view{};
			const bool carries = primitive == "fullscreen" && !pass.pass.encodes.value_or(false) && pass.pass.inputs
				&& std::ranges::any_of(*pass.pass.inputs, [&linear](const rnd::pass_input_desc& input) { return linear.contains(input.name); });
			const bool shows = std::ranges::find(*pass.pass.targets->color, "view.color", &rnd::pass_color_target_desc::name) != pass.pass.targets->color->end();
			for (const rnd::pass_color_target_desc& target : *pass.pass.targets->color) {
				if (target.name != "view.color") {
					// Beside view.color a target gets the screen's colours too.
					if (!shows && (carries || primitive == "draw" || rnd::is_module_pass_type(primitive))) linear.insert(target.name);
					else if (pass.pass.encodes.value_or(false) || target.load == rnd::pass_load_op::clear) linear.erase(target.name);
					continue;
				}
				// The runs of a repeated pass are one place of the file.
				const bool told = std::ranges::any_of(out, [&](const rnd::pipeline_problem& problem) {
					return problem.code == rnd::k_linear_not_encoded_code && problem.scope == tag && problem.json_pointer == pass.pointer;
				});
				if (!carries || told) continue;
				rnd::pipeline_problem warning;
				warning.scope = tag;
				warning.code = std::string(rnd::k_linear_not_encoded_code);
				warning.json_pointer = pass.pointer;
				warning.message = std::format("pass '{}' lays linear colours over view.color as they are, too dark. engine://passes/tonemap.pass.desc "
					"encodes them; a shader of your own that does says so with \"encodes\": true", pass.name);
				out.push_back(std::move(warning));
			}
		}
	}
}

std::vector<rnd::pipeline_problem> rnd::render_system::pipeline_problems() const
{
	std::vector<pipeline_problem> out;
	m_pipeline->library.for_each([&](const res::tag& tag, const std::vector<pipeline_problem>& problems, const pipeline_runtime* built) {
		// A live copy's rows are asked for by its file.
		if (std::ranges::find(m_pipeline->live, tag, &pipeline_parts::live_pipeline::copy) != m_pipeline->live.end()) {
			return;
		}
		for (const pipeline_problem& problem : problems) {
			out.push_back(problem);
			out.back().scope = tag;
		}
		// With problems that stopped its build the runtime is of an earlier version of the file, and its pointers may name other passes.
		if (built && problems == built->left_out()) {
			m_pipeline->append_mode_warnings(tag, built->pipeline(), out);
			append_setting_warnings(tag, built->pipeline(), out);
			append_number_warnings(tag, built->pipeline(), out);
			append_color_warnings(tag, built->pipeline(), out);
		}
	});
	return out;
}

std::uint64_t rnd::render_system::pipeline_problems_generation() const
{
	return m_pipeline->library.generation();
}

bool rnd::render_system::draws_pipeline(const res::tag& pipeline) const
{
	return m_pipeline->library.holds(pipeline);
}

void rnd::render_system::set_live_pipeline(const res::tag& file, const res::tag& copy)
{
	clear_live_pipeline(file);
	m_pipeline->live.push_back({ file, copy, m_pipeline->file_key(file) });
	m_pipeline->live_by_asked.clear();
}

void rnd::render_system::clear_live_pipeline(const res::tag& file)
{
	const pipeline_parts::live_pipeline* shadow = m_pipeline->live_of(file);
	if (!shadow) {
		return;
	}
	m_pipeline->library.drop(shadow->copy);
	m_pipeline->live.erase(m_pipeline->live.begin() + (shadow - m_pipeline->live.data()));
	m_pipeline->live_by_asked.clear();
}

bool rnd::render_system::live_pipeline_building(const res::tag& file) const
{
	const pipeline_parts::live_pipeline* shadow = m_pipeline->live_of(file);
	return shadow && m_pipeline->library.pending(shadow->copy);
}

std::vector<rnd::pipeline_problem> rnd::render_system::live_pipeline_problems(const res::tag& file) const
{
	std::vector<pipeline_problem> out;
	const pipeline_parts::live_pipeline* shadow = m_pipeline->live_of(file);
	if (!shadow) {
		return out;
	}
	m_pipeline->library.for_each([&](const res::tag& tag, const std::vector<pipeline_problem>& problems, const pipeline_runtime* built) {
		if (tag != shadow->copy) {
			return;
		}
		out = problems;
		if (built && problems == built->left_out()) {
			m_pipeline->append_mode_warnings(tag, built->pipeline(), out);
			append_setting_warnings(tag, built->pipeline(), out);
			append_number_warnings(tag, built->pipeline(), out);
			append_color_warnings(tag, built->pipeline(), out);
		}
	});
	for (pipeline_problem& problem : out) {
		problem.scope = file;
		for (std::size_t at = problem.message.find(shadow->copy.view()); at != std::string::npos;
			at = problem.message.find(shadow->copy.view(), at + file.view().size())) {
			problem.message.replace(at, shadow->copy.view().size(), file.view());
		}
	}
	return out;
}

void rnd::render_system::set_default_pipeline(const res::tag& pipeline)
{
	m_pipeline->project = pipeline;
	++m_pipeline->replaced;
	m_pipeline->library.keep(pipeline);
	if (pipeline.is_valid()) {
		const pipeline_pass_registry::running_scope building(m_pipeline->registry);
		(void)m_pipeline->library.find(pipeline);
	}
}

rnd::driver::driver_interface* rnd::render_system::get_driver() const
{
	return drv.get();
}

void rnd::render_system::set_skinning_manager(rnd::skinning_manager* sm)
{
	m_skinning_manager = sm;
}

rnd::skinning_manager* rnd::render_system::get_skinning_manager() const
{
	return m_skinning_manager;
}

std::shared_ptr<rnd::material_compiler_interface> rnd::render_system::material_compiler() const
{
	return m_material_compiler;
}

std::shared_ptr<rnd::material_compiler_interface> rnd::render_system::set_material_compiler(std::shared_ptr<material_compiler_interface> mc)
{
	std::shared_ptr<material_compiler_interface> previous = std::exchange(m_material_compiler, std::move(mc));
	// Not asked here: a wrapper set with `inner = set_material_compiler(wrapper)` has no inner one yet (#1542).
	m_params_kind_pending = true;
	m_instances->invalidate_compiled();
	return previous;
}

void rnd::render_system::refresh_material_params() const
{
	if (!m_params_kind_pending) {
		return;
	}
	m_params_kind_pending = false;
	m_material_params.phong = !m_material_compiler || m_material_compiler->params_kind() == material_params_kind::phong;
	++m_material_params.generation;
}

const rnd::shader_object_params& rnd::render_system::shader_object_reads() const
{
	return m_shaders->object_params();
}

const rnd::material_params_state& rnd::render_system::material_params() const
{
	refresh_material_params();
	return m_material_params;
}

rnd::material_compiler_interface* rnd::render_system::get_material_compiler() const
{
	return m_material_compiler.get();
}

rnd::material_instance_cache& rnd::render_system::material_instances()
{
	return *m_instances;
}
