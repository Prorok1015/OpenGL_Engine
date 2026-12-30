#include <snk/render/texture/rnd_texture_manager.h>
#include "rnd_texture_2d_desc.h"
#include "rnd_texture_cubemap_desc.h"
#include "rnd_texture_variant.h"
#include <snk/resource/res_system.h>
#include <snk/resource/res_image_format.h>
#include <snk/image/img_image.h>
#include <snk/image/img_ktx2.h>
#include <snk/resource/resources/res_compressed_picture.h>
#include <snk/resource/resources/res_resource_picture.h>
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/common/eng_memory_report.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/engine_assert.h>
#include <snk/common/ds/ds_task_system.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

// Everything the variants of the manager need that a module has no use for. Its lifetime cancels the workers still shrinking
// pictures when the manager goes (ADR-10): none of them pays for a result nobody takes.
struct rnd::texture_manager::variant_state
{
	struct loader
	{
		variant_begin_fn begin;
		variant_finish_fn finish;
	};
	std::unordered_map<std::string, loader> loaders;
	ds::task_system* tasks = nullptr;
	ds::lifetime lifetime{ ds::lifetime_option::cancel_on_destroy };
};

// What a worker made for a variant, delivered on the main thread; a slot that does not want it any more lets go of the job, which
// cancels the worker.
struct rnd::texture_manager::variant_job
{
	bool delivered = false;
	bool failed = false;
	std::optional<variant_image> image;
	std::function<void()> cancel;
	~variant_job()
	{
		if (cancel) cancel();
	}
};

rnd::texture_manager::~texture_manager()
{
	ASSERT_MSG(on_owner_thread(), "texture_manager destruction: main thread only");
	for (auto& entry : m_runtime_images) {
		entry.second.decoding.cancel();
	}
	for (const auto& user : m_file_users) {
		m_res_sys.unwatch(user.first, this);
	}
}

void rnd::texture_manager::track_files(texture_id id, const texture_desc* description)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::track_files: main thread only");
	slot& target = m_slots[id.index - 1];
	std::vector<res::tag> files;
	files.reserve(7);
	files.push_back(target.source);
	auto add_picture = [&](const res::res_handle<res::picture_resource>& picture) {
		const auto& tag = picture.get_tag();
		if (tag.is_valid() && std::ranges::find(files, tag) == files.end()) files.push_back(tag);
	};
	if (const auto* image = dynamic_cast<const texture_2d_desc*>(description)) {
		add_picture(image->get_picture_handle());
	} else if (const auto* cube = dynamic_cast<const texture_cubemap_desc*>(description)) {
		if (cube->get_source_type() == texture_cubemap_desc::SOURCE_TYPE::SINGLE_FILE) {
			add_picture(cube->get_single_image());
		} else {
			const auto& faces = cube->get_faces();
			for (const auto* face : { &faces.right, &faces.left, &faces.bottom, &faces.top, &faces.front, &faces.back })
				add_picture(*face);
		}
	}
	if (files == target.files) return;

	for (const auto& file : target.files) {
		if (std::ranges::find(files, file) != files.end()) continue;
		const auto users = m_file_users.find(file);
		if (users == m_file_users.end()) continue;
		std::erase(users->second, id);
		if (users->second.empty()) {
			m_res_sys.unwatch(file, this);
			m_file_users.erase(users);
		}
	}
	for (const auto& file : files) {
		auto [users, added] = m_file_users.try_emplace(file);
		if (added) {
			m_res_sys.watch(file, this, [this](const res::tag& changed) { on_file_changed(changed); }, file == target.source);
		}
		if (std::ranges::find(users->second, id) == users->second.end()) users->second.push_back(id);
	}
	target.files = std::move(files);
}

void rnd::texture_manager::on_file_changed(const res::tag& file)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::on_file_changed: main thread only");
	const auto found = m_file_users.find(file);
	if (found == m_file_users.end()) return;
	const auto users = found->second;
	for (const auto id : users) {
		const auto& tag = m_slots[id.index - 1].tag;
		const auto& source = m_slots[id.index - 1].source;
		if (file != source) {
			// Picture fields are not graph dependencies. Evict the desc too, otherwise its handles still
			// point at the old picture. Its watch will invalidate the GPU slot on the main-thread queue.
			m_res_sys.signal_changed(source);
			continue;
		}
		m_descriptions.erase(tag);
		remove(tag);
		egLOG_DEBUG("render/texture", "'{}' changed: texture will be loaded again", tag.view());
	}
}

rnd::texture_id rnd::texture_manager::slot_of(const res::tag& tag)
{
	if (const auto it = m_ids.find(tag); it != m_ids.end()) {
		return it->second;
	}
	slot made;
	made.tag = tag;
	const variant_split split = split_texture_variant(tag);
	made.source = split.source;
	made.max_side = split.max_side;
	made.tag_problem = split.problem;
	m_slots.push_back(std::move(made));
	const texture_id id{ static_cast<std::uint32_t>(m_slots.size()) };
	m_ids.emplace(tag, id);
	return id;
}

const rnd::texture_manager::slot* rnd::texture_manager::find_slot(texture_id id) const noexcept
{
	if (!id.is_valid() || id.index > m_slots.size()) {
		return nullptr;
	}
	return &m_slots[id.index - 1];
}

void rnd::texture_manager::fill(slot& s, driver::texture_owner texture)
{
	m_bytes -= s.bytes;
	m_filled -= s.owner ? 1u : 0u;
	s.failed = false;
	s.owner = std::move(texture);
	s.bytes = s.owner ? texture_bytes(drv->info(s.owner.handle())) : 0;
	m_bytes += s.bytes;
	m_filled += s.owner ? 1u : 0u;
	s.last_used = m_upload_frame;
	++s.generation;
}

void rnd::texture_manager::empty(slot& s)
{
	s.job.reset();
	m_bytes -= s.bytes;
	m_filled -= s.owner ? 1u : 0u;
	s.bytes = 0;
	s.owner.reset();
	++s.generation;
}

rnd::texture_stats rnd::texture_manager::stats() const
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::stats: main thread only");
	texture_stats result;
	result.bytes = m_bytes;
	result.slots = static_cast<std::uint32_t>(m_slots.size());
	result.filled = m_filled;
	result.deferred_this_frame = m_deferred_this_frame;
	result.evicted_this_frame = m_evicted_this_frame;
	result.cpu_copy_bytes = m_runtime_copy_bytes;
	return result;
}

void rnd::texture_manager::report_memory(ds::memory_rows& rows) const
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::report_memory: main thread only");
	struct kind
	{
		std::string_view name;
		std::uint64_t bytes = 0;
		std::uint64_t count = 0;
	};
	std::array<kind, 5> kinds{ { { "textures of files" }, { "runtime images" }, { "render targets" }, { "glyph atlas" }, { "other textures" } } };
	const auto kind_of = [this](const slot& s) -> std::size_t {
		switch (s.origin) {
		case texture_origin::desc: return 0;
		case texture_origin::runtime: return 1;
		case texture_origin::target: return 2;
		case texture_origin::generated: break;
		}
		constexpr auto drawn_into = driver::texture_usage::color_target | driver::texture_usage::depth_target | driver::texture_usage::stencil_target;
		if ((drv->info(s.owner.handle()).usage & drawn_into) != driver::texture_usage::none) return 2;
		return s.tag.protocol() == res::tag::memory && s.tag.relative().starts_with("glyph_atlas/") ? 3 : 4;
	};
	for (const slot& s : m_slots) {
		if (s.owner) {
			kind& to = kinds[kind_of(s)];
			to.bytes += s.bytes;
			++to.count;
		}
	}
	for (const kind& k : kinds) {
		rows.video(k.name, k.bytes, k.count);
	}
	rows.textures({ .bytes = m_bytes, .budget = m_budget_bytes, .unloaded = m_evicted_total });
	const auto copies = std::ranges::count_if(m_runtime_images, [](const auto& image) { return image.second.copy != nullptr; });
	rows.cpu("copies of runtime images", m_runtime_copy_bytes, static_cast<std::uint64_t>(copies));
}

