#include <snk/editor/edt_search_index.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <exception>
#include <string>
#include <utility>

namespace {
	using edt::search_hit;
	using edt::search_result;

	constexpr char32_t k_yo_upper = 0x0401;
	constexpr char32_t k_yo_lower = 0x0451;
	constexpr char32_t k_e_lower = 0x0435;

	std::u32string decode(std::string_view text)
	{
		std::u32string out;
		out.reserve(text.size());
		for (std::size_t i = 0; i < text.size();) {
			const auto byte = static_cast<unsigned char>(text[i]);
			std::size_t length = 1;
			char32_t code = byte;
			if (byte >= 0xF0 && byte < 0xF8) { length = 4; code = byte & 0x07u; }
			else if (byte >= 0xE0) { length = 3; code = byte & 0x0Fu; }
			else if (byte >= 0xC0) { length = 2; code = byte & 0x1Fu; }
			if (length == 1 || i + length > text.size()) {
				out.push_back(byte);
				++i;
				continue;
			}
			bool valid = true;
			for (std::size_t k = 1; k < length; ++k) {
				const auto next = static_cast<unsigned char>(text[i + k]);
				if ((next & 0xC0) != 0x80) { valid = false; break; }
				code = (code << 6) | (next & 0x3Fu);
			}
			if (!valid) {
				out.push_back(byte);
				++i;
				continue;
			}
			out.push_back(code);
			i += length;
		}
		return out;
	}

	void encode(char32_t code, std::string& out)
	{
		if (code < 0x80) {
			out.push_back(static_cast<char>(code));
		} else if (code < 0x800) {
			out.push_back(static_cast<char>(0xC0 | (code >> 6)));
			out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
		} else if (code < 0x10000) {
			out.push_back(static_cast<char>(0xE0 | (code >> 12)));
			out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
		} else {
			out.push_back(static_cast<char>(0xF0 | (code >> 18)));
			out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
		}
	}

	char32_t fold_code(char32_t code)
	{
		if (code >= U'A' && code <= U'Z') return code + 0x20;
		if (code >= 0x0410 && code <= 0x042F) return code + 0x20;
		if (code == k_yo_upper || code == k_yo_lower) return k_e_lower;
		return code;
	}

	bool is_word_char(unsigned char byte)
	{
		return byte >= 0x80 || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
	}

	std::vector<std::size_t> word_starts(std::string_view folded)
	{
		std::vector<std::size_t> starts;
		bool inside = false;
		for (std::size_t i = 0; i < folded.size(); ++i) {
			const bool word = is_word_char(static_cast<unsigned char>(folded[i]));
			if (word && !inside) starts.push_back(i);
			inside = word;
		}
		return starts;
	}

	enum class match : std::uint8_t { none, substring, word_prefix, exact };

	match match_of(std::string_view haystack, const std::vector<std::size_t>& starts, std::string_view needle)
	{
		if (needle.empty() || haystack.empty()) return match::none;
		if (haystack == needle) return match::exact;
		for (const std::size_t start : starts) {
			if (haystack.compare(start, needle.size(), needle) == 0) return match::word_prefix;
		}
		return haystack.find(needle) != std::string_view::npos ? match::substring : match::none;
	}

	struct entry {
		search_result result;
		std::string title;
		std::vector<std::size_t> title_words;
		std::vector<std::string> keywords;
		std::vector<std::vector<std::size_t>> keyword_words;
		std::string path;
		std::vector<std::size_t> path_words;
	};

	std::uint32_t title_weight(match found, bool from_start)
	{
		switch (found) {
		case match::exact: return 1000;
		case match::word_prefix: return from_start ? 900 : 800;
		case match::substring: return 600;
		default: return 0;
		}
	}

	std::uint32_t keyword_weight(match found)
	{
		switch (found) {
		case match::exact: return 500;
		case match::word_prefix: return 400;
		case match::substring: return 300;
		default: return 0;
		}
	}

	std::uint32_t path_weight(match found)
	{
		return found == match::none ? 0 : (found == match::substring ? 100 : 150);
	}

	std::uint32_t token_score(const entry& candidate, std::string_view token)
	{
		std::uint32_t best = title_weight(match_of(candidate.title, candidate.title_words, token), candidate.title.starts_with(token));
		for (std::size_t i = 0; i < candidate.keywords.size(); ++i) {
			best = std::max(best, keyword_weight(match_of(candidate.keywords[i], candidate.keyword_words[i], token)));
		}
		return std::max(best, path_weight(match_of(candidate.path, candidate.path_words, token)));
	}

