#pragma once

#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_basic_shaper.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_layout.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>

namespace res
{
	class resource_system;
}

namespace ds
{
	class lifetime;
	class task_system;
}

namespace rnd
{
	class engine_material;
	class material_desc;

	// A perspective view does not draw a text whose em is below this many pixels of its viewport, as judged by distance,
	// not by the angle; an orthographic view draws any size (EPIC-68 section 4.7). cfg fonts/text_min_px.
	inline constexpr float k_default_text_min_px = 8.0f;

	// What to lay out: text_layout_params with one font in place of the chain, which the services walk from its
	// fallbacks.
	struct text_request
	{
		std::string_view text;
		float size = 1.0f;
		glm::vec2 box{ 0.0f };
		text_wrap wrap = text_wrap::word;
		text_overflow overflow = text_overflow::visible;
		std::uint32_t max_lines = 0;
		float line_spacing = 1.0f;
		text_align_h align_h = text_align_h::left;
		text_align_v align_v = text_align_v::top;
	};

	// A laid-out text with the fonts it was laid out with.
	struct text_layout
	{
		glyph_run run;
		// The resolved chain: glyph_quad::font_index indexes it. The fonts stay loaded while the layout is held.
		std::vector<std::shared_ptr<const font_resource>> fonts;
		// A layout from before a font of the chain changed, given while the chain loads again: the changed font, or a
		// fallback it names now (#1713). Ask again.
		bool stale = false;
	};

	struct text_measure
	{
		// The laid-out text: the widest line and the lines' height, in the units of `size`.
		glm::vec2 size{ 0.0f };
		std::uint32_t lines = 0;
		bool truncated = false;
		// False while a font of the chain loads: the rest is zero, not a guess.
		bool ready = false;
		// Ready, but no font of the chain loaded (a missing or broken file, no font support in the build): nothing
		// was laid out.
		bool font_missing = false;
	};

	inline constexpr std::size_t k_layout_cache_entries = 4096;
	// The font an empty font tag stands for, as a file of engine:// (res::resource_system::engine_file).
	inline constexpr std::string_view k_default_font_file = "fonts/NotoSans-Regular.font.desc";

	// The text services of the engine (EPIC-68 sections 4.2, 4.4 and 4.8), one per engine in its app_data_storage: the
	// layout cache over the default shaper, the shared glyph atlas and its feeder (US-68-D). Fonts are asked for
	// through the injected resource system and held until their file changes, so a reload gives a new generation and
	// with it new layouts and a cleared atlas. Each font tag has a stable id in the atlas.
	class SNK_API text_services
	{
	public:
		// "Main thread" below is the thread that constructs the services; the methods so marked assert they run on it.
		explicit text_services(res::resource_system& resources, std::size_t cache_entries = k_layout_cache_entries);
		// `atlas_options`: cfg fonts/atlas_max_bytes and the page size of the glyph atlas.
		text_services(res::resource_system& resources, std::size_t cache_entries, const glyph_atlas_options& atlas_options);
		// `atlas_ports`: how the atlas's pages reach the GPU; whatever they call outlives the services.
		text_services(res::resource_system& resources, std::size_t cache_entries, const glyph_atlas_options& atlas_options,
			glyph_atlas_ports atlas_ports);
		// Cancels the glyph batches in flight, then goes: no done of a worker_port runs after it.
		~text_services();
		text_services(const text_services&) = delete;
		text_services& operator=(const text_services&) = delete;

		// Main thread: it asks the resource system for the fonts of the chain. A ready layout is shared and cached; one
		// with status not_ready is not cached, ask again when the fonts are in. When a font of the chain changed, the
		// layout from before the change comes back, marked stale, while the chain loads again. A size, box or line spacing the layout
		// would read the same way (not finite, not > 0) is laid out and cached as one. `scratch` holds the temporary
		// buffers (the frame allocator in a frame).
		std::shared_ptr<const text_layout> layout(const res::tag& font, const text_request& request,
			std::pmr::memory_resource* scratch);

		std::size_t cached_layouts() const;
		// Layouts kept from before a font change until their request is laid out again or the font's new load is laid
		// out with. One no text asks for again stays, with its fonts, until the cache's limit evicts it.
		std::size_t deferred_layouts() const;
		res::tag default_font() const;
		// The thread that built the services: layout() and the glyph calls run there only.
		bool on_owner_thread() const noexcept;