std::vector<rnd::texture_memory_entry> rnd::texture_manager::largest(std::size_t count) const
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::largest: main thread only");
	std::vector<texture_memory_entry> entries;
	entries.reserve(m_filled);
	for (const slot& s : m_slots) {
		if (s.owner) {
			const auto& extent = drv->info(s.owner.handle()).data.extent;
			entries.push_back({ s.tag, s.bytes, extent.width, extent.height });
		}
	}
	const auto keep = std::min(count, entries.size());
	std::ranges::partial_sort(entries, entries.begin() + static_cast<std::ptrdiff_t>(keep),
		[](const texture_memory_entry& a, const texture_memory_entry& b) { return a.bytes > b.bytes; });
	entries.resize(keep);
	return entries;
}

namespace
{
	struct picture_state
	{
		bool failed = false;
		bool ready = true;
		// The first loaded picture's size and channels, to estimate the texture before it is uploaded.
		glm::ivec2 size{ 0, 0 };
		int channels = 0;
		// Set when that picture is compressed for the GPU.
		const img::block_image* blocks = nullptr;
	};

	rnd::driver::texture_header::TYPE format_of(const img::block_image& blocks)
	{
		return blocks.format == img::block_format::bc5 ? rnd::driver::texture_header::TYPE::BC5 : rnd::driver::texture_header::TYPE::BC7;
	}

	// The pictures a texture desc is made of (none for inline pixels): whether one failed, whether all have loaded.
	picture_state pictures_of(const rnd::texture_desc* description)
	{
		picture_state state;
		const auto add = [&state](const res::res_handle<res::picture_resource>& picture) {
			if (!picture.get_tag().is_valid()) return;
			state.failed = state.failed || picture.has_error();
			state.ready = state.ready && picture.is_ready();
			if (state.channels == 0 && !state.blocks && picture.is_ready()) {
				state.size = picture->size();
				state.channels = picture->channels();
				if (const auto* compressed = dynamic_cast<const res::compressed_picture*>(picture.get().get())) state.blocks = compressed->image().get();
			}
		};
		if (const auto* image = dynamic_cast<const rnd::texture_2d_desc*>(description)) {
			add(image->get_picture_handle());
		} else if (const auto* cube = dynamic_cast<const rnd::texture_cubemap_desc*>(description)) {
			if (cube->get_source_type() == rnd::texture_cubemap_desc::SOURCE_TYPE::SINGLE_FILE) {
				add(cube->get_single_image());
			} else {
				const auto& faces = cube->get_faces();
				for (const auto* face : { &faces.right, &faces.left, &faces.bottom, &faces.top, &faces.front, &faces.back }) {
					add(*face);
				}
			}
		}
		return state;
	}

	std::uint64_t bytes_per_pixel(rnd::driver::texture_header::TYPE format)
	{
		using type = rnd::driver::texture_header::TYPE;
		switch (format) {
		case type::R8: case type::S1: case type::S4: case type::S8: return 1;
		case type::D16: return 2;
		// Stored as the driver keeps them: RGB8 padded to four bytes, RGBA12 in 16-bit channels.
		case type::RGBA12: case type::RGBA16: case type::RGBA16F: case type::D32F_S8: return 8;
		case type::RGBA32F: return 16;
		default: return 4;
		}
	}
}

std::uint64_t rnd::texture_bytes(const driver::texture_header& header)
{
	using driver::TEXTURE_TYPE;
	const auto& extent = header.data.extent;
	const bool volume = header.type == TEXTURE_TYPE::TEXTURE_3D;
	const bool cube = header.type == TEXTURE_TYPE::TEXTURE_CUBE_MAP || header.type == TEXTURE_TYPE::TEXTURE_CUBE_ARRAY;
	const bool array = header.type == TEXTURE_TYPE::TEXTURE_1D_ARRAY || header.type == TEXTURE_TYPE::TEXTURE_2D_ARRAY
		|| header.type == TEXTURE_TYPE::TEXTURE_CUBE_ARRAY;
	const std::uint32_t width = std::max(extent.width, 1u);
	const std::uint32_t height = std::max(extent.height, 1u);
	const std::uint32_t depth = volume ? std::max(extent.depth, 1u) : 1u;
	// A header may ask for more levels than the chain has (a shift by 32 or more would be undefined).
	const std::uint32_t full_chain = static_cast<std::uint32_t>(std::bit_width(std::max({ width, height, depth })));
	const std::uint32_t levels = header.type == TEXTURE_TYPE::RENDERBUFFER ? 1u : std::clamp(header.data.mip_levels, 1u, full_chain);
	const bool blocks = driver::is_block_compressed(header.data.format);
	std::uint64_t compressed = 0;
	std::uint64_t texels = 0;
	for (std::uint32_t level = 0; level < levels; ++level) {
		if (blocks) {
			compressed += driver::block_compressed_bytes(std::max(width >> level, 1u), std::max(height >> level, 1u));
			continue;
		}
		texels += std::uint64_t{ std::max(width >> level, 1u) } * std::max(height >> level, 1u) * std::max(depth >> level, 1u);
	}
	const std::uint64_t layers = array ? std::max(extent.layers, 1u) : 1u;
	return (blocks ? compressed : texels * bytes_per_pixel(header.data.format)) * layers * (cube ? 6u : 1u);
}

namespace
{
	// The bytes the texture of `description` will take, from its pictures (or inline pixels) before it is uploaded.
	std::uint64_t estimated_bytes(const rnd::texture_desc& description, const picture_state& pictures)
	{
		using type = rnd::driver::texture_header::TYPE;
		rnd::driver::texture_header header = description.get_header();
		const auto* image = dynamic_cast<const rnd::texture_2d_desc*>(&description);
		if (image && image->get_inline_pixels()) {
			const auto& pixels = *image->get_inline_pixels();
			header.data.extent.width = pixels.width;
			header.data.extent.height = pixels.height;
			header.data.format = pixels.format;
		} else if (pictures.blocks) {
			header.data.extent.width = pictures.blocks->width;
			header.data.extent.height = pictures.blocks->height;
			header.data.format = format_of(*pictures.blocks);
			header.data.mip_levels = std::min(header.data.mip_levels, static_cast<std::uint32_t>(pictures.blocks->levels.size()));
		} else if (pictures.channels > 0) {
			header.data.extent.width = static_cast<std::uint32_t>(std::max(pictures.size.x, 1));
			header.data.extent.height = static_cast<std::uint32_t>(std::max(pictures.size.y, 1));
			header.data.format = pictures.channels == 1 ? type::R8 : pictures.channels == 3 ? type::RGB8 : type::RGBA8;
		}
		return rnd::texture_bytes(header);
	}
}

