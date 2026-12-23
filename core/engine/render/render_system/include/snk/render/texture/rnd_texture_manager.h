#pragma once
#include <snk/common/common.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/model_codec/res_tag.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_texture_interface.h>
#include <snk/driver/rnd_texture_owner.h>
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/render/texture/rnd_texture_id.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <snk/common/snk_api.h>

namespace res { class resource_system; }

namespace rnd
{
	// An estimate of the video memory of a texture (EPIC-65 #1606): width x height (x depth of a 3D texture) x bytes per pixel of
	// its format as the driver stores it, over its mip levels (at most the full chain), times the layers of an array, times 6 for
	// a cube map. The driver may align and store it otherwise; GL has no exact query.
	SNK_API std::uint64_t texture_bytes(const driver::texture_header& header);

	// The tag of the downscaled variant of `base` whose longest side is at most `max_side` (1..16384): `<base>?max=N` (#1611). A tag
	// of that form given to texture_manager::require is a slot of its own, made from the same desc and picture, shrunk on a worker.
	SNK_API res::tag texture_variant_tag(const res::tag& base, std::uint32_t max_side);

	struct texture_stats
	{
		std::uint64_t bytes = 0;
		std::uint32_t slots = 0;
		std::uint32_t filled = 0;
		// Textures the video memory budget unloaded at the start of this frame (#1608), and uploads it deferred (#1607).
		std::uint32_t evicted_this_frame = 0;
		std::uint32_t deferred_this_frame = 0;
		// CPU copies of runtime images; filled by US-65-E (#1610), zero until then.
		std::uint64_t cpu_copy_bytes = 0;
	};

	// How a runtime image is registered (#1610): passed by value to register_image / register_pixels, so it is in the module
	// layout key, frozen by size. A new field takes bytes of `reserved` (the size stays 8): minor. Any other change: major.
	struct runtime_image_options
	{
		// v1: first come, first served; there so an order can come without a change of layout.
		std::uint8_t priority = 0;
		// The texture only, no copy on the CPU: never evicted, and lost for good if its slot is emptied.
		bool pin = false;
		// Zero; read as the defaults of the fields added later.
		std::uint8_t reserved[6] = {};
	};
	static_assert(sizeof(runtime_image_options) == 8 && alignof(runtime_image_options) == 1);

	struct texture_memory_entry
	{
		res::tag tag;
		std::uint64_t bytes = 0;
		std::uint32_t width = 0;
		std::uint32_t height = 0;
	};

	// The textures of the renderer, by tag. A tag has a slot (a texture_id) from the first time it is asked for:
	// the slot keeps its id while the texture behind it is loaded, replaced (reload, render-target resize) or
	// removed, and its generation grows with each of those. Everything that holds a texture across frames holds
	// the id and asks binding() for the handle when it draws.
	//
	// Main thread only, the thread that made the manager: it takes no lock. The extract stage, the passes and the
	// editor run there, and a request from another thread (viewport.capture through MCP) is marshalled to it first.
	class SNK_API texture_manager final : public texture_resolver
	{
	public:
		// Returns an empty owner while the texture cannot be made yet (the manager asks again later).
		using loader_fn = std::function<driver::texture_owner(driver::driver_interface* drv, const rnd::texture_desc& txm)>;
		texture_manager(driver::driver_interface* driver, desc::desc_system& d, res::resource_system& res_sys);
		~texture_manager() override;

		// dllexport instantiates the implicit copy members, which cannot compile with move-only values
		texture_manager(const texture_manager&) = delete;
		texture_manager& operator=(const texture_manager&) = delete;