		// Main thread. Until a rasterizer is set, glyph requests wait in the atlas and nothing fails. Another call
		// replaces the feeder: the batches of the old one are cancelled and their glyphs can be requested again; an
		// empty rasterizer or port leaves none.
		void set_glyph_rasterizer(std::shared_ptr<const glyph_rasterizer_interface> rasterizer,
			glyph_atlas_feeder::task_port tasks, glyph_feeder_limits limits = {});
		// A task port for set_glyph_rasterizer of this service: the work runs on ds::lane::compute of `tasks`, done
		// through then_main, both bound to the service's lifetime, so after the service is destroyed no work starts and
		// no done is called. `tasks` outlives the service.
		glyph_atlas_feeder::task_port worker_port(ds::task_system& tasks);

		// Main thread: asks the atlas for every glyph of `layout` it has no cell for. The glyphs of a font that is no
		// longer the current load of its tag are skipped: they are of the old file.
		void request_glyphs(const text_layout& layout);
		// Main thread: the cell of a glyph of `layout`, nullptr while it has none (see glyph_cell::ready) or when its
		// font is no longer the current load. Good until the atlas's generation changes.
		const glyph_cell* glyph(const text_layout& layout, const glyph_quad& quad) const;
		// Main thread: whether a glyph of `layout` that has no ready cell may still get one. Not one the atlas refused, nor any
		// while there is no rasterizer.
		bool glyph_is_coming(const text_layout& layout, const glyph_quad& quad) const;
		// Grows with every change of the file of a font asked for before.
		std::uint64_t font_changes() const noexcept { return m_font_changes.load(std::memory_order_relaxed); }
		// Main thread: whether a material text_material gave null for is on its way.
		bool materials_are_loading() const;
		// Once a frame on the main thread: feeds the requested glyphs to the rasterizer, collects the atlas's problems.
		void tick();
		// Main thread: glyph_atlas::flush_uploads (the extract stage).
		std::size_t flush_glyph_uploads();
		const glyph_atlas& atlas() const noexcept;
		// Main thread: the engine's material that draws a text of `mode`, asked for on the first call; null until loaded.
		std::shared_ptr<material_desc> text_material(text_render_mode mode);
		texture_id page_texture(std::uint32_t page) const;
		float min_pixels() const noexcept { return m_min_pixels; }
		void set_min_pixels(float pixels) noexcept { m_min_pixels = pixels; }
		// What the atlas reported since its last clear (an atlas full, a glyph that cannot be rasterized), for the
		// fonts source of Problems. problems_generation changes whenever the list does.
		const std::vector<atlas_problem>& problems() const noexcept;
		std::uint64_t problems_generation() const noexcept;
		// Main thread: the tag the atlas knows `id` (atlas_problem::font) as; an empty tag for an id never given out (an id stays with its tag when the font is reloaded or forgotten).
		res::tag glyph_font_tag(std::uint64_t id) const;

	private:
		using font_list = std::vector<std::shared_ptr<const font_resource>>;

		// Floats as the layout reads them, compared by their bits, so that equal requests are one key.
		struct layout_style
		{
			float size = 0.0f;
			glm::vec2 box{ 0.0f };
			text_wrap wrap = text_wrap::word;
			text_overflow overflow = text_overflow::visible;
			std::uint32_t max_lines = 0;
			float line_spacing = 0.0f;
			text_align_h align_h = text_align_h::left;
			text_align_v align_v = text_align_v::top;

			bool operator==(const layout_style& other) const;
		};

		// A key borrowed from the request: a cache hit copies nothing.
		struct key_view
		{
			std::string_view text;
			std::span<const std::shared_ptr<const font_resource>> fonts;
			layout_style style;
		};

		struct cache_key
		{
			std::string text;
			font_list fonts;
			layout_style style;
		};

		struct key_hash
		{
			using is_transparent = void;
			std::size_t operator()(const key_view& key) const;
			std::size_t operator()(const cache_key& key) const;
		};

		struct key_equal
		{
			using is_transparent = void;
			bool operator()(const key_view& a, const key_view& b) const;
			bool operator()(const cache_key& a, const cache_key& b) const;
			bool operator()(const key_view& a, const cache_key& b) const;
			bool operator()(const cache_key& a, const key_view& b) const;
		};

		struct cache_entry
		{
			std::shared_ptr<const text_layout> layout;
			std::list<const cache_key*>::iterator age;
			// The font asked for: a deferred layout is found by it while the chain loads.
			res::tag head;
		};

		// A request by the font asked for, not by the loads of the chain, which are not all in while it loads.
		struct deferred_key
		{
			res::tag head;
			std::string text;
			layout_style style;

			bool operator==(const deferred_key& other) const = default;
		};

