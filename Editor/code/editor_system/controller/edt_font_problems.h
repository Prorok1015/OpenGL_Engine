#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/res_diagnostics.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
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
		// Whatever keeps the resource in the cache between two passes (a handle): dropped, the next pass loads the font again.
		std::shared_ptr<void> keep;
	};

	// The font files of the project as the problems of the source "fonts" (#1652, EPIC-68 section 4.8): a `.font.desc` that did not load
	// (with the kind and the JSON pointer of the load's diagnostic), a fallback chain that is cut (a cycle, a font that failed, a chain
	// longer than rnd::k_max_font_chain) and a font whose kerning table was left out. Main thread only.
	class font_problem_publisher
	{
	public:
		static constexpr const char* source = "fonts";
		// The fonts loaded in one pass (the rest is one row that counts them), and the rows kept.
		static constexpr std::size_t k_max_fonts = 64;
		static constexpr std::size_t k_max_rows = 200;

		// The rows of one font: `lookup` gives the loaded font of a tag for its fallback chain (null: not loaded). `chain_pending` is set
		// when the chain met a font that is still loading, whose rows are then left out of this pass.
		static std::vector<problem> to_problems(const res::tag& tag, const font_load& load, const rnd::font_lookup& lookup);

		using lister = std::function<std::vector<res::tag>()>;
		using loader = std::function<font_load(const res::tag&)>;

		// Sets the source when `revision` (of the asset database) differs from the last call, or a load was still pending: asks `list` for
		// the font files and `load` for each (and for the fallbacks they name), and keeps what holds the fonts in the cache. Clears the
		// source when there is nothing to say.
		void follow(problem_list& problems, std::uint64_t revision, const lister& list, const loader& load);
		// Drops the rows and what holds the fonts; the next follow() starts over.
		void clear(problem_list& problems);

		bool loading() const { return m_pending; }

	private:
		std::uint64_t m_revision = ~std::uint64_t{ 0 };
		bool m_pending = false;
		bool m_published = false;
		std::vector<problem> m_rows;
		std::vector<std::shared_ptr<void>> m_keep;
	};

	// The load of `tag` through the resource system as the publisher asks for it: a request (not blocking), the diagnostics of a failed one.
	font_load load_font(res::resource_system& resources, const res::tag& tag);
}