		// The slot of `tag` (made on the first ask). Starts the load when the texture is not there yet; the slot
		// has no handle until it is loaded (is_ready), and its generation grows when it arrives.
		texture_id require(const res::tag& tag);
		// Makes the texture of `tag` from `header` if the slot has none; the slot keeps the texture it has otherwise.
		texture_id generate(const res::tag& tag, rnd::driver::texture_header header);
		// The same for a 2D texture of `size` in format `channels` with `data` as its pixels.
		texture_id generate(const res::tag& tag, glm::ivec2 size, rnd::driver::texture_header::TYPE channels, std::vector<unsigned char> data);
		// Writes `pixels` (R8, RGB8 or RGBA8 as the texture is, row after row) into `region` of level 0 of the slot's 2D texture.
		// False, with a WARN "render/texture", for an id with no texture, a texture with mips (only level 0 would be written,
		// the other levels would go stale), a region empty or outside it, or a wrong pixel count.
		// Its bytes count in the frame's upload bytes (not as an upload); it is never deferred.
		bool update_region(texture_id id, const driver::texture_region& region, std::span<const std::uint8_t> pixels);
		// The slot of `tag` if it was asked for, otherwise no id. The slot may be empty.
		texture_id id_of(const res::tag& tag) const;
		// Whether the slot has a texture now.
		bool is_ready(texture_id id) const;
		// The slot's generation: it grows when its texture is made, replaced, unloaded or removed. 0 for no slot.
		std::uint32_t generation_of(texture_id id) const noexcept;
		// generation_of, and the texture counts as used in this frame for the budget: a material instance in use samples it.
		std::uint32_t use(texture_id id) const noexcept;

		texture_binding binding(texture_id id) const override;
		// The slot's texture, or a 1x1 placeholder of the manager while it has none (#1609): "loading" for a slot still
		// loading, "failed" for one whose desc or picture did not load. Not a texture_resolver function: its vtable stays.
		texture_binding binding_or_placeholder(texture_id id) const;
		// Whether the slot's texture did not load (its desc, a picture or a face, or the loader took none of it); it is asked
		// for again only when one of its files changes, it is removed, or clear_cache runs.
		bool has_failed(texture_id id) const;
		// RGBA8 colours of the two placeholders (render/texture_placeholder_loading and _failed in cfg).
		void set_placeholder_colors(std::array<std::uint8_t, 4> loading, std::array<std::uint8_t, 4> failed);

		// The uploads a frame may make from loaded descs (#1607): at most `count` textures and `bytes` bytes, 0 for no limit
		// (render/texture_uploads_per_frame, render/texture_upload_mb_per_frame). The first upload of a frame always goes;
		// one over the limit waits, its slot empty, for a later frame. generate() is not counted. The limit holds only from the
		// first begin_upload_frame: code that runs no render frames (tools, imports, tests) uploads without one. Once frames
		// run, require() calls outside them share the last frame's count: past the limit they wait for the next frame.
		void set_upload_limits(std::uint32_t count, std::uint64_t bytes);
		// Starts a frame's count (render_system::begin_frame); runtime images waiting take their share first (EPIC-65 4.2).
		void begin_upload_frame();
		// Ends a frame's uploads (render_system::render_frame, after the materials asked for their textures): runtime images
		// take what the descs left of the frame's limit.
		void end_upload_frame();

		// Runtime images (#1610, EPIC-65 4.5): pictures a game makes while it runs, under a memory://runtime/ tag, drawn by their
		// texture_id like any texture. The same tag again replaces the picture in place: the id stays, the old picture shows
		// until the new one is uploaded, then the slot's generation grows. Uploads share the frame's limit. No id, with a WARN
		// "render/texture", for another tag or input it cannot take; the slot of a picture that does not decode fails.
		// `encoded`: a PNG or JPEG file in memory, decoded on the decode tasks (set_decode_tasks), else on the calling thread.
		texture_id register_image(const res::tag& tag, std::span<const std::byte> encoded, runtime_image_options options = {});
		// `rgba`: size.x * size.y RGBA8 pixels, the top row first, as in a file.
		texture_id register_pixels(const res::tag& tag, std::span<const std::uint8_t> rgba, glm::ivec2 size,
			runtime_image_options options = {});
		// Drops the runtime image of `tag`, its CPU copy and its texture. The slot stays and shows the failed placeholder until
		// the tag is registered again. False for a tag with no runtime image.
		bool release(const res::tag& tag);
		// Whether the last registration of `tag` gave no picture (its file did not decode, the driver made no texture), also
		// while the slot shows the picture before it. False while it is under way and for a tag with no runtime image.
		bool registration_failed(const res::tag& tag) const;
		// The workers that decode register_image's pictures (lane compute); null decodes them on the calling thread.
		void set_decode_tasks(ds::task_system* tasks);
		// The upload frames a runtime image may wait before it goes first in a frame, over its share
		// (render/runtime_image_max_wait_frames); 0 never.
		void set_runtime_image_max_wait(std::uint32_t frames);
		// The video memory the textures may take (#1608), 0 for no budget (render/texture_budget_mb). Over it, the start of a
		// frame unloads the textures used longest ago until the total is 10 % under the budget, or only under the budget when
		// the textures it may not unload already take more than that. Kept: textures of generate() (render targets,
		// thumbnails) and those used in the last `grace_frames` frames (render/texture_evict_grace_frames, at least 1). Used:
		// sampled by a material instance asked for in the frame, or bound. An unloaded texture keeps its id; it is drawn with
		// the loading placeholder and loads again when its material asks. The budget holds only once render frames run.
		void set_texture_budget(std::uint64_t bytes, std::uint32_t grace_frames);
		std::uint64_t texture_budget() const noexcept { return m_budget_bytes; }
		// What the slot's texture is (size, format, usage); an empty header while the slot has none.
		const driver::texture_header& info(texture_id id) const;

