#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/res_diagnostics.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace res { class resource_system; }

namespace edt
{
	// What the load of one `*.font.desc` is now, as the publisher sees it (a port, so the rows are tested without a resource system).
	struct font_load
	{
		// Still loading: nothing is said about the file yet.
		bool pending = false;
		// Why it failed (errors) and what the load noted (warnings); empty for a font that loaded cleanly.
		std::vector<res::diagnostic> diagnostics;
		// Null while pending or when it failed.
		std::shared_ptr<const rnd::font_resource> font;
		// Whatever keeps the load going between two passes (a handle). The publisher holds it only for a font that is still loading or
		// failed: a font that loaded is not kept (its verdict is), so a project of big fonts does not stay in memory to say "no problems".
		std::shared_ptr<void> keep;
		// The files a verdict about this font depends on besides the desc itself: the font file and the whole `__parent` chain, nearest
		// first (#1715: a grandparent's edit changes what the font inherits); the fallbacks are found by the chain walk, which adds their own.
		std::vector<res::tag> depends_on;
	};

	// What the walk over the `__parent` chain is told about one desc: its parent (none: it has none, or it did not load), and `pending`
	// when it is still loading and its parent is not known yet.
	struct font_parent_step
	{
		std::optional<res::tag> parent;
		bool pending = false;
	};
	using font_parent_lookup = std::function<font_parent_step(const res::tag&)>;

	// The most `__parent` links of a font that are followed: the same limit as a timeline's (edt_desc_file_commands.cpp).
	inline constexpr std::size_t k_max_font_ancestors = 16;

	struct font_ancestry
	{
		// Starting at `first`, the nearest first, each once.
		std::vector<res::tag> tags;
		// A desc of the chain is still loading: the rest of it is not known yet.
		bool pending = false;
	};

	// The ancestors of the font `self`, from `first` (its own parent) on, each desc asked for its parent by `parent_of`. Stops at a desc
	// with no parent, at `self` or a desc already met (a cycle: a load refuses one, so this never loops on a real file), after
	// k_max_font_ancestors, and at a desc that is still loading (`pending`).
	font_ancestry font_ancestors(const res::tag& self, const res::tag& first, const font_parent_lookup& parent_of);

	// The font files of the project as the problems of the source "fonts.files" (#1652, EPIC-68 section 4.8): a `.font.desc` that did not load
	// (with the kind and the JSON pointer of the load's diagnostic), a fallback chain that is cut (a cycle, a font that failed, a chain
	// longer than rnd::k_max_font_chain) and a font whose kerning table was left out. Main thread only. The source is "fonts.files" and
	// nothing else: the rows of the atlas and the glyphs (EPIC-68 D, I) are other sources next to it and are never replaced by this one.
	class font_problem_publisher
	{
	public:
		static constexpr const char* source = "fonts.files";
		// The fonts loaded in one pass, the fallbacks they name included (the rest is one row that counts them, or says a chain was not
		// looked at to its end), and the rows kept.
		static constexpr std::size_t k_max_fonts = 64;
		static constexpr std::size_t k_max_rows = 200;

		// The rows of one font: `lookup` gives the loaded font of a tag for its fallback chain (null: not loaded); `with_chain` false leaves
		// the chain's rows out. One row per (severity, JSON pointer, reason): a missing file reported by the desc and by the font file is one.
		static std::vector<problem> to_problems(const res::tag& tag, const font_load& load, const rnd::font_lookup& lookup, bool with_chain = true);

		using lister = std::function<std::vector<res::tag>()>;
		using loader = std::function<font_load(const res::tag&)>;
		// What a file is now as a text that changes when its bytes do (the asset database's record: size, time, identity); empty: no such file.
		using stamper = std::function<std::string(const res::tag&)>;

		// When `revision` (of the asset database) moved: asks `list` for the font files, and judges again only a font whose files (its desc,
		// its font file, the fallbacks it looked at: `stamp` of each) changed or that has not loaded cleanly; the others keep their rows.
		// While a font is still loading and the revision did not move, only the fonts that were loading are asked for again: no listing,
		// no other load. A font that is loading keeps its earlier rows until it settles. Sets the source only when its rows changed;
		// clears it when there is nothing to say.
		void follow(problem_list& problems, std::uint64_t revision, const lister& list, const loader& load, const stamper& stamp);
		// Drops the rows and what holds the fonts; the next follow() starts over.
		void clear(problem_list& problems);
		// Lets go of the handles only, touching no list: for a teardown where the list may be gone already.
		void drop_handles();

		bool loading() const { return m_pending; }

	private:
		// What one font file is as the last pass left it.
		struct entry
		{
			std::vector<problem> rows;
			// The files the rows depend on and their stamps joined; empty: judged again at every new revision (a failed font).
			std::vector<res::tag> deps;
			std::string stamp;
			bool pending = false;
			// A handle of a font that is loading, or of one that failed; never of one that loaded.
			std::vector<std::shared_ptr<void>> keep;
		};

		std::uint64_t m_revision = ~std::uint64_t{ 0 };
		bool m_pending = false;
		bool m_published = false;
		std::vector<problem> m_rows;
		std::vector<res::tag> m_listed;
		std::size_t m_not_loaded = 0;
		std::map<std::string, entry> m_entries;
	};

	// The load of `tag` through the resource system as the publisher asks for it: a request (not blocking), the diagnostics of a failed one.
	font_load load_font(res::resource_system& resources, const res::tag& tag);
}
