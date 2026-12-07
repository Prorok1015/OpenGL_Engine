#include <snk/render/text/rnd_font_chain.h>

#include <algorithm>
#include <format>

namespace
{
	struct walker
	{
		const rnd::font_lookup& lookup;
		rnd::font_chain& chain;
		std::vector<res::tag> path;
		bool full_reported = false;

		void visit(const res::tag& tag)
		{
			if (const auto seen = std::ranges::find(path, tag); seen != path.end()) {
				std::string cycle;
				for (auto it = seen; it != path.end(); ++it) {
					cycle += std::format("{} -> ", it->view());
				}
				chain.problems.push_back(std::format("font fallback cycle: {}{}", cycle, tag.view()));
				return;
			}
			if (std::ranges::any_of(chain.fonts, [&tag](const auto& font) { return font->get_tag() == tag; })) {
				return;
			}
			if (chain.fonts.size() >= rnd::k_max_font_chain) {
				if (!full_reported) {
					full_reported = true;
					chain.problems.push_back(std::format("font fallback chain is longer than {} fonts: '{}' and the rest are left out", rnd::k_max_font_chain, tag.view()));
				}
				return;
			}
			const std::shared_ptr<const rnd::font_resource> font = lookup(tag);
			if (!font) {
				chain.problems.push_back(std::format("font '{}' is not loaded: it is left out of the fallback chain", tag.view()));
				return;
			}
			chain.fonts.push_back(font);
			path.push_back(tag);
			for (const res::tag& next : font->fallback()) {
				visit(next);
			}
			path.pop_back();
		}
	};
}

rnd::font_chain rnd::walk_font_chain(const res::tag& head, const font_lookup& lookup)
{
	font_chain chain;
	walker{ lookup, chain, {}, false }.visit(head);
	return chain;
}
