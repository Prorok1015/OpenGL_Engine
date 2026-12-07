#pragma once

#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_basic_shaper.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_text_layout.h>

#include <cstddef>
#include <cstdint>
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

namespace rnd
{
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

	// The text services of the engine (EPIC-68 sections 4.4 and 4.8), one per engine in its app_data_storage: the
	// layout cache over the default shaper; the glyph rasterizer and the shared atlas join it (US-68-D). Fonts are
	// asked for through the injected resource system and held until their file changes, so a reload gives a new
	// generation and with it new layouts.
	class SNK_API text_services
	{
	public:
		explicit text_services(res::resource_system& resources, std::size_t cache_entries = k_layout_cache_entries);
		~text_services();
		text_services(const text_services&) = delete;
		text_services& operator=(const text_services&) = delete;

		// Main thread: it asks the resource system for the fonts of the chain. A ready layout is shared and cached; one
		// with status not_ready is not cached, ask again when the fonts are in. A size, box or line spacing the layout
		// would read the same way (not finite, not > 0) is laid out and cached as one. `scratch` holds the temporary
		// buffers (the frame allocator in a frame).
		std::shared_ptr<const text_layout> layout(const res::tag& font, const text_request& request,
			std::pmr::memory_resource* scratch);

		std::size_t cached_layouts() const;
		res::tag default_font() const;
		// The thread that built the services: layout() runs there only.
		bool on_owner_thread() const;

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
		};

		static key_view view_of(const cache_key& key);
		font_state require_font(const res::tag& tag);
		void forget_font(const res::tag& tag);
		void report_chain_problems(const res::tag& head, std::uint64_t generation,
			const std::vector<std::string>& problems);
		std::shared_ptr<const text_layout> find_cached(const key_view& key);
		void put_cached(const key_view& key, std::shared_ptr<const text_layout> layout);

		res::resource_system& m_resources;
		const std::size_t m_cache_entries;
		const std::thread::id m_owner = std::this_thread::get_id();

		struct held_font;
		mutable std::mutex m_fonts_mutex;
		std::unordered_map<res::tag, std::shared_ptr<held_font>> m_fonts;
		std::unordered_set<res::tag> m_watched;
		std::set<std::pair<std::string, std::uint64_t>> m_reported_chains;

		mutable std::mutex m_cache_mutex;
		std::unordered_map<cache_key, cache_entry, key_hash, key_equal> m_cache;
		// Most recent first.
		std::list<const cache_key*> m_ages;
	};

	// The font an empty font tag stands for: k_default_font_file under engine://.
	SNK_API res::tag default_font(const res::resource_system& resources);

	// The size of a text before it is drawn (EPIC-68 section 4.4), from the cached layout. Internal to the engine; the
	// export a game module calls is scn::measure_text (US-68-F, #1655). Main thread, as text_services::layout.
	SNK_API text_measure measure_text(text_services& services, const res::tag& font, const text_request& request,
		std::pmr::memory_resource* scratch = std::pmr::get_default_resource());
}