namespace
{
	constexpr std::uint32_t k_max_target_side = 16384;

	bool describes_render_target(const rnd::texture_desc& description)
	{
		if (!rnd::driver::has_usage(description.get_header().usage, rnd::driver::texture_usage::color_target)) {
			return false;
		}
		const auto* image = dynamic_cast<const rnd::texture_2d_desc*>(&description);
		return image && !image->get_inline_pixels() && !image->get_picture_handle().get_tag().is_valid();
	}

	bool is_color_format(rnd::driver::texture_header::TYPE format)
	{
		using type = rnd::driver::texture_header::TYPE;
		switch (format) {
		case type::R8: case type::RGB8: case type::RGBA8: case type::RGBA12: case type::RGBA16: case type::RGBA16F: case type::RGBA32F:
			return true;
		default:
			return false;
		}
	}

	std::string problem_of_target(const rnd::driver::texture_header& header)
	{
		const auto& extent = header.data.extent;
		if (header.type != rnd::driver::TEXTURE_TYPE::TEXTURE_2D) {
			return "its type is not texture_2d";
		}
		if (extent.width < 1 || extent.height < 1 || extent.width > k_max_target_side || extent.height > k_max_target_side) {
			return std::format("its size {}x{} is not within 1 to {}", extent.width, extent.height, k_max_target_side);
		}
		if (!is_color_format(header.data.format)) {
			return "its format is not a colour format";
		}
		if (!rnd::driver::has_usage(header.usage, rnd::driver::texture_usage::sampled)) {
			return "its usage has no \"sampled\", so nothing could show it";
		}
		return {};
	}
}

void rnd::texture_manager::make_render_target(texture_id id, const texture_desc& description)
{
	slot& target = m_slots[id.index - 1];
	target.target_problem = target.max_side != 0 ? std::string{ "a render target has no downscaled variant" } : problem_of_target(description.get_header());
	if (!target.target_problem.empty()) {
		egLOG_ERROR("render/texture", "'{}' is no render target: {}; asked again when its file changes", target.tag.view(), target.target_problem);
		mark_failed(target);
		return;
	}
	driver::texture_header header = description.get_header();
	const auto full_chain = static_cast<std::uint32_t>(std::bit_width(std::max(header.data.extent.width, header.data.extent.height)));
	header.data.mip_levels = std::clamp(header.data.mip_levels, 1u, full_chain);
	if (header.data.mip_levels > 1 && header.min != driver::texture_header::FILTERING::LINEAR_MIPMAP) {
		egLOG_WARN("render/texture", "the render target '{}' has {} mip levels and never reads them: its min filter is not linear_mipmap_nearest",
			target.tag.view(), header.data.mip_levels);
	}
	header.data.initial_data = nullptr;
	fill(target, driver::make_texture(*drv, header));
	target.origin = texture_origin::target;
	m_new_targets.push_back(id);
}

std::string_view rnd::texture_manager::render_target_problem(texture_id id) const
{
	const slot* found = find_slot(id);
	if (!found) {
		return {};
	}
	if (found->failed) {
		return found->target_problem.empty() ? std::string_view{ "its texture desc did not load" } : std::string_view{ found->target_problem };
	}
	if (found->owner && found->origin != texture_origin::target) {
		return "its desc describes a picture: a target has \"color_target\" in its usage and no picture";
	}
	return {};
}

rnd::texture_id rnd::texture_manager::reserve(const res::tag& tag)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::reserve: main thread only");
	return slot_of(tag);
}

bool rnd::texture_manager::is_described_target(texture_id id) const
{
	const slot* found = find_slot(id);
	return found && found->owner && found->origin == texture_origin::target;
}

void rnd::texture_manager::clear_new_targets()
{
	for (const texture_id id : m_new_targets) {
		const slot& target = m_slots[id.index - 1];
		if (!is_described_target(id)) {
			continue;
		}
		driver::render_pass_desc pass;
		pass.debug_name = "clear new render target";
		pass.colors.push_back({ .texture = target.owner.handle(), .load = driver::load_op::clear, .clear_color = glm::vec4{ 0.f } });
		drv->begin_render_pass(pass);
		drv->end_render_pass();
		// The clear is of level 0 only.
		build_target_mips(id);
	}
	m_new_targets.clear();
}

void rnd::texture_manager::build_target_mips(texture_id id)
{
	if (is_described_target(id) && info(id).data.mip_levels > 1) {
		drv->generate_mipmaps(find_slot(id)->owner.handle());
	}
}

rnd::texture_id rnd::texture_manager::require(const res::tag& tag)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::require: main thread only");
	const texture_id id = slot_of(tag);
	slot& target = m_slots[id.index - 1];
	target.last_used = m_upload_frame;
	// The tag comes from a material's samplers (#697): the rule of what data may load holds here too. The slot stays empty.
	const bool bad_query = !target.tag_problem.empty();
	const std::string source_problem = bad_query ? std::string{} : res::reference_problem(target.source);
	if (bad_query || !source_problem.empty()) {
		if (m_refused.insert(tag).second) {
			egLOG_WARN("render/texture", "{}", bad_query ? target.tag_problem : source_problem);
		}
		mark_failed(target);
		return id;
	}
	if (target.owner || target.failed) {
		return id;
	}
	if (is_runtime_tag(tag)) {
		const auto found = m_runtime_images.find(tag);
		if (found == m_runtime_images.end()) {
			egLOG_WARN("render/texture", "'{}' is not a registered runtime image", tag.view());
			mark_failed(target);
			return id;
		}
		bring_back_runtime(tag, found->second, target);
		if (m_upload_frame == 0) {
			collect_decodes();
			upload_runtime_images(false);
		}
		return id;
	}
	// Generated render targets return above and are never watched as resource-backed textures.
	if (target.files.empty()) track_files(id);

	auto it = m_descriptions.find(tag);
	res::res_handle<rnd::texture_desc> handle;
	if (it == m_descriptions.end()) {
		handle = m_res_sys.require<rnd::texture_desc>(target.source);
		m_descriptions[tag] = handle;
	} else {
		handle = it->second;
	}

	if (handle.has_error()) {
		m_descriptions.erase(tag);
		egLOG_ERROR("render/texture", "Failed to load texture desc with name {0}; asked again when its file changes", tag.view());
		mark_failed(target);
		return id;
	}

	if (!handle.is_ready()) {
		return id;
	}

	track_files(id, handle.get().get());
	if (describes_render_target(*handle)) {
		make_render_target(id, *handle);
		m_descriptions.erase(tag);
		return id;
	}
	if (target.max_side != 0) {
		finish_variant(id, handle);
		return id;
	}
	auto loader_it = loaders.find(std::string{ handle->get_type() });
	if (loaders.end() == loader_it) {
		egLOG_ERROR("render/texture", "texture '{}': no loader for its type '{}'; asked again when its file changes", tag.view(), handle->get_type());
		m_descriptions.erase(tag);
		mark_failed(target);
		return id;
	}
	const picture_state awaited = pictures_of(handle.get().get());
	if (awaited.ready && !awaited.failed && !upload_allowed(estimated_bytes(*handle, awaited))) {
		// Over the frame's limit: the slot stays empty (its placeholder) and the material asks again next frame.
		if (target.deferred_frame != m_upload_frame) {
			target.deferred_frame = m_upload_frame;
			++m_deferred_this_frame;
		}
		return id;
	}
	if (auto texture = loader_it->second(drv, *handle)) {
		fill(target, std::move(texture));
		count_upload(target.bytes);
		m_desc_uploaded_this_frame = true;
		// The watch retains parent edges; decoded source pixels are no longer needed after upload.
		m_descriptions.erase(tag);
	} else if (const picture_state pictures = pictures_of(handle.get().get()); pictures.failed || pictures.ready) {
		// A picture or a face failed, or all of them are there and the loader still made nothing (pixels it does not take,
		// faces of another size): final until a file changes, the loader said why once.
		m_descriptions.erase(tag);
		mark_failed(target);
	}

	return id;
}

