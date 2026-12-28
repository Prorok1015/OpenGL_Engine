#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_shader_bindings.h>

#include <algorithm>
#include <format>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
	constexpr std::string_view k_diffuse_map_define = "USE_TXM_AS_DIFFUSE";

	bool starts_identifier(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
	bool in_identifier(char c) { return starts_identifier(c) || (c >= '0' && c <= '9'); }
	bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

	// The source without the engine's own readers: they use the object's block for the shader, which may call none of them.
	// Line by line: the include expander may put #line directives between them.
	std::string without_readers(std::string_view source, std::string_view readers)
	{
		const auto next_line = [](std::string_view& text) {
			const std::size_t end = text.find('\n');
			std::string_view line = text.substr(0, end);
			text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
			if (line.ends_with('\r')) line.remove_suffix(1);
			return line;
		};
		std::unordered_set<std::string_view> own;
		while (!readers.empty()) {
			own.insert(next_line(readers));
		}
		std::string code;
		code.reserve(source.size());
		while (!source.empty()) {
			if (const std::string_view line = next_line(source); !own.contains(line)) code += line;
			code += '\n';
		}
		return code;
	}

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

	// One of `names`, members of ObjectData, used, not declared: a declaration has its type right before the name.
	bool uses_member(std::string_view code, std::initializer_list<std::string_view> names)
	{
		bool used = false;
		for_each_identifier(code, [&](std::string_view word, std::string_view previous, std::size_t) {
			if (std::ranges::find(names, word) == names.end()) return;
			const bool declared = previous == "uint" || previous == "int" || previous == "vec4" || previous == "uvec4" || previous == "ivec4";
			used = used || !declared;
		});
		return used;
	}

	bool uses_block(std::string_view code)
	{
		return uses_member(code, { "objParams", "paramMask" });
	}

	std::size_t closing(std::string_view code, std::size_t open, char opens, char closes)
	{
		std::size_t depth = 0;
		for (std::size_t at = open; at < code.size(); ++at) {
			if (code[at] == opens) ++depth;
			if (code[at] == closes && --depth == 0) return at;
		}
		return std::string_view::npos;
	}

	// The bodies of the functions of `code` by name, those of overloads and of #if branches together, and of its macros.
	std::unordered_map<std::string_view, std::vector<std::string_view>> bodies_of(std::string_view code)
	{
		std::unordered_map<std::string_view, std::vector<std::string_view>> bodies;
		for_each_identifier(code, [&](std::string_view word, std::string_view previous, std::size_t end) {
			const auto skip_blanks = [&](std::size_t at) {
				while (at < code.size() && blank(code[at])) ++at;
				return at;
			};
			if (previous == "define") {
				bodies[word].push_back(code.substr(end, code.find('\n', end) - end));
				return;
			}
			const std::size_t open = skip_blanks(end);
			// "else if (...) {" looks like a function named if.
			if (previous.empty() || previous == "else" || open >= code.size() || code[open] != '(') return;
			const std::size_t close = closing(code, open, '(', ')');
			if (close == std::string_view::npos) return;
			const std::size_t brace = skip_blanks(close + 1);
			if (brace >= code.size() || code[brace] != '{') return;
			const std::size_t last = closing(code, brace, '{', '}');
			if (last != std::string_view::npos) bodies[word].push_back(code.substr(brace, last - brace));
		});
		return bodies;
	}

	// Whether main(), or what it calls, reads the draw's rect: objUvRect itself, or samplerUv of slot 0. That a library
	// function the stage never calls does so counts for nothing: phong_model_lib.frag has one.
	bool runs_with_draw_rect(std::string_view code)
	{
		const auto bodies = bodies_of(code);
		std::vector<std::string_view> reached{ "main" };
		for (std::size_t next = 0; next < reached.size(); ++next) {
			const auto found = bodies.find(reached[next]);
			if (found == bodies.end()) continue;
			for (const std::string_view body : found->second) {
				bool reads = false;
				for_each_identifier(body, [&](std::string_view word, std::string_view, std::size_t end) {
					if (word == "samplerUv") {
						// Another slot named outright is not the draw's; anything but a number may be 0.
						std::size_t at = end;
						while (at < body.size() && (blank(body[at]) || body[at] == '(')) ++at;
						reads = reads || at >= body.size() || body[at] < '1' || body[at] > '9';
						return;
					}
					reads = reads || word == "objUvRect";
					if (bodies.contains(word) && std::ranges::find(reached, word) == reached.end()) reached.push_back(word);
				});
				if (reads) return true;
			}
		}
		return false;
	}

	// A #define with parameters or ## may build a reader's name: it counts as reading every parameter.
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

bool rnd::object_param_reads::reads(std::string_view name) const
{
	return all || std::ranges::binary_search(names, name, std::less<>{});
}

void rnd::object_param_reads::add(const object_param_reads& other)
{
	all = all || other.all;
	names.insert(names.end(), other.names.begin(), other.names.end());
	std::ranges::sort(names);
	names.erase(std::ranges::unique(names).begin(), names.end());
}

rnd::object_param_reads rnd::object_params_read(std::string_view source, std::string_view readers)
{
	const std::string code = plain_code(without_readers(source, readers));
	object_param_reads found;
	if (uses_block(code) || has_opaque_macro(code)) {
		found.all = true;
		return found;
	}
	for_each_identifier(code, [&](std::string_view word, std::string_view, std::size_t) {
		for (const std::string_view prefix : { param_reader_prefix, own_param_reader_prefix }) {
			if (word.starts_with(prefix)) {
				found.names.emplace_back(word.substr(prefix.size()));
			}
		}
	});
	std::ranges::sort(found.names);
	found.names.erase(std::ranges::unique(found.names).begin(), found.names.end());
	return found;
}

std::uint8_t rnd::per_draw_use_of(std::string_view source)
{
	const std::string code = plain_code(source);
	std::uint8_t use = runs_with_draw_rect(code) ? per_draw_use::reads_uv_rect : std::uint8_t{ 0 };
	for_each_identifier(code, [&](std::string_view word, std::string_view previous, std::size_t) {
		// The #define of a variant that has it, which the engine puts in front, tests nothing.
		if (word == k_diffuse_map_define && previous != "define") {
			use |= per_draw_use::map_behind_define;
		}
	});
	return use;
}

void rnd::shader_object_params::remember(const res::tag& fragment, object_param_reads params, std::uint8_t per_draw)
{
	std::lock_guard guard(m_lock);
	const reads now{ std::move(params), per_draw };
	const auto [at, added] = m_by_fragment.try_emplace(fragment, now);
	if (added || at->second != now) {
		at->second = now;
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

std::optional<rnd::object_param_reads> rnd::shader_object_params::of(const shader_desc& shader) const
{
	std::optional<reads> found = reads_of(shader);
	return found ? std::optional{ std::move(found->params) } : std::nullopt;
}

std::optional<std::uint8_t> rnd::shader_object_params::per_draw_of(const shader_desc& shader) const
{
	const std::optional<reads> found = reads_of(shader);
	return found ? std::optional{ found->per_draw } : std::nullopt;
}

std::optional<rnd::shader_object_params::reads> rnd::shader_object_params::reads_of(const shader_desc& shader) const
{
	std::lock_guard guard(m_lock);
	std::optional<reads> all;
	const auto add = [&](const res::tag& fragment) {
		if (const auto found = m_by_fragment.find(fragment); found != m_by_fragment.end()) {
			reads& sum = all ? *all : all.emplace();
			sum.params.add(found->second.params);
			sum.per_draw |= found->second.per_draw;
		}
	};
	add(shader.fragment);
	for (const auto& [backend, stages] : shader.backends) {
		add(stages.fragment);
	}
	return all;
}

void rnd::shader_object_params::remember_block(const std::shared_ptr<const material_desc>& material, const res::tag& desc,
	std::shared_ptr<const material_block> block)
{
	std::lock_guard guard(m_lock);
	if (m_blocks.size() >= m_sweep_at) {
		std::erase_if(m_blocks, [](const auto& known) { return known.second.material.expired(); });
		m_sweep_at = std::max<std::size_t>(64, m_blocks.size() * 2);
	}
	drawn_block& known = m_blocks[material.get()];
	if (known.block && known.material.lock() == material && known.shader == desc && *known.block == *block) {
		return;
	}
	known = drawn_block{ material, desc, std::move(block) };
	++m_generation;
}

std::shared_ptr<const rnd::material_block> rnd::shader_object_params::block_of(const material_desc& material) const
{
	std::lock_guard guard(m_lock);
	const auto found = m_blocks.find(&material);
	if (found == m_blocks.end() || found->second.material.expired() || !(found->second.shader == material.shader.get_tag())) {
		return nullptr;
	}
	return found->second.block;
}

std::uint64_t rnd::shader_object_params::generation() const noexcept
{
	return m_generation.load();
}

std::optional<std::string> rnd::per_draw_texture_problem(const material_desc& material, const shader_desc& shader,
	const shader_object_params& programs)
{
	const std::optional<std::uint8_t> use = programs.per_draw_of(shader);
	if (!use) {
		return std::nullopt;
	}
	if ((*use & per_draw_use::reads_uv_rect) == 0) {
		return std::format("the shader '{}' does not read the texture region of a draw: include \"per_draw_lib.glsl\" and read the texture of "
			"slot 0 at samplerUv(0, uv)", shader.get_tag().view());
	}
	const std::vector<std::string> defines = shader.config(material.defines).cdata.defines;
	// A define of the shader's own is its word that the map is read under it; phong's is looked for in the source.
	const shader_sampler* map = shader.sampler(0);
	const bool own_define = map && !map->define.empty() && map->define != k_diffuse_map_define;
	const std::string_view map_name = own_define ? std::string_view{ map->define } : k_diffuse_map_define;
	const bool has_map = std::ranges::any_of(defines, [map_name](std::string_view define) {
		return define.substr(0, define.find_first_of(" \t")) == map_name;
	});
	if ((own_define || (*use & per_draw_use::map_behind_define) != 0) && !has_map) {
		return std::format("the material does not define {}, so its shader reads no texture in slot 0", map_name);
	}
	return std::string{};
}