		// Why the slot of a desc cannot be a camera's target (#1624): the desc did not load, or describes a picture or a target
		// nobody can draw into. Empty for one that can, and while it loads. A desc describes a render target when its usage has
		// "color_target" and it names no picture.
		std::string_view render_target_problem(texture_id id) const;
		// The slot of `tag`, made without asking for its texture: for a target that a pass makes later in the frame.
		texture_id reserve(const res::tag& tag);
		// Whether the slot holds the render target its desc describes; its size is the desc's.
		bool is_described_target(texture_id id) const;

		// Whether the calling thread is the one the manager belongs to (the one that made it).
		bool on_owner_thread() const noexcept;

		// Destroys the texture of `tag`; the slot and its id stay (its generation grows).
		void remove(const res::tag& tag);
		// Destroys every texture that is not a memory:// one; the slots stay.
		void clear_cache();

		// Bumped whenever a texture was destroyed (remove, clear_cache), so a compiled material looks again. This is
		// not only a cost: require() starts a load only when the material compiles, so a slot emptied by a resource
		// change or render-target resize is asked for again when this counter changes. Bind groups key by
		// (id, slot generation) and rebuild once the replacement arrives.
		std::uint64_t generation() const noexcept;

		texture_stats stats() const;
		// The `count` filled slots of the most bytes, the largest first. For the engine's render.textures, not for modules;
		// allocates, not a per-frame call.
		std::vector<texture_memory_entry> largest(std::size_t count) const;

		void register_loader(const std::string& txm_type, loader_fn fn);
		void unregister_loader(const std::string& txm_type);
	protected:
		struct variant_job;
		struct variant_state;
		friend struct variant_access;

		// Where a slot's texture comes from: what may unload it and how it comes back (#1608).
		enum class texture_origin : std::uint8_t
		{
			desc,
			generated,
			// A runtime image (#1610): made again from its CPU copy, unless pinned.
			runtime,
			// A render target of a desc's size (#1624): what was drawn into it is lost with it, so the budget keeps it.
			target,
		};

		struct slot
		{
			res::tag tag;
			driver::texture_owner owner;
			std::uint32_t generation = 1;
			std::vector<res::tag> files;
			std::uint64_t bytes = 0;
			bool failed = false;
			// The upload frame this slot was last counted as deferred in.
			std::uint64_t deferred_frame = 0;
			// The desc the texture is made from: `tag` itself, or `tag` without its ?max=N (#1611).
			res::tag source;
			std::uint32_t max_side = 0;
			// Why the tag's query is not understood; the slot stays failed.
			std::string tag_problem;
			// Why the desc, which asks for a render target, describes none; the slot stays failed.
			std::string target_problem;
			// The worker that is shrinking the picture; dropped (its result with it) when the slot is emptied or removed.
			std::shared_ptr<variant_job> job;
			texture_origin origin = texture_origin::desc;
			// Never unloaded by the budget; set by the runtime images of #1610.
			bool pinned = false;
			// The upload frame the slot was last asked for, drawn or filled in; binding() is const, so mutable.
			mutable std::uint64_t last_used = 0;
			// An unloaded runtime image drawn by its id (use, binding): made again from its copy at the next pass (#1610).
			mutable bool runtime_wanted = false;
		};