rnd::texture_id rnd::texture_manager::generate(const res::tag& tag, rnd::driver::texture_header header)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::generate: main thread only");
	const texture_id id = slot_of(tag);
	slot& target = m_slots[id.index - 1];
	if (!target.owner) {
		target.origin = texture_origin::generated;
		fill(target, rnd::driver::make_texture(*drv, header));
	}
	return id;
}

rnd::texture_id rnd::texture_manager::id_of(const res::tag& tag) const
{
	const auto it = m_ids.find(tag);
	return it != m_ids.end() ? it->second : texture_id{};
}

bool rnd::texture_manager::is_ready(texture_id id) const
{
	const slot* found = find_slot(id);
	return found && found->owner;
}

std::uint32_t rnd::texture_manager::generation_of(texture_id id) const noexcept
{
	const slot* found = find_slot(id);
	return found ? found->generation : 0u;
}

std::uint32_t rnd::texture_manager::use(texture_id id) const noexcept
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::use: main thread only");
	const slot* found = find_slot(id);
	if (!found) {
		return 0u;
	}
	found->last_used = m_upload_frame;
	want_if_runtime(*found);
	return found->generation;
}

rnd::texture_binding rnd::texture_manager::binding(texture_id id) const
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::binding: main thread only");
	const slot* found = find_slot(id);
	if (!found) {
		return {};
	}
	found->last_used = m_upload_frame;
	want_if_runtime(*found);
	return { found->owner.handle(), found->generation };
}

const rnd::driver::texture_header& rnd::texture_manager::info(texture_id id) const
{
	static const driver::texture_header none{};
	const slot* found = find_slot(id);
	return found && found->owner ? drv->info(found->owner.handle()) : none;
}

rnd::texture_id rnd::texture_manager::generate(const res::tag& tag, glm::ivec2 size, rnd::driver::texture_header::TYPE channels, std::vector<unsigned char> data)
{
	// The driver reads width * height * channels bytes from the buffer: a short one would be read past its end.
	// Byte formats only: of a float or depth format the driver reads more than a byte a channel.
	const std::size_t per_pixel = channels == rnd::driver::texture_header::TYPE::R8 ? 1
		: channels == rnd::driver::texture_header::TYPE::RGB8 ? 3
		: channels == rnd::driver::texture_header::TYPE::RGBA8 ? 4 : 0;
	const std::uint64_t needed = size.x > 0 && size.y > 0 ? static_cast<std::uint64_t>(size.x) * static_cast<std::uint64_t>(size.y) * per_pixel : 0;
	if (needed == 0 || data.size() < needed) {
		egLOG_WARN("render/texture", "texture '{}' is not generated: {}x{} needs {} bytes of R8, RGB8 or RGBA8, got {}", tag.view(), size.x, size.y, needed, data.size());
		return {};
	}

	rnd::driver::texture_header header;
	header.data.extent.width = size.x;
	header.data.extent.height = size.y;
	header.data.format = channels;
	header.data.initial_data = data.data();
	header.data.mip_levels = 1;

	return generate(tag, header);
}

bool rnd::texture_manager::update_region(texture_id id, const driver::texture_region& region, std::span<const std::uint8_t> pixels)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::update_region: main thread only");
	const slot* found = find_slot(id);
	if (!found || !found->owner) {
		egLOG_WARN("render/texture", "update_region: texture id {} has no texture", id.index);
		return false;
	}
	const driver::texture_header& header = drv->info(found->owner.handle());
	using type = driver::texture_header::TYPE;
	const std::uint64_t per_pixel = header.data.format == type::R8 ? 1 : header.data.format == type::RGB8 ? 3
		: header.data.format == type::RGBA8 ? 4 : 0;
	if (header.type != driver::TEXTURE_TYPE::TEXTURE_2D || per_pixel == 0) {
		egLOG_WARN("render/texture", "update_region of '{}': only a 2D texture of R8, RGB8 or RGBA8 is updated", found->tag.view());
		return false;
	}
	if (header.data.mip_levels > 1) {
		egLOG_WARN("render/texture", "update_region of '{}': it has {} mip levels and only level 0 would be written",
			found->tag.view(), header.data.mip_levels);
		return false;
	}
	const std::uint64_t right = static_cast<std::uint64_t>(region.x) + region.width;
	const std::uint64_t bottom = static_cast<std::uint64_t>(region.y) + region.height;
	if (region.width == 0 || region.height == 0 || right > header.data.extent.width || bottom > header.data.extent.height
		|| region.z != 0 || region.depth != 1 || region.level != 0 || region.layer != 0 || region.face != 0) {
		egLOG_WARN("render/texture", "update_region of '{}': region {},{} {}x{} (level {}) is not inside the texture of {}x{}",
			found->tag.view(), region.x, region.y, region.width, region.height, region.level, header.data.extent.width,
			header.data.extent.height);
		return false;
	}
	const std::uint64_t needed = static_cast<std::uint64_t>(region.width) * region.height * per_pixel;
	if (pixels.size() != needed) {
		egLOG_WARN("render/texture", "update_region of '{}': {}x{} needs {} bytes, got {}", found->tag.view(), region.width,
			region.height, needed, pixels.size());
		return false;
	}
	drv->update_texture(found->owner.handle(), pixels.data(), region);
	m_upload_bytes_this_frame += needed;
	return true;
}

void rnd::texture_manager::remove(const res::tag& tag)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::remove: main thread only");
	const auto it = m_ids.find(tag);
	if (it == m_ids.end()) {
		return;
	}
	slot& target = m_slots[it->second.index - 1];
	// A tag removed and asked for again may come from a desc this time: generate() sets it back.
	target.origin = texture_origin::desc;
	target.target_problem.clear();
	if (target.job) {
		// A worker is shrinking the old picture: its result is dropped and the next require starts it again.
		target.job.reset();
		m_descriptions.erase(tag);
		++m_generation;
	}
	if (target.owner) {
		empty(target);
		++m_generation; // a render-target resize removes its texture too, which costs one material rebuild (perf only)
	} else if (target.failed && !m_refused.contains(tag)) {
		// Materials ask for a slot only when they compile: the counter makes them ask for it again.
		target.failed = false;
		++target.generation;
		++m_generation;
	}
}

