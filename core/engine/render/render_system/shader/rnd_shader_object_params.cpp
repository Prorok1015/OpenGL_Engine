#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_shader_bindings.h>

#include <array>
#include <string>

namespace
{
	constexpr std::array<std::string_view, 4> k_readers{ "matDiffuse", "matEmissive", "matShininess", "matAlphaCutoff" };
	constexpr std::uint8_t k_all_read = 0x0f;

	bool starts_identifier(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
	bool in_identifier(char c) { return starts_identifier(c) || (c >= '0' && c <= '9'); }
	bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

	// The source without comments, its continued lines joined.
	std::string plain_code(std::string_view source)
	{
		std::string code = rnd::blank_comments(std::string{ source });
		for (std::size_t at = code.find('\\'); at != std::string::npos; at = code.find('\\', at + 1)) {
			std::size_t next = at + 1;
			if (next < code.size() && code[next] == '\r') ++next;
			if (next < code.size() && code[next] == '\n') {
				code.replace(at, next + 1 - at, next + 1 - at, ' ');
			}
		}
		return code;
	}

	template <class Visit>
	void for_each_identifier(std::string_view code, Visit&& visit)
	{
		std::string_view previous;
		std::size_t previous_end = 0;
		for (std::size_t i = 0; i < code.size();) {
			if (!starts_identifier(code[i]) || (i > 0 && in_identifier(code[i - 1]))) {
				++i;
				continue;
			}
			std::size_t end = i;
			while (end < code.size() && in_identifier(code[end])) ++end;
			const std::string_view word = code.substr(i, end - i);
			// Only the identifier right before this one (blanks between them) is passed as `previous`.
			bool adjacent = !previous.empty();
			for (std::size_t between = previous_end; adjacent && between < i; ++between) {
				adjacent = blank(code[between]);
			}
			visit(word, adjacent ? previous : std::string_view{}, end);
			previous = word;
			previous_end = end;
			i = end;
		}
	}

	// objParams or paramMask used, not declared: a declaration has its type right before the name.
	bool uses_block(std::string_view code)
	{
		bool used = false;
		for_each_identifier(code, [&](std::string_view word, std::string_view previous, std::size_t) {
			if (word != "objParams" && word != "paramMask") return;
			const bool declared = previous == "uint" || previous == "int" || previous == "vec4" || previous == "uvec4" || previous == "ivec4";
			used = used || !declared;
		});
		return used;
	}

	// A #define with parameters or ## may build a reader's name: it counts as reading all four.
	bool has_opaque_macro(std::string_view code)
	{
		for (std::size_t line = 0; line < code.size();) {
			std::size_t end = code.find('\n', line);
			if (end == std::string_view::npos) end = code.size();
			std::string_view text = code.substr(line, end - line);
			std::size_t at = 0;
			while (at < text.size() && blank(text[at])) ++at;
			if (at < text.size() && text[at] == '#') {
				++at;
				while (at < text.size() && blank(text[at])) ++at;
				if (text.substr(at, 6) == "define") {
					at += 6;
					while (at < text.size() && blank(text[at])) ++at;
					while (at < text.size() && in_identifier(text[at])) ++at;
					if ((at < text.size() && text[at] == '(') || text.find("##") != std::string_view::npos) {
						return true;
					}
				}
			}
			line = end + 1;
		}
		return false;
	}
}

std::uint8_t rnd::object_params_read(std::string_view fragment_source)
{
	const std::string code = plain_code(fragment_source);
	if (uses_block(code) || has_opaque_macro(code)) {
		return k_all_read;
	}
	std::uint8_t mask = 0;
	for_each_identifier(code, [&](std::string_view word, std::string_view, std::size_t) {
		for (std::size_t slot = 0; slot < k_readers.size(); ++slot) {
			if (word == k_readers[slot]) {
				mask |= static_cast<std::uint8_t>(1u << slot);
			}
		}
	});
	return mask;
}

bool rnd::uses_object_params(std::string_view source)
{
	return uses_block(plain_code(source));
}

void rnd::shader_object_params::remember(const res::tag& fragment, std::uint8_t mask)
{
	std::lock_guard guard(m_lock);
	const auto [at, added] = m_by_fragment.try_emplace(fragment, mask);
	if (added || at->second != mask) {
		at->second = mask;
		++m_generation;
	}
}

void rnd::shader_object_params::forget(const res::tag& fragment)
{
	std::lock_guard guard(m_lock);
	if (m_by_fragment.erase(fragment) != 0) {
		++m_generation;
	}
}

std::optional<std::uint8_t> rnd::shader_object_params::of(const shader_desc& shader) const
{
	std::lock_guard guard(m_lock);
	std::optional<std::uint8_t> reads;
	const auto add = [&](const res::tag& fragment) {
		if (const auto found = m_by_fragment.find(fragment); found != m_by_fragment.end()) {
			reads = static_cast<std::uint8_t>(reads.value_or(0) | found->second);
		}
	};
	add(shader.fragment);
	for (const auto& [backend, stages] : shader.backends) {
		add(stages.fragment);
	}
	return reads;
}

std::uint64_t rnd::shader_object_params::generation() const noexcept
{
	return m_generation.load();
}