	std::vector<std::string_view> split_tokens(std::string_view folded)
	{
		std::vector<std::string_view> tokens;
		std::size_t i = 0;
		while (i < folded.size()) {
			while (i < folded.size() && folded[i] == ' ') ++i;
			const std::size_t begin = i;
			while (i < folded.size() && folded[i] != ' ') ++i;
			if (i > begin) tokens.push_back(folded.substr(begin, i - begin));
		}
		return tokens;
	}

	std::uint32_t score_of(const entry& candidate, std::string_view phrase, const std::vector<std::string_view>& tokens)
	{
		if (const std::uint32_t whole = token_score(candidate, phrase); whole > 0) return whole;
		if (tokens.size() < 2) return 0;
		std::uint32_t sum = 0;
		for (const std::string_view token : tokens) {
			const std::uint32_t one = token_score(candidate, token);
			if (one == 0) return 0;
			sum += one;
		}
		return std::max<std::uint32_t>(1, sum / static_cast<std::uint32_t>(tokens.size()) * 9 / 10);
	}

	std::string trimmed_fold(std::string_view text)
	{
		std::string folded = edt::search_index::fold(text);
		std::size_t begin = 0;
		std::size_t end = folded.size();
		while (begin < end && (folded[begin] == ' ' || folded[begin] == '\t')) ++begin;
		while (end > begin && (folded[end - 1] == ' ' || folded[end - 1] == '\t')) --end;
		std::string out;
		for (std::size_t i = begin; i < end; ++i) {
			if (folded[i] == '\t') folded[i] = ' ';
			if (folded[i] == ' ' && !out.empty() && out.back() == ' ') continue;
			out.push_back(folded[i]);
		}
		return out;
	}

	entry make_entry(search_result&& result)
	{
		entry made;
		made.title = edt::search_index::fold(result.title);
		made.title_words = word_starts(made.title);
		for (const std::string& keyword : result.keywords) {
			made.keywords.push_back(edt::search_index::fold(keyword));
			made.keyword_words.push_back(word_starts(made.keywords.back()));
		}
		for (std::size_t i = 0; i < result.path.size(); ++i) {
			if (i > 0) made.path.push_back(' ');
			made.path += edt::search_index::fold(result.path[i]);
		}
		made.path_words = word_starts(made.path);
		made.result = std::move(result);
		return made;
	}
}

struct edt::search_index::impl {
	struct source {
		std::uint64_t key = 0;
		search_source_desc desc;
		std::vector<entry> entries;
		std::uint64_t revision = 0;
		bool built = false;
		// Removed while a query was running: skipped, and dropped when the query ends.
		bool dead = false;
		// The failure was logged; cleared by a refresh that worked, so a broken source is not logged on every letter.
		bool failure_logged = false;
	};

	// A source that throws counts as empty until its revision moves; it is logged once, not on every letter.
	void refresh(source& one)
	{
		std::uint64_t now = 0;
		try {
			now = one.desc.revision();
			if (one.built && now == one.revision) return;
			one.entries.clear();
			one.desc.collect([&one](search_result&& result) { one.entries.push_back(make_entry(std::move(result))); });
		} catch (const std::exception& error) {
			if (!std::exchange(one.failure_logged, true)) egLOG_WARN("Editor/Search", "search source '{}' failed: {}", one.desc.name, error.what());
			one.entries.clear();
			one.revision = now;
			one.built = true;
			return;
		} catch (...) {
			if (!std::exchange(one.failure_logged, true)) egLOG_WARN("Editor/Search", "search source '{}' failed", one.desc.name);
			one.entries.clear();
			one.revision = now;
			one.built = true;
			return;
		}
		one.failure_logged = false;
		one.revision = now;
		one.built = true;
	}

	std::string unavailable_reason(source& one)
	{
		try {
			return one.desc.unavailable ? one.desc.unavailable() : std::string{};
		} catch (...) {
			egLOG_WARN("Editor/Search", "search source '{}': unavailable() failed", one.desc.name);
			return {};
		}
	}

	void erase_dead()
	{
		std::erase_if(sources, [](const auto& one) { return one->dead; });
	}

	std::vector<std::unique_ptr<source>> sources;
	std::uint64_t next_key = 1;
	bool querying = false;
	std::shared_ptr<int> alive = std::make_shared<int>(0);
};

edt::search_index::search_index() : m_impl(std::make_unique<impl>()) {}

edt::search_index::~search_index() = default;

std::string edt::search_index::fold(std::string_view text)
{
	std::string out;
	out.reserve(text.size());
	for (const char32_t code : decode(text)) encode(fold_code(code), out);
	return out;
}