void rnd::texture_manager::set_upload_limits(std::uint32_t count, std::uint64_t bytes)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::set_upload_limits: main thread only");
	m_upload_count_limit = count;
	m_upload_byte_limit = bytes;
}

void rnd::texture_manager::begin_upload_frame()
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::begin_upload_frame: main thread only");
	++m_upload_frame;
	m_uploads_this_frame = 0;
	m_upload_bytes_this_frame = 0;
	m_deferred_this_frame = 0;
	m_evicted_this_frame = 0;
	m_desc_uploaded_this_frame = false;
	reload_wanted_runtime();
	collect_decodes();
	upload_runtime_images(true);
}

void rnd::texture_manager::end_upload_frame()
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::end_upload_frame: main thread only");
	reload_wanted_runtime();
	collect_decodes();
	upload_runtime_images(false);
}

bool rnd::texture_manager::upload_allowed(std::uint64_t bytes) const noexcept
{
	// No frame has started (tools, imports, desc_resave, a test without render frames): nothing would ever reset the count.
	// What the runtime images took does not take the first upload of the frame from the descs (EPIC-65 4.2).
	if (m_upload_frame == 0 || !m_desc_uploaded_this_frame) {
		return true;
	}
	return within_upload_limits(bytes);
}

bool rnd::texture_manager::within_upload_limits(std::uint64_t bytes) const noexcept
{
	if (m_upload_count_limit != 0 && m_uploads_this_frame >= m_upload_count_limit) {
		return false;
	}
	return m_upload_byte_limit == 0 || m_upload_bytes_this_frame + bytes <= m_upload_byte_limit;
}

void rnd::texture_manager::count_upload(std::uint64_t bytes) noexcept
{
	++m_uploads_this_frame;
	m_upload_bytes_this_frame += bytes;
}

std::uint64_t rnd::texture_manager::texture_budget() const noexcept
{
	return m_budget_bytes;
}

void rnd::texture_manager::set_texture_budget(std::uint64_t bytes, std::uint32_t grace_frames)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::set_texture_budget: main thread only");
	m_budget_bytes = bytes;
	// 0 would unload what the frame before drew, every frame.
	m_evict_grace_frames = std::max(grace_frames, 1u);
	m_budget_warned = false;
	m_frames_over_budget = 0;
	m_frames_in_budget = 0;
}

bool rnd::texture_manager::evictable(const slot& s) const noexcept
{
	return s.owner && !s.pinned && (s.origin == texture_origin::desc || s.origin == texture_origin::runtime)
		&& s.last_used + m_evict_grace_frames < m_upload_frame;
}

void rnd::texture_manager::evict_to_budget()
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::evict_to_budget: main thread only");
	if (m_budget_bytes == 0 || m_upload_frame == 0) {
		return;
	}
	if (m_bytes > m_budget_bytes) {
		unload_oldest();
	}
	if (m_bytes > m_budget_bytes) {
		m_frames_in_budget = 0;
		++m_frames_over_budget;
		if (!m_budget_warned && m_frames_over_budget > m_evict_grace_frames) {
			egLOG_WARN("render/texture", "texture budget {} bytes is below the working set: {} bytes stay after unloading the textures "
				"not used in the last {} frames", m_budget_bytes, m_bytes, m_evict_grace_frames);
			m_budget_warned = true;
		}
	} else {
		m_frames_over_budget = 0;
		if (++m_frames_in_budget > m_evict_grace_frames) {
			m_budget_warned = false;
		}
	}
}

void rnd::texture_manager::unload_oldest()
{
	m_evict_candidates.clear();
	std::uint64_t candidate_bytes = 0;
	for (slot& s : m_slots) {
		if (evictable(s)) {
			m_evict_candidates.push_back(&s);
			candidate_bytes += s.bytes;
		}
	}
	if (m_evict_candidates.empty()) {
		return;
	}
	// Hysteresis: a total just over the budget would otherwise unload one texture every frame. When what may not be
	// unloaded (render targets, the textures in use) is over that already, the budget itself is the goal.
	const std::uint64_t below = m_budget_bytes - m_budget_bytes / 10;
	const std::uint64_t goal = m_bytes - candidate_bytes <= below ? below : m_budget_bytes;
	// Used longest ago first; of those, the largest, then the oldest slot.
	std::ranges::sort(m_evict_candidates, [](const slot* a, const slot* b) {
		if (a->last_used != b->last_used) return a->last_used < b->last_used;
		if (a->bytes != b->bytes) return a->bytes > b->bytes;
		return a < b;
	});
	for (slot* s : m_evict_candidates) {
		if (m_bytes <= goal) {
			break;
		}
		// The id stays; the generation grows, so the material instances that sample it compile again and ask for it.
		empty(*s);
		++m_evicted_this_frame;
		++m_evicted_total;
	}
}

void rnd::texture_manager::mark_failed(slot& s)
{
	if (!s.owner && !s.failed) {
		s.failed = true;
		++s.generation;
	}
}

bool rnd::texture_manager::has_failed(texture_id id) const
{
	const slot* found = find_slot(id);
	return found && found->failed;
}

rnd::texture_binding rnd::texture_manager::binding_or_placeholder(texture_id id) const
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::binding_or_placeholder: main thread only");
	const slot* found = find_slot(id);
	if (found) {
		found->last_used = m_upload_frame;
		want_if_runtime(*found);
	}
	if (found && found->owner) {
		return { found->owner.handle(), found->generation };
	}
	const bool failed = found && found->failed;
	driver::texture_owner& placeholder = failed ? m_failed_placeholder : m_loading_placeholder;
	if (!placeholder) {
		placeholder = make_placeholder(failed ? "texture failed placeholder" : "texture loading placeholder", failed ? m_failed_color : m_loading_color);
	}
	return { placeholder.handle(), found ? found->generation : 0u };
}

void rnd::texture_manager::set_placeholder_colors(std::array<std::uint8_t, 4> loading, std::array<std::uint8_t, 4> failed)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::set_placeholder_colors: main thread only");
	m_loading_color = loading;
	m_failed_color = failed;
	// Bound groups keep the handles: the texel changes in place.
	if (m_loading_placeholder) {
		drv->update_texture(m_loading_placeholder.handle(), m_loading_color.data(), driver::texture_region{});
	}
	if (m_failed_placeholder) {
		drv->update_texture(m_failed_placeholder.handle(), m_failed_color.data(), driver::texture_region{});
	}
}

rnd::driver::texture_owner rnd::texture_manager::make_placeholder(const char* name, std::array<std::uint8_t, 4> texel) const
{
	driver::texture_header header;
	header.name = name;
	header.data.extent.width = 1;
	header.data.extent.height = 1;
	header.data.format = driver::texture_header::TYPE::RGBA8;
	header.data.initial_data = texel.data();
	header.min = driver::texture_header::FILTERING::NEAREST;
	header.mag = driver::texture_header::FILTERING::NEAREST;
	return driver::make_texture(*drv, header);
}

void rnd::texture_manager::clear_cache()
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::clear_cache: main thread only");
	bool removed = false;
	for (auto& target : m_slots) {
		if (target.tag.protocol() == res::tag::memory) {
			continue;
		}
		if (target.job) {
			target.job.reset();
			m_descriptions.erase(target.tag);
			removed = true;
		}
		if (target.owner) {
			empty(target);
			removed = true;
		} else if (target.failed && !m_refused.contains(target.tag)) {
			// A file that appeared or was fixed since: asked for again.
			target.failed = false;
			target.target_problem.clear();
			++target.generation;
			removed = true;
		}
	}
	if (removed) {
		++m_generation;
	}
}