		texture_id slot_of(const res::tag& tag);
		const slot* find_slot(texture_id id) const noexcept;
		// Puts a made texture into its slot: the generation grows.
		void fill(slot& s, driver::texture_owner texture);
		// Destroys the texture of a slot and keeps the slot.
		void empty(slot& s);
		// A slot whose texture did not load: not asked for again until remove (its file changed).
		void mark_failed(slot& s);
		driver::texture_owner make_placeholder(const char* name, std::array<std::uint8_t, 4> texel) const;
		void track_files(texture_id id, const texture_desc* description = nullptr);
		void on_file_changed(const res::tag& file);
		// The work of a slot that is a ?max=N variant: asks the loader for the work, starts it, takes its pixels and uploads them.
		void finish_variant(texture_id id, const res::res_handle<rnd::texture_desc>& handle);
		void make_render_target(texture_id id, const texture_desc& description);

		mutable std::unordered_map<std::string, loader_fn> loaders;
		std::unordered_map<res::tag, texture_id> m_ids;
		std::vector<slot> m_slots; // m_slots[id.index - 1]
		// In-flight descriptions only; watches retain dependency edges after GPU upload.
		std::unordered_map<res::tag, res::res_handle<rnd::texture_desc>> m_descriptions;
		std::unordered_set<res::tag> m_refused;
		std::unordered_map<res::tag, std::vector<texture_id>> m_file_users;
		desc::desc_system& desc_system;
		res::resource_system& m_res_sys;
		driver::driver_interface* drv = nullptr;
		std::thread::id m_owner_thread = std::this_thread::get_id();
		std::uint64_t m_generation = 0;
		std::uint64_t m_bytes = 0;
		std::uint32_t m_filled = 0;
		std::uint32_t m_upload_count_limit = 0;
		std::uint64_t m_upload_byte_limit = 0;
		// The frames begin_upload_frame numbered; 0 until the first, when no limit holds.
		std::uint64_t m_upload_frame = 0;
		std::uint32_t m_uploads_this_frame = 0;
		std::uint64_t m_upload_bytes_this_frame = 0;
		std::uint32_t m_deferred_this_frame = 0;
		std::uint64_t m_budget_bytes = 0;
		std::uint32_t m_evict_grace_frames = 2;
		std::uint32_t m_evicted_this_frame = 0;
		// Frames in a row the total stayed over the budget, and in it; the warning "budget below the working set" comes
		// once the total stayed over it for more than the grace frames, and again only after it stayed in it that long.
		std::uint32_t m_frames_over_budget = 0;
		std::uint32_t m_frames_in_budget = 0;
		bool m_budget_warned = false;
		std::vector<slot*> m_evict_candidates;
		std::vector<texture_id> m_new_targets;
		std::array<std::uint8_t, 4> m_loading_color{ 128, 128, 128, 255 };
		std::array<std::uint8_t, 4> m_failed_color{ 255, 0, 255, 255 };
		mutable driver::texture_owner m_loading_placeholder;
		mutable driver::texture_owner m_failed_placeholder;
		// Declared last: destroyed first, cancels the workers that still shrink pictures (#1611).
		std::unique_ptr<variant_state> m_variants;

	private:
		friend class render_system;
		// Unloads the textures drawn longest ago while the total is over the budget; render_system::begin_frame calls it
		// right after begin_upload_frame.
		void evict_to_budget();
		void unload_oldest();
		// Clears the render targets made since the last call: nobody drew into them yet, and a material may show them.
		void clear_new_targets();
		// Fills the mips of a render target whose desc asks for them (`mip_levels`), after the last view of a frame that draws
		// into it; nothing for any other texture.
		void build_target_mips(texture_id id);
		bool evictable(const slot& s) const noexcept;
		// Whether the frame may make another upload of `bytes` (estimated from the pictures before it is made).
		bool upload_allowed(std::uint64_t bytes) const noexcept;
		// The same without "the first upload of a frame always goes".
		bool within_upload_limits(std::uint64_t bytes) const noexcept;
		void count_upload(std::uint64_t bytes) noexcept;

