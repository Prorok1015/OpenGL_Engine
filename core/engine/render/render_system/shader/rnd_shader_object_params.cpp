#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_shader_bindings.h>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
	constexpr std::array<std::string_view, 4> k_readers{ "matDiffuse", "matEmissive", "matShininess", "matAlphaCutoff" };
	constexpr std::uint8_t k_all_read = 0x0f;

	bool starts_identifier(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
	bool in_identifier(char c) { return starts_identifier(c) || (c >= '0' && c <= '9'); }
	bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

	std::size_t identifier_end(std::string_view text, std::size_t at)
	{
		while (at < text.size() && in_identifier(text[at])) ++at;
		return at;
	}

	bool identifier_at(std::string_view text, std::size_t at)
	{
		return starts_identifier(text[at]) && (at == 0 || !in_identifier(text[at - 1]));
	}

	// The identifiers of `text`, all of them or only those followed by a '('.
	void collect(std::string_view text, bool calls_only, std::vector<std::string>& out)
	{
		for (std::size_t i = 0; i < text.size();) {
			if (!identifier_at(text, i)) {
				++i;
				continue;
			}
			const std::size_t end = identifier_end(text, i);
			std::size_t next = end;
			while (next < text.size() && blank(text[next])) ++next;
			if (!calls_only || (next < text.size() && text[next] == '(')) {
				out.emplace_back(text.substr(i, end - i));
			}
			i = end;
		}
	}

	// Blanks the preprocessor lines of `code` (so the function bodies are parsed without them) and collects the
	// identifiers of every #define: a macro may call a reader, so whatever it names counts as called.
	void take_directives(std::string& code, std::vector<std::string>& macro_names)
	{
		std::size_t line = 0;
		while (line < code.size()) {
			std::size_t first = line;
			while (first < code.size() && (code[first] == ' ' || code[first] == '\t')) ++first;
			std::size_t end = code.find('\n', line);
			if (first < code.size() && code[first] == '#') {
				// A directive continues over lines that end with a backslash.
				while (end != std::string::npos && end > 0 && (code[end - 1] == '\\' || (code[end - 1] == '\r' && end > 1 && code[end - 2] == '\\'))) {
					end = code.find('\n', end + 1);
				}
				const std::size_t stop = end == std::string::npos ? code.size() : end;
				const std::string_view directive = std::string_view{ code }.substr(first, stop - first);
				std::size_t word = 1;
				while (word < directive.size() && blank(directive[word])) ++word;
				if (directive.substr(word, 6) == "define") {
					collect(directive.substr(word + 6), false, macro_names);
				}
				for (std::size_t i = first; i < stop; ++i) {
					if (code[i] != '\n') code[i] = ' ';
				}
			}
			if (end == std::string::npos) break;
			line = end + 1;
		}
	}

	struct parsed_program
	{
		std::unordered_map<std::string, std::vector<std::string>> calls;
		bool has_main = false;
	};

	// The functions defined at file scope and what their bodies call. A '{' at file scope right after a ')' opens a
	// function body; any other (a struct, a block) is skipped.
	parsed_program parse(std::string_view code)
	{
		parsed_program out;
		std::string name;
		std::string last_identifier;
		char last = 0;
		for (std::size_t i = 0; i < code.size();) {
			const char c = code[i];
			if (identifier_at(code, i)) {
				const std::size_t end = identifier_end(code, i);
				last_identifier.assign(code.substr(i, end - i));
				last = 'a';
				i = end;
				continue;
			}
			if (c == '(') {
				name = last == 'a' ? last_identifier : std::string{};
				int depth = 0;
				for (; i < code.size(); ++i) {
					depth += code[i] == '(' ? 1 : code[i] == ')' ? -1 : 0;
					if (depth == 0) break;
				}
				last = ')';
				++i;
				continue;
			}
			if (c == '{') {
				const bool function = last == ')' && !name.empty();
				const std::size_t body = i + 1;
				int depth = 0;
				for (; i < code.size(); ++i) {
					depth += code[i] == '{' ? 1 : code[i] == '}' ? -1 : 0;
					if (depth == 0) break;
				}
				if (function) {
					out.has_main = out.has_main || name == "main";
					collect(code.substr(body, (i < code.size() ? i : code.size()) - body), true, out.calls[name]);
				}
				last = '}';
				++i;
				continue;
			}
			if (!blank(c)) {
				last = c;
			}
			++i;
		}
		return out;
	}

	struct object_params_table
	{
		std::mutex lock;
		std::unordered_map<res::tag, std::uint8_t> by_fragment;
		std::atomic<std::uint64_t> generation{ 0 };
	};

	// Engine-wide: the programs of every render system share their fragment files.
	object_params_table& table()
	{
		static object_params_table instance;
		return instance;
	}
}

std::uint8_t rnd::object_params_read(std::string_view fragment_source)
{
	std::string code = rnd::blank_comments(std::string{ fragment_source });
	std::vector<std::string> reached;
	take_directives(code, reached);
	const parsed_program program = parse(code);
	if (!program.has_main) {
		return k_all_read;
	}
	reached.emplace_back("main");
	std::unordered_set<std::string> seen;
	while (!reached.empty()) {
		std::string next = std::move(reached.back());
		reached.pop_back();
		if (!seen.insert(next).second) {
			continue;
		}
		if (const auto found = program.calls.find(next); found != program.calls.end()) {
			reached.insert(reached.end(), found->second.begin(), found->second.end());
		}
	}
	std::uint8_t mask = 0;
	for (std::size_t slot = 0; slot < k_readers.size(); ++slot) {
		if (seen.contains(std::string{ k_readers[slot] })) {
			mask |= static_cast<std::uint8_t>(1u << slot);
		}
	}
	return mask;
}

void rnd::remember_object_params(const res::tag& fragment, std::uint8_t mask)
{
	object_params_table& known = table();
	std::lock_guard guard(known.lock);
	const auto [at, added] = known.by_fragment.try_emplace(fragment, mask);
	if (added || at->second != mask) {
		at->second = mask;
		++known.generation;
	}
}

std::optional<std::uint8_t> rnd::object_params_of(const shader_desc& shader)
{
	object_params_table& known = table();
	std::lock_guard guard(known.lock);
	std::optional<std::uint8_t> reads;
	const auto add = [&](const res::tag& fragment) {
		if (const auto found = known.by_fragment.find(fragment); found != known.by_fragment.end()) {
			reads = static_cast<std::uint8_t>(reads.value_or(0) | found->second);
		}
	};
	add(shader.fragment);
	for (const auto& [backend, stages] : shader.backends) {
		add(stages.fragment);
	}
	return reads;
}

std::uint64_t rnd::object_params_generation() noexcept
{
	return table().generation.load();
}