rnd::texture_manager::texture_manager(driver::driver_interface* driver, desc::desc_system& d, res::resource_system& res_sys)
	: desc_system(d)
	, m_res_sys(res_sys)
	, drv(driver)
	, m_variants(std::make_unique<variant_state>())
{
}

bool rnd::texture_manager::on_owner_thread() const noexcept
{
	return std::this_thread::get_id() == m_owner_thread;
}

std::uint64_t rnd::texture_manager::generation() const noexcept
{
	return m_generation;
}

void rnd::texture_manager::register_loader(const std::string& txm_type, loader_fn fn)
{
	loaders[txm_type] = std::move(fn);
}

void rnd::texture_manager::unregister_loader(const std::string& txm_type)
{
	loaders.erase(txm_type);
}

void rnd::variant_access::register_loader(texture_manager& textures, const std::string& txm_type, variant_begin_fn begin, variant_finish_fn finish)
{
	ASSERT_MSG(textures.on_owner_thread(), "texture_manager::register_variant_loader: main thread only");
	textures.m_variants->loaders[txm_type] = texture_manager::variant_state::loader{ std::move(begin), std::move(finish) };
}

void rnd::variant_access::set_task_system(texture_manager& textures, ds::task_system* tasks)
{
	ASSERT_MSG(textures.on_owner_thread(), "texture_manager::set_task_system: main thread only");
	textures.m_variants->tasks = tasks;
}

void rnd::texture_manager::finish_variant(texture_id id, const res::res_handle<rnd::texture_desc>& handle)
{
	slot& target = m_slots[id.index - 1];
	const res::tag tag = target.tag;
	const auto loader = m_variants->loaders.find(std::string{ handle->get_type() });
	if (loader == m_variants->loaders.end()) {
		egLOG_ERROR("render/texture", "texture '{}': a variant (?max=N) is made of a 2D texture only, not of '{}'; asked again when its file changes", tag.view(), handle->get_type());
		m_descriptions.erase(tag);
		mark_failed(target);
		return;
	}
	if (!target.job) {
		variant_plan plan = loader->second.begin(handle, target.max_side);
		if (plan.what == variant_plan::state::waiting) return;
		if (plan.what == variant_plan::state::failed || !plan.work) {
			m_descriptions.erase(tag);
			mark_failed(target);
			return;
		}
		auto job = std::make_shared<variant_job>();
		target.job = job;
		using made_t = std::optional<variant_image>;
		const auto report = [job, name = std::string{ tag.view() }](ds::task_status status, const std::string& error, made_t* made) {
			job->delivered = true;
			if (status == ds::task_status::cancelled) return;
			if (status == ds::task_status::ready && made != nullptr && *made) {
				job->image = std::move(*made);
				return;
			}
			job->failed = true;
			egLOG_WARN("render/texture", "texture '{}': its ?max=N variant could not be made{}{}", name, error.empty() ? "" : ": ", error);
		};
		if (m_variants->tasks == nullptr) {
			made_t made;
			std::string error;
			try {
				made = plan.work();
			} catch (const std::exception& failure) {
				error = failure.what();
			}
			report(error.empty() ? ds::task_status::ready : ds::task_status::error, error, &made);
		} else {
			auto task = m_variants->tasks->run(ds::lane::compute, ds::task_desc{ .name = "texture variant", .visible = false }, m_variants->lifetime,
				[work = std::move(plan.work)](ds::task_context& context) {
					context.throw_if_stopped();
					return work();
				});
			job->cancel = [task] { task.cancel(); };
			task.then_main(m_variants->lifetime, [report](ds::task_result<made_t>& result) { report(result.status, result.error, result.value); });
		}
	}
	variant_job& job = *target.job;
	if (!job.delivered) return;

	if (!job.failed && job.image && !upload_allowed(job.image->byte_size())) {
		// Over the frame's limit: the made pixels wait in the job and the slot asks again next frame.
		if (target.deferred_frame != m_upload_frame) {
			target.deferred_frame = m_upload_frame;
			++m_deferred_this_frame;
		}
		return;
	}
	std::optional<variant_image> image = std::move(job.image);
	const bool failed = job.failed;
	target.job.reset();
	m_descriptions.erase(tag);
	driver::texture_owner texture;
	if (!failed && image && image->width > 0 && image->height > 0) texture = loader->second.finish(drv, *handle, std::move(*image));
	if (!texture) {
		mark_failed(target);
		return;
	}
	fill(target, std::move(texture));
	count_upload(target.bytes);
	m_desc_uploaded_this_frame = true;
}

namespace
{
	// RGBA8, the bottom row first, from `height` rows of `channels` bytes a pixel, given the bottom row first or the top.
	std::vector<std::uint8_t> to_rgba_bottom_first(const unsigned char* source, int width, int height, int channels, bool bottom_first)
	{
		const std::size_t w = static_cast<std::size_t>(width);
		const std::size_t h = static_cast<std::size_t>(height);
		const std::size_t c = static_cast<std::size_t>(channels);
		std::vector<std::uint8_t> out(w * h * 4);
		for (std::size_t row = 0; row < h; ++row) {
			const unsigned char* in = source + (bottom_first ? row : h - 1 - row) * w * c;
			std::uint8_t* to = out.data() + row * w * 4;
			for (std::size_t x = 0; x < w; ++x, in += c, to += 4) {
				switch (channels) {
				case 1: to[0] = in[0]; to[1] = in[0]; to[2] = in[0]; to[3] = 255; break;
				case 2: to[0] = in[0]; to[1] = in[0]; to[2] = in[0]; to[3] = in[1]; break;
				case 3: to[0] = in[0]; to[1] = in[1]; to[2] = in[2]; to[3] = 255; break;
				default: to[0] = in[0]; to[1] = in[1]; to[2] = in[2]; to[3] = in[3]; break;
				}
			}
		}
		return out;
	}

	// The limits of a picture file (pct_adapter): no side longer than a GPU takes, no more pixel bytes than it decodes.
	bool fits_a_picture(int width, int height, int channels)
	{
		return width > 0 && height > 0 && channels > 0 && width <= res::image_format::max_picture_side
			&& height <= res::image_format::max_picture_side
			&& static_cast<std::size_t>(width) * static_cast<std::size_t>(height)
				<= res::image_format::max_picture_decoded_bytes / static_cast<std::size_t>(channels);
	}
}

bool rnd::texture_manager::is_runtime_tag(const res::tag& tag) noexcept
{
	return tag.protocol() == res::tag::memory && tag.relative().starts_with("runtime/");
}