		// RGBA8, the bottom row first, as the driver takes a picture.
		struct runtime_pixels
		{
			std::vector<std::uint8_t> rgba;
			glm::ivec2 size{ 0, 0 };
			std::string error;
		};

		struct runtime_image
		{
			texture_id id;
			runtime_image_options options;
			// What the picture is made again from: the encoded file of register_image, the pixels of register_pixels.
			// Shared with a decode in flight; null once a pinned picture is uploaded.
			std::shared_ptr<const std::vector<std::uint8_t>> copy;
			bool encoded = false;
			glm::ivec2 copy_size{ 0, 0 };
			// A file registered over the picture: it becomes the copy only once it decodes, so one that does not leaves the
			// picture before it, and its copy, as they were.
			std::shared_ptr<const std::vector<std::uint8_t>> pending_file;
			// The file the decode in flight reads (the pending one or the copy).
			std::shared_ptr<const std::vector<std::uint8_t>> decoding_file;
			// Grows with each registration of the tag: a decode of an older one is dropped.
			std::uint64_t request = 0;
			std::uint64_t decoding_request = 0;
			ds::task_handle<std::shared_ptr<runtime_pixels>> decoding;
			// Decoded pixels waiting for their upload (register_image); register_pixels waits with `copy`.
			std::shared_ptr<runtime_pixels> decoded;
			bool waiting = false;
			std::uint64_t waiting_since = 0;
			std::uint64_t deferred_frame = 0;
			// Of the last registration; stays when the picture before it is made again from its copy.
			bool failed = false;
		};

		static bool is_runtime_tag(const res::tag& tag) noexcept;
		// Any thread: what pct_adapter does for a picture file, to RGBA8; `error` says why when it did not decode.
		static std::shared_ptr<runtime_pixels> decode_runtime(const std::vector<std::uint8_t>& file);
		texture_id register_runtime(const res::tag& tag, std::shared_ptr<const std::vector<std::uint8_t>> copy, bool encoded,
			glm::ivec2 size, runtime_image_options options);
		// Makes the picture again from its pending file or its copy: decodes it or puts it in the upload queue.
		void reload_runtime(const res::tag& tag, runtime_image& image);
		// An empty slot of a runtime image asked for (require) or drawn (use, binding): made again from its copy, or failed
		// when a pinned one has none.
		void bring_back_runtime(const res::tag& tag, runtime_image& image, slot& target);
		void reload_wanted_runtime();
		// A drawn slot of an unloaded runtime image asks to be made again (it is const: whoever draws holds only the id).
		void want_if_runtime(const slot& s) const noexcept;
		void start_decode(const res::tag& tag, runtime_image& image, std::shared_ptr<const std::vector<std::uint8_t>> file);
		void take_decoded(const res::tag& tag, runtime_image& image, std::shared_ptr<runtime_pixels> pixels);
		void queue_upload(const res::tag& tag, runtime_image& image);
		void unqueue(const res::tag& tag, runtime_image& image);
		void collect_decodes();
		// One pass over the queue: the first of a frame (its share, the oldest past its wait first) or the second (the rest).
		void upload_runtime_images(bool first_pass);
		void upload_runtime(const res::tag& tag, runtime_image& image);
		std::uint64_t runtime_upload_bytes(const runtime_image& image) const noexcept;
		void set_copy(runtime_image& image, std::shared_ptr<const std::vector<std::uint8_t>> copy);

		std::unordered_map<res::tag, runtime_image> m_runtime_images;
		// The waiting runtime images, the longest waiting first.
		std::deque<res::tag> m_runtime_queue;
		std::vector<res::tag> m_runtime_decoding;
		ds::task_system* m_decode_tasks = nullptr;
		std::uint32_t m_runtime_max_wait = 30;
		std::uint64_t m_runtime_copy_bytes = 0;
		std::uint64_t m_runtime_requests = 0;
		// A slot set runtime_wanted since the last pass.
		mutable bool m_runtime_wanted = false;
		bool m_reserved_warned = false;
		// Whether a desc texture was uploaded this frame: the first one always goes, whatever the runtime images took.
		bool m_desc_uploaded_this_frame = false;
	};

}