		struct deferred_hash
		{
			std::size_t operator()(const deferred_key& key) const;
		};

		struct deferred_entry
		{
			std::shared_ptr<const text_layout> layout;
			std::list<const deferred_key*>::iterator age;
		};

		static key_view view_of(const cache_key& key);
		font_state require_font(const res::tag& tag);
		void forget_font(const res::tag& tag);
		void report_chain_problems(const res::tag& head, std::uint64_t generation,
			const std::vector<std::string>& problems);
		// Also drops the layout kept for the request, under the same lock.
		std::shared_ptr<const text_layout> find_cached(const res::tag& head, const key_view& key);
		void put_cached(const res::tag& head, const key_view& key, std::shared_ptr<const text_layout> layout);
		// Under m_cache_mutex.
		void trim_cache();
		std::shared_ptr<const text_layout> find_deferred(const res::tag& head, std::string_view text,
			const layout_style& style);
		void drop_deferred_locked(const res::tag& head, std::string_view text, const layout_style& style);
		// The deferred layouts laid out with a load of `tag` older than `generation`.
		void drop_deferred_using(const res::tag& tag, std::uint64_t generation);
		// A font that loaded before and failed after a change: its cells and the layouts kept for it go.
		void forget_failed_font(const res::tag& tag);
		// The id of the tag in the atlas, made on first use; 0 for a tag that has none.
		std::uint64_t glyph_font_id(const res::tag& tag);
		std::uint64_t known_glyph_font_id(const res::tag& tag) const;
		// The atlas's id of `font` when it is the load the atlas has; 0 otherwise.
		std::uint64_t current_glyph_font_id(const font_resource& font) const;
		// A load of a font newer than the one the atlas has: the atlas, the feeder and the lookup learn it together.
		void note_glyph_font(const std::shared_ptr<const font_resource>& font);
		void forget_glyph_font(const res::tag& tag);
		glyph_font_source glyph_font_of(std::uint64_t id) const;

		res::resource_system& m_resources;
		const std::size_t m_cache_entries;

		struct held_font;
		mutable std::mutex m_fonts_mutex;
		std::unordered_map<res::tag, std::shared_ptr<held_font>> m_fonts;
		std::unordered_set<res::tag> m_watched;
		std::atomic<std::uint64_t> m_font_changes{ 0 };
		std::set<std::pair<std::string, std::uint64_t>> m_reported_chains;

		mutable std::mutex m_cache_mutex;
		std::unordered_map<cache_key, cache_entry, key_hash, key_equal> m_cache;
		// Most recent first.
		std::list<const cache_key*> m_ages;

		// Glyph state, main thread only.
		std::unordered_map<res::tag, std::uint64_t> m_glyph_font_ids;
		std::uint64_t m_next_glyph_font_id = 1;
		// The load of each id the atlas has, what the feeder's lookup reads.
		std::unordered_map<std::uint64_t, std::shared_ptr<const font_resource>> m_glyph_fonts;
		std::vector<atlas_problem> m_problems;
		std::uint64_t m_problems_generation = 0;
		std::uint64_t m_problems_atlas_generation = 0;
		// By text_render_mode.
		std::array<std::unique_ptr<engine_material>, 2> m_materials;
		// ~text_services resets them in this order: the feeder (it cancels its batches), the lifetime its port's tasks
		// are bound to, the atlas.
		std::function<texture_id(std::uint32_t)> m_page_texture;
		float m_min_pixels = k_default_text_min_px;
		std::unique_ptr<glyph_atlas> m_atlas;
		std::unique_ptr<glyph_atlas_feeder> m_feeder;
		std::unique_ptr<ds::lifetime> m_tasks_lifetime;
		std::thread::id m_owner_thread;
		std::vector<std::uint64_t> m_glyph_ids_scratch;
		// Under m_cache_mutex. Most recent first; evicted before any live layout.
		std::unordered_map<deferred_key, deferred_entry, deferred_hash> m_deferred;
		std::list<const deferred_key*> m_deferred_ages;
	};

	// The font an empty font tag stands for: k_default_font_file under engine://.
	SNK_API res::tag default_font(const res::resource_system& resources);

	// The size of a text before it is drawn (EPIC-68 section 4.4), from the cached layout. Internal to the engine; the
	// export a game module calls is scn::measure_text (US-68-F, #1655). Main thread, as text_services::layout.
	SNK_API text_measure measure_text(text_services& services, const res::tag& font, const text_request& request,
		std::pmr::memory_resource* scratch = std::pmr::get_default_resource());
}