std::shared_ptr<rnd::texture_manager::runtime_pixels> rnd::texture_manager::decode_runtime(const std::vector<std::uint8_t>& file)
{
	auto out = std::make_shared<runtime_pixels>();
	if (file.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
		out->error = std::format("{} bytes is too large to decode", file.size());
		return out;
	}
	const int length = static_cast<int>(file.size());
	int width = 0;
	int height = 0;
	int channels = 0;
	if (!img::image::info_from_memory(file.data(), length, width, height, channels)) {
		out->error = "not a decodable image";
		return out;
	}
	// The header first: a few bytes of file can say they are gigabytes of pixels (#928).
	if (!fits_a_picture(width, height, channels)) {
		out->error = std::format("{}x{} with {} channels is too large to decode", width, height, channels);
		return out;
	}
	const img::image picture = img::image::read_from_memory(file.data(), length);
	if (!picture.data()) {
		out->error = "not a decodable image";
		return out;
	}
	out->rgba = to_rgba_bottom_first(picture.data(), picture.width(), picture.height(), picture.channels(),
		picture.flipped() == img::image_flip::vertical);
	out->size = { picture.width(), picture.height() };
	return out;
}

rnd::texture_id rnd::texture_manager::register_image(const res::tag& tag, std::span<const std::byte> encoded, runtime_image_options options)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::register_image: main thread only");
	if (encoded.empty()) {
		egLOG_WARN("render/texture", "runtime image '{}' is not registered: no bytes", tag.view());
		return {};
	}
	const auto* first = reinterpret_cast<const std::uint8_t*>(encoded.data());
	auto file = std::make_shared<std::vector<std::uint8_t>>(first, first + encoded.size());
	return register_runtime(tag, std::move(file), true, { 0, 0 }, options);
}

rnd::texture_id rnd::texture_manager::register_pixels(const res::tag& tag, std::span<const std::uint8_t> rgba, glm::ivec2 size,
	runtime_image_options options)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::register_pixels: main thread only");
	const bool fits = fits_a_picture(size.x, size.y, 4);
	const std::uint64_t needed = fits ? std::uint64_t{ static_cast<std::uint32_t>(size.x) } * static_cast<std::uint32_t>(size.y) * 4 : 0;
	if (!fits || rgba.size() != needed) {
		egLOG_WARN("render/texture", "runtime image '{}' is not registered: {}x{} needs {} bytes of RGBA8, got {}", tag.view(), size.x,
			size.y, needed, rgba.size());
		return {};
	}
	auto pixels = std::make_shared<std::vector<std::uint8_t>>(to_rgba_bottom_first(rgba.data(), size.x, size.y, 4, false));
	return register_runtime(tag, std::move(pixels), false, size, options);
}

rnd::texture_id rnd::texture_manager::register_runtime(const res::tag& tag, std::shared_ptr<const std::vector<std::uint8_t>> copy,
	bool encoded, glm::ivec2 size, runtime_image_options options)
{
	if (!is_runtime_tag(tag)) {
		egLOG_WARN("render/texture", "runtime image '{}' is not registered: its tag must be memory://runtime/...", tag.view());
		return {};
	}
	if (!m_reserved_warned && std::ranges::any_of(options.reserved, [](std::uint8_t byte) { return byte != 0; })) {
		// Later engines give these bytes a meaning: a module that sets them now gets what it did not ask for then.
		egLOG_WARN("render/texture", "runtime image '{}': runtime_image_options::reserved is not zero; it is ignored", tag.view());
		m_reserved_warned = true;
	}
	const texture_id id = slot_of(tag);
	slot& target = m_slots[id.index - 1];
	runtime_image& image = m_runtime_images[tag];
	image.id = id;
	image.options = options;
	unqueue(tag, image);
	// The last registration wins: a decode in flight of an earlier one is dropped, its result unseen.
	if (image.decoding.valid()) {
		image.decoding.cancel();
		image.decoding = {};
		std::erase(m_runtime_decoding, tag);
	}
	image.decoding_file.reset();
	image.decoded.reset();
	image.request = ++m_runtime_requests;
	image.failed = false;
	if (encoded) {
		image.pending_file = std::move(copy);
	} else {
		image.pending_file.reset();
		image.encoded = false;
		image.copy_size = size;
		set_copy(image, std::move(copy));
	}
	if (target.failed && !target.owner) {
		// A released tag or a picture that did not decode: the materials that gave up on the slot ask for it again.
		target.failed = false;
		++target.generation;
		++m_generation;
	}
	reload_runtime(tag, image);
	return id;
}

bool rnd::texture_manager::release(const res::tag& tag)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::release: main thread only");
	const auto found = m_runtime_images.find(tag);
	if (found == m_runtime_images.end()) {
		return false;
	}
	runtime_image& image = found->second;
	image.decoding.cancel();
	unqueue(tag, image);
	set_copy(image, nullptr);
	std::erase(m_runtime_decoding, tag);
	slot& target = m_slots[image.id.index - 1];
	m_runtime_images.erase(found);
	if (target.owner) {
		empty(target);
	}
	target.runtime_wanted = false;
	mark_failed(target);
	++m_generation;
	return true;
}

bool rnd::texture_manager::registration_failed(const res::tag& tag) const
{
	const auto found = m_runtime_images.find(tag);
	return found != m_runtime_images.end() && found->second.failed;
}

void rnd::texture_manager::set_decode_tasks(ds::task_system* tasks)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::set_decode_tasks: main thread only");
	m_decode_tasks = tasks;
}

void rnd::texture_manager::set_runtime_image_max_wait(std::uint32_t frames)
{
	ASSERT_MSG(on_owner_thread(), "texture_manager::set_runtime_image_max_wait: main thread only");
	m_runtime_max_wait = frames;
}

void rnd::texture_manager::set_copy(runtime_image& image, std::shared_ptr<const std::vector<std::uint8_t>> copy)
{
	m_runtime_copy_bytes -= image.copy ? image.copy->size() : 0;
	image.copy = std::move(copy);
	m_runtime_copy_bytes += image.copy ? image.copy->size() : 0;
}

void rnd::texture_manager::reload_runtime(const res::tag& tag, runtime_image& image)
{
	if (image.pending_file) {
		start_decode(tag, image, image.pending_file);
	} else if (!image.copy) {
		return;
	} else if (image.encoded) {
		start_decode(tag, image, image.copy);
	} else {
		queue_upload(tag, image);
	}
}

void rnd::texture_manager::bring_back_runtime(const res::tag& tag, runtime_image& image, slot& target)
{
	if (target.owner || target.failed || image.waiting || image.decoding.valid()) {
		return;
	}
	if (!image.copy && !image.pending_file) {
		egLOG_WARN("render/texture", "pinned runtime image '{}' lost its texture and has no copy: register it again", tag.view());
		mark_failed(target);
		return;
	}
	reload_runtime(tag, image);
}

void rnd::texture_manager::want_if_runtime(const slot& s) const noexcept
{
	if (s.origin == texture_origin::runtime && !s.owner && !s.failed) {
		s.runtime_wanted = true;
		m_runtime_wanted = true;
	}
}

void rnd::texture_manager::reload_wanted_runtime()
{
	if (!m_runtime_wanted) {
		return;
	}
	m_runtime_wanted = false;
	for (auto& [tag, image] : m_runtime_images) {
		slot& target = m_slots[image.id.index - 1];
		if (target.runtime_wanted) {
			target.runtime_wanted = false;
			bring_back_runtime(tag, image, target);
		}
	}
}

