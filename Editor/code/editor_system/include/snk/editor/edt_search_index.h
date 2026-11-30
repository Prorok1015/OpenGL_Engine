#pragma once
#include "edt_api.h"
#include "edt_registration.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The one search index of the editor (#1510, EPIC-84): every system registers a source of results (a command, a window, a
// field, an asset, an object of the scene), and one query ranks them all. A source gives its results lazily: the index asks
// it again only when a query comes and its revision() moved since the last time, so typing a letter ranks the cache and
// scans nothing. Main thread only.
namespace edt
{
	enum class search_kind : std::uint8_t { command, panel, setting, field, asset, object, notice };

	struct search_result
	{
		// Stable within its source: what names the result after a rename or a rebuild.
		std::string id;
		std::string title;
		// Where it is, outermost first: "Window", "Section", "Field". The title is not part of it.
		std::vector<std::string> path;
		search_kind kind = search_kind::command;
		// More words it is found by (synonyms, other languages, the command id): weigh less than the title.
		std::vector<std::string> keywords;
		// The command a person may run by choosing the result (action_registry id); empty for the rest. An agent never
		// runs it through the search (reveal only shows).
		std::string command;
		// Goes to the result (opens the window, selects the object); empty: nothing to show. Returns false when it could not.
		std::function<bool()> reveal;
	};

	struct search_hit
	{
		std::string source;
		search_result result;
		std::uint32_t score = 0;
	};

	using search_emit = std::function<void(search_result&&)>;

	struct search_source_desc
	{
		// What a person sees as the group of the results, and what log lines call the source.
		std::string name;
		// Changes whenever collect() would give another list. Cheap: called on every query.
		std::function<std::uint64_t()> revision;
		// Hands every result to `emit`. Called only when a query comes and the revision moved.
		std::function<void(const search_emit&)> collect;
		// Null or an empty string: the source is on. A reason: the source is off now (the index says why in one result of
		// kind notice instead of the source silently missing).
		std::function<std::string()> unavailable;
	};

	class SNK_EDITOR_API search_index
	{
	public:
		static constexpr std::size_t k_default_limit = 50;

		search_index();
		~search_index();
		search_index(const search_index&) = delete;
		search_index& operator=(const search_index&) = delete;

		// An empty name, a source without revision or collect, or a taken name is refused (logged): the registration is
		// not active. Dropping the handle removes the source and its cached results.
		[[nodiscard]] registration add_source(search_source_desc desc);
		std::size_t source_count() const;

		// Best first: the exact title, the start of a word, a part of the title, then the keywords, then the path; the same
		// without case and with the Russian letters folded (U+0410..U+042F to lower case, U+0401/U+0451 to U+0435; other
		// scripts are compared as they are). Ties: kind, title, source, id. At most `limit` results; the notices of the sources that are off
		// come after them and are not counted in it. Empty query: nothing. A source is not removed, added or queried again
		// from inside its own callbacks: the call is refused (logged; add_source gives an inactive registration, query nothing); a registration
		// dropped there takes effect when the query ends, and the source gives no results to the query it was dropped in.
		std::vector<search_hit> query(std::string_view text, std::size_t limit = k_default_limit);

		// The result of `source` with this id as the source gives it now (its revision checked first), or nothing: it is gone, the source is off
		// or removed. For the ones that kept a result by (source, id) and go to it later. Refused from inside a source like query.
		std::optional<search_hit> find(std::string_view source, std::string_view id);

		// The text as the index compares it (see query). Bytes that are not UTF-8 are kept as single characters. Exposed for tests.
		static std::string fold(std::string_view text);

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