edt::registration edt::search_index::add_source(search_source_desc desc)
{
	if (m_impl->querying) {
		egLOG_ERROR("Editor/Search", "search source '{}' refused: add_source was called from inside a source", desc.name);
		return {};
	}
	if (desc.name.empty() || !desc.revision || !desc.collect) {
		egLOG_ERROR("Editor/Search", "search source refused: it needs a name, a revision and a collect");
		return {};
	}
	const bool taken = std::ranges::any_of(m_impl->sources, [&](const auto& one) { return !one->dead && one->desc.name == desc.name; });
	if (taken) {
		egLOG_ERROR("Editor/Search", "search source '{}' refused: the name is taken", desc.name);
		return {};
	}
	auto added = std::make_unique<impl::source>();
	added->key = m_impl->next_key++;
	added->desc = std::move(desc);
	const std::uint64_t key = added->key;
	m_impl->sources.push_back(std::move(added));
	impl* state = m_impl.get();
	return registration(std::weak_ptr<void>(m_impl->alive), [state, key] {
		for (const auto& one : state->sources) {
			if (one->key == key) one->dead = true;
		}
		if (!state->querying) state->erase_dead();
	});
}

std::size_t edt::search_index::source_count() const
{
	return static_cast<std::size_t>(std::ranges::count_if(m_impl->sources, [](const auto& one) { return !one->dead; }));
}

std::vector<edt::search_hit> edt::search_index::query(std::string_view text, std::size_t limit)
{
	std::vector<search_hit> hits;
	if (m_impl->querying) {
		egLOG_ERROR("Editor/Search", "query refused: it was called from inside a source");
		return hits;
	}
	const std::string phrase = trimmed_fold(text);
	if (phrase.empty() || limit == 0) return hits;
	const std::vector<std::string_view> tokens = split_tokens(phrase);

	struct query_scope {
		explicit query_scope(impl& state) : m_state(state) { m_state.querying = true; }
		~query_scope()
		{
			m_state.querying = false;
			m_state.erase_dead();
		}
		impl& m_state;
	} scope{ *m_impl };

	struct ranked {
		const entry* found;
		const std::string* source;
		std::uint32_t score;
	};
	std::vector<ranked> matches;
	std::vector<search_hit> notices;
	for (const auto& one : m_impl->sources) {
		if (one->dead) continue;
		const std::string reason = m_impl->unavailable_reason(*one);
		if (!reason.empty()) {
			search_hit notice;
			notice.source = one->desc.name;
			notice.result.id = one->desc.name + ":off";
			notice.result.title = reason;
			notice.result.path = { one->desc.name };
			notice.result.kind = search_kind::notice;
			notice.score = 1;
			notices.push_back(std::move(notice));
			continue;
		}
		m_impl->refresh(*one);
		if (one->dead) continue;
		for (const entry& candidate : one->entries) {
			if (const std::uint32_t score = score_of(candidate, phrase, tokens); score > 0) {
				matches.push_back({ &candidate, &one->desc.name, score });
			}
		}
	}
	const auto better = [](const ranked& a, const ranked& b) {
		if (a.score != b.score) return a.score > b.score;
		if (a.found->result.kind != b.found->result.kind) return a.found->result.kind < b.found->result.kind;
		if (a.found->title != b.found->title) return a.found->title < b.found->title;
		if (*a.source != *b.source) return *a.source < *b.source;
		return a.found->result.id < b.found->result.id;
	};
	const std::size_t top = std::min(limit, matches.size());
	std::partial_sort(matches.begin(), matches.begin() + static_cast<std::ptrdiff_t>(top), matches.end(), better);
	matches.resize(top);
	hits.reserve(matches.size() + notices.size());
	for (const ranked& one : matches) hits.push_back({ *one.source, one.found->result, one.score });
	for (search_hit& notice : notices) hits.push_back(std::move(notice));
	return hits;
}

std::optional<edt::search_hit> edt::search_index::find(std::string_view source, std::string_view id)
{
	if (m_impl->querying) {
		egLOG_ERROR("Editor/Search", "find refused: it was called from inside a source");
		return std::nullopt;
	}
	struct query_scope {
		explicit query_scope(impl& state) : m_state(state) { m_state.querying = true; }
		~query_scope()
		{
			m_state.querying = false;
			m_state.erase_dead();
		}
		impl& m_state;
	} scope{ *m_impl };
	for (const auto& one : m_impl->sources) {
		if (one->dead || one->desc.name != source) continue;
		if (!m_impl->unavailable_reason(*one).empty()) return std::nullopt;
		m_impl->refresh(*one);
		if (one->dead) return std::nullopt;
		for (const entry& candidate : one->entries) {
			if (candidate.result.id == id) return search_hit{ one->desc.name, candidate.result, 0 };
		}
		return std::nullopt;
	}
	return std::nullopt;
}