void rnd::texture_manager::start_decode(const res::tag& tag, runtime_image& image, std::shared_ptr<const std::vector<std::uint8_t>> file)
{
	ASSERT_MSG(!image.decoding.valid(), "texture_manager::start_decode: a decode of this runtime image is in flight");
	image.decoding_request = image.request;
	image.decoding_file = file;
	if (!m_decode_tasks) {
		take_decoded(tag, image, decode_runtime(*file));
		return;
	}
	image.decoding = m_decode_tasks->run(ds::lane::compute, ds::task_desc{ "decode runtime image", "render", false },
		[file](ds::task_context&) { return decode_runtime(*file); });
	m_runtime_decoding.push_back(tag);
}

void rnd::texture_manager::take_decoded(const res::tag& tag, runtime_image& image, std::shared_ptr<runtime_pixels> pixels)
{
	const auto file = std::exchange(image.decoding_file, nullptr);
	// A file registered over the picture, not its own copy decoded again.
	const bool replacement = file && file != image.copy;
	if (replacement) {
		image.pending_file.reset();
	}
	slot& target = m_slots[image.id.index - 1];
	if (!pixels || !pixels->error.empty()) {
		egLOG_WARN("render/texture", "runtime image '{}' did not decode: {}", tag.view(), pixels ? pixels->error : std::string{ "no result" });
		image.failed = true;
		if (replacement && image.copy && !target.owner) {
			// The picture before it was unloaded meanwhile: it comes back from its copy.
			reload_runtime(tag, image);
			return;
		}
		// A replacement leaves the picture before it; only an empty slot fails.
		mark_failed(target);
		return;
	}
	if (replacement) {
		set_copy(image, file);
		image.encoded = true;
		image.copy_size = { 0, 0 };
	}
	image.decoded = std::move(pixels);
	queue_upload(tag, image);
}

void rnd::texture_manager::collect_decodes()
{
	if (m_runtime_decoding.empty()) {
		return;
	}
	std::vector<res::tag> finished;
	std::erase_if(m_runtime_decoding, [this, &finished](const res::tag& tag) {
		const auto found = m_runtime_images.find(tag);
		if (found == m_runtime_images.end() || !found->second.decoding.valid()) {
			return true;
		}
		if (!found->second.decoding.done()) {
			return false;
		}
		finished.push_back(tag);
		return true;
	});
	// Taken after the list is walked: a failed replacement may start a decode of the copy, which adds to it.
	for (const res::tag& tag : finished) {
		runtime_image& image = m_runtime_images.at(tag);
		const ds::task_handle<std::shared_ptr<runtime_pixels>> done = std::exchange(image.decoding, {});
		if (image.decoding_request != image.request) {
			image.decoding_file.reset();
			continue;
		}
		if (done.status() == ds::task_status::ready) {
			take_decoded(tag, image, done.get());
		} else if (done.status() == ds::task_status::error) {
			egLOG_WARN("render/texture", "runtime image '{}' did not decode: {}", tag.view(), done.error());
			take_decoded(tag, image, nullptr);
		} else {
			image.decoding_file.reset();
		}
	}
}

void rnd::texture_manager::queue_upload(const res::tag& tag, runtime_image& image)
{
	if (image.waiting) {
		return;
	}
	image.waiting = true;
	image.waiting_since = m_upload_frame;
	m_runtime_queue.push_back(tag);
	// No render frame has started (a tool, a test without frames): no limit holds and nothing would come back for it.
	if (m_upload_frame == 0) {
		upload_runtime_images(false);
	}
}

void rnd::texture_manager::unqueue(const res::tag& tag, runtime_image& image)
{
	if (!image.waiting) {
		return;
	}
	image.waiting = false;
	std::erase(m_runtime_queue, tag);
}

std::uint64_t rnd::texture_manager::runtime_upload_bytes(const runtime_image& image) const noexcept
{
	const glm::ivec2 size = image.decoded ? image.decoded->size : image.copy_size;
	return std::uint64_t{ static_cast<std::uint32_t>(size.x) } * static_cast<std::uint32_t>(size.y) * 4;
}

void rnd::texture_manager::upload_runtime_images(bool first_pass)
{
	const bool limited = m_upload_frame != 0;
	const std::uint32_t count_share = m_upload_count_limit / 2;
	const std::uint64_t byte_share = m_upload_byte_limit / 2;
	std::uint32_t count = 0;
	std::uint64_t bytes = 0;
	// First in, first out: a head that does not fit holds the ones behind it, so it is not overtaken for ever.
	while (!m_runtime_queue.empty()) {
		const res::tag& tag = m_runtime_queue.front();
		runtime_image& image = m_runtime_images.at(tag);
		const std::uint64_t size = runtime_upload_bytes(image);
		bool allowed = true;
		if (limited && first_pass) {
			// The first pass takes at most half the frame, so a game that registers many pictures does not starve the scene's
			// textures; one that has waited `m_runtime_max_wait` frames goes first, over the share, as the first upload of the
			// frame (EPIC-65 4.2).
			const bool overdue = count == 0 && m_runtime_max_wait != 0 && m_upload_frame - image.waiting_since >= m_runtime_max_wait;
			allowed = overdue
				|| ((m_upload_count_limit == 0 || count < count_share) && (m_upload_byte_limit == 0 || bytes + size <= byte_share));
		} else if (limited) {
			allowed = m_uploads_this_frame == 0 || within_upload_limits(size);
		}
		if (!allowed) {
			break;
		}
		upload_runtime(tag, image);
		image.waiting = false;
		m_runtime_queue.pop_front();
		++count;
		bytes += size;
	}
	if (limited && !first_pass) {
		for (const res::tag& tag : m_runtime_queue) {
			runtime_image& image = m_runtime_images.at(tag);
			if (image.deferred_frame != m_upload_frame) {
				image.deferred_frame = m_upload_frame;
				++m_deferred_this_frame;
			}
		}
	}
}

void rnd::texture_manager::upload_runtime(const res::tag& tag, runtime_image& image)
{
	const runtime_pixels* decoded = image.decoded.get();
	// The copy of register_image is the file, not pixels: only its decoded pixels are uploaded.
	const std::uint8_t* pixels = decoded ? decoded->rgba.data() : image.copy && !image.encoded ? image.copy->data() : nullptr;
	if (!pixels) {
		return;
	}
	const glm::ivec2 size = decoded ? decoded->size : image.copy_size;
	driver::texture_header header;
	header.name = std::string{ tag.view() };
	header.data.extent.width = static_cast<std::uint32_t>(size.x);
	header.data.extent.height = static_cast<std::uint32_t>(size.y);
	header.data.format = driver::texture_header::TYPE::RGBA8;
	header.data.initial_data = pixels;
	header.data.mip_levels = 1;
	slot& target = m_slots[image.id.index - 1];
	driver::texture_owner made = driver::make_texture(*drv, header);
	image.decoded.reset();
	if (!made) {
		// The picture before it and its copy stay; only an empty slot fails.
		egLOG_WARN("render/texture", "runtime image '{}': the driver made no {}x{} texture", tag.view(), size.x, size.y);
		image.failed = true;
		mark_failed(target);
		return;
	}
	fill(target, std::move(made));
	count_upload(target.bytes);
	target.origin = texture_origin::runtime;
	// Without its copy a pinned picture could not come back: the budget never unloads it.
	target.pinned = image.options.pin;
	if (image.options.pin) {
		set_copy(image, nullptr);
	}
}
