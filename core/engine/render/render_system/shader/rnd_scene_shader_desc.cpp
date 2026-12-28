#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/shader/rnd_shader_bindings.h>
#include <snk/render/shader/rnd_shader_includes.h>
#include "rnd_shader_source_map.h"
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <sstream>

// The engine's own defines: the one source of the light array length (the std140 layout of GlobalLights depends
// on it, see lights_params) and the stage the source is compiled for. engine_define_lines lines, in front of the
// constants and the defines: problems_of_build_log tells them apart by that count.
static constexpr std::string_view engine_defines_format = "#define {} {}\n#define {}\n";
static_assert(static_cast<std::size_t>(std::ranges::count(engine_defines_format, '\n')) == rnd::engine_define_lines);

static std::string engine_defines(rnd::driver::shader_header::shader_type type)
{
    std::string_view stage = rnd::vertex_stage_define;
    if (type == rnd::driver::shader_header::shader_type::FRAGMENT) stage = rnd::fragment_stage_define;
    if (type == rnd::driver::shader_header::shader_type::GEOMETRY) stage = rnd::geometry_stage_define;
    return std::format(engine_defines_format, rnd::max_light_count_define, rnd::lights_params::MAX_LIGHT_COUNT, stage);
}

static rnd::shader_problem make_problem(res::tag file, int line, std::string code, std::string message)
{
	rnd::shader_problem problem;
	problem.file = std::move(file);
	problem.line = line;
	problem.code = std::move(code);
	problem.message = std::move(message);
	return problem;
}

// The 1-based line of the first thing in `body` that is not a comment or blank.
static std::size_t first_code_line(const std::string& body)
{
	const std::string code = rnd::blank_comments(body);
	std::size_t line = 1;
	for (const char c : code) {
		if (c == '\n') {
			++line;
		} else if (!std::isspace(static_cast<unsigned char>(c))) {
			break;
		}
	}
	return line;
}

// The lines "line N: message" expand_binding_macros returns, as problems of the files the lines come from.
static void add_macro_problems(std::string_view errors, const std::string& body, const std::vector<res::tag>& sources, std::vector<rnd::shader_problem>& out)
{
	std::size_t line_begin = 0;
	while (line_begin < errors.size()) {
		const std::size_t newline = errors.find('\n', line_begin);
		const std::string_view text = errors.substr(line_begin, newline == std::string_view::npos ? std::string_view::npos : newline - line_begin);
		line_begin = newline == std::string_view::npos ? errors.size() : newline + 1;
		if (text.empty()) {
			continue;
		}
		rnd::shader_problem problem;
		problem.file = sources.front();
		problem.code = "shader/macro";
		problem.message = std::string{ text };
		constexpr std::string_view prefix = "line ";
		const std::size_t colon = text.find(": ");
		std::size_t line = 0;
		if (text.starts_with(prefix) && colon != std::string_view::npos) {
			const std::string_view number = text.substr(prefix.size(), colon - prefix.size());
			std::from_chars(number.data(), number.data() + number.size(), line);
		}
		if (line > 0) {
			const rnd::source_location at = rnd::locate_line(body, line);
			if (at.source < sources.size()) {
				problem.file = sources[at.source];
			}
			problem.line = at.line;
			problem.message = std::string{ text.substr(colon + 2) };
		}
		out.push_back(std::move(problem));
	}
}

static bool is_identifier_char(char c)
{
	return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Where `uniform MaterialParams` starts in a text without comments, however the two words are spaced or broken over lines.
static std::size_t find_material_params_block(std::string_view text, std::size_t from = 0)
{
	constexpr std::string_view keyword = "uniform";
	constexpr std::string_view block = "MaterialParams";
	for (std::size_t at = text.find(keyword, from); at != std::string_view::npos; at = text.find(keyword, at + 1)) {
		if (at > 0 && is_identifier_char(text[at - 1])) {
			continue;
		}
		std::size_t name = at + keyword.size();
		const std::size_t spaced = text.find_first_not_of(" \t\r\n\f\v", name);
		if (spaced == name || spaced == std::string_view::npos) {
			continue;
		}
		name = spaced;
		const std::size_t end = name + block.size();
		if (text.substr(name, block.size()) == block && (end == text.size() || !is_identifier_char(text[end]))) {
			return at;
		}
	}
	return std::string_view::npos;
}

// The issue that removes the packing of a hand-written MaterialParams block as the phong one.
static constexpr std::string_view hand_written_block_issue = "#1507";

// The warnings of the declared MaterialParams block (#1461), code "shader/params": none stop the program from building.
static void add_material_block_problems(const std::vector<rnd::mapped_includes>& stages, const std::vector<std::string>& bodies,
	const std::vector<res::tag>& tags, const rnd::shader_config::constant_data& cdata, std::vector<rnd::shader_problem>& out)
{
	constexpr std::string_view code = "shader/params";
	bool included = false;
	std::vector<std::pair<res::tag, int>> reported;
	for (const rnd::mapped_includes& stage : stages) {
		for (const res::tag& shadowed : stage.shadowed_material_files) {
			out.push_back(make_problem(shadowed, 0, std::string{ code },
				std::format("{} is the engine's name for the declared MaterialParams block: this file is never read", rnd::material_params_include)));
		}
		for (const rnd::include_problem& site : stage.material_includes) {
			included = true;
			if (!cdata.material.empty()) {
				continue;
			}
			// The fix is in the .shader.desc that declares nothing, not in the file with the include (the engine's phong
			// library, in the z prepass of any material): the warning goes to the desc, once, and names the include.
			const bool to_desc = cdata.material.declared_in.is_valid();
			const res::tag& file = to_desc ? cdata.material.declared_in : site.file;
			const int line = to_desc ? 0 : site.line;
			if (std::ranges::find(reported, std::pair{ file, line }) != reported.end()) {
				continue;
			}
			reported.emplace_back(file, line);
			const std::string where = to_desc ? std::format(" ({} line {})", site.file.view(), site.line) : std::string{};
			out.push_back(make_problem(file, line, std::string{ code },
				std::format("the program declares no \"parameters\", so {}{} gives the phong block (albedo, emissive, shininess, alpha_cutoff): "
					"declare \"parameters\" in its .shader.desc", rnd::material_params_include, where)));
		}
	}
	if (!cdata.material.empty() && !included) {
		const res::tag& desc = cdata.material.declared_in.is_valid() ? cdata.material.declared_in : (tags.empty() ? res::tag::null : tags.front());
		out.push_back(make_problem(desc, 0, std::string{ code },
			std::format("the shader declares \"parameters\", but no stage includes \"{}\": the block is not in the program", rnd::material_params_include)));
	}
	if (!cdata.material.empty()) {
		return;
	}
	for (std::size_t index = 0; index < bodies.size(); ++index) {
		const std::string text = rnd::blank_comments(bodies[index]);
		// The block the engine wrote for the include (the phong one, of a program without a declaration) is not by hand.
		std::size_t at = find_material_params_block(text);
		rnd::source_location where;
		for (; at != std::string::npos; at = find_material_params_block(text, at + 1)) {
			const std::size_t line = static_cast<std::size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n')) + 1;
			where = rnd::locate_line(bodies[index], line);
			const bool generated = where.source < stages[index].sources.size() && stages[index].sources[where.source] == rnd::material_params_source();
			if (!generated) {
				break;
			}
		}
		if (at == std::string::npos) {
			continue;
		}
		const res::tag& file = where.source < stages[index].sources.size() ? stages[index].sources[where.source] : tags[index];
		out.push_back(make_problem(file, where.line, std::string{ code },
			std::format("the MaterialParams block is written by hand: declare \"parameters\" in the .shader.desc and #include \"{}\" instead; "
				"until then it is packed as the phong block (albedo, emissive, shininess, alpha_cutoff), which {} removes",
				rnd::material_params_include, hand_written_block_issue)));
		return;
	}
}

// The rects a copy of per_draw_lib.glsl has in its MaterialUv, whose code starts at `at`; nothing when it does not say so in figures.
static std::optional<std::uint32_t> uv_rects_of(std::string_view code, std::size_t at)
{
	const std::string_view block = code.substr(at, code.find('}', at) - at);
	constexpr std::string_view member = "samplerUvRects";
	const std::size_t found = block.find(member);
	const std::size_t open = found == std::string_view::npos ? found : block.find('[', found + member.size());
	if (open == std::string_view::npos) return std::nullopt;
	const std::size_t first = block.find_first_not_of(" \t\r\n", open + 1);
	if (first == std::string_view::npos) return std::nullopt;
	std::uint32_t count = 0;
	const auto [end, error] = std::from_chars(block.data() + first, block.data() + block.size(), count);
	return error == std::errc{} ? std::optional{ count } : std::nullopt;
}

// A block of the shader's own at SNK_UBO(2, 1): in a program a material draws with, the engine binds MaterialUv there. A
// warning (rnd::k_reserved_slot_code) and no error, for a pass with bind groups of its own may use the slot. So is an old copy of
// MaterialUv: a map past its last rect is read by whatever lies there.
static void add_reserved_slot_problems(const std::string& body, const std::vector<res::tag>& sources, std::vector<rnd::shader_problem>& out)
{
	const std::string code = rnd::blank_comments(body);
	std::size_t at = 0;
	const auto skip_blanks = [&] { at = std::min(code.find_first_not_of(" \t\r\n", at), code.size()); };
	const auto take = [&](std::string_view word) {
		skip_blanks();
		if (std::string_view{ code }.substr(at, word.size()) != word) {
			return false;
		}
		at += word.size();
		return true;
	};
	constexpr std::string_view macro = "SNK_UBO";
	const std::string set = std::to_string(rnd::driver::material_set);
	const std::string slot = std::to_string(rnd::bindings::material_uv_slot);
	for (std::size_t found = code.find(macro); found != std::string::npos; found = code.find(macro, found + 1)) {
		at = found + macro.size();
		if (!take("(") || !take(set) || !take(",") || !take(slot) || !take(")") || !take("uniform")) {
			continue;
		}
		skip_blanks();
		std::size_t end = at;
		while (end < code.size() && is_identifier_char(code[end])) ++end;
		const std::string_view name = std::string_view{ code }.substr(at, end - at);
		const std::optional<std::uint32_t> rects = name == "MaterialUv" ? uv_rects_of(code, end) : std::nullopt;
		if (name == "MaterialUv" && (!rects || *rects >= rnd::bindings::material_texture_count)) {
			continue;
		}
		const std::size_t line = static_cast<std::size_t>(std::count(code.begin(), code.begin() + static_cast<std::ptrdiff_t>(found), '\n')) + 1;
		const rnd::source_location where = rnd::locate_line(body, line);
		if (rects) {
			out.push_back(make_problem(where.source < sources.size() ? sources[where.source] : sources.front(), where.line,
				std::string{ rnd::k_reserved_slot_code },
				std::format("samplerUvRects has {} rects and a material {} maps: the maps past them are read wrong; take the engine's new per_draw_lib.glsl",
					*rects, rnd::bindings::material_texture_count)));
			continue;
		}
		out.push_back(make_problem(where.source < sources.size() ? sources[where.source] : sources.front(), where.line,
			std::string{ rnd::k_reserved_slot_code },
			std::format("the block '{}' is at SNK_UBO({}, {}), where the engine binds MaterialUv (per_draw_lib.glsl): drawn with a material it "
				"reads the engine's values; declare its values as \"parameters\" in the .shader.desc", name, set, slot)));
	}
}

// Fills result.error, result.problems and result.sources: what is wrong with the stages (nothing when they are fit
// for the compiler) and the files each stage's #line directives number.
static void preprocess_shader_code(const std::vector<res::tag>& tags, std::vector<rnd::driver::shader_header>& headers, const rnd::shader_config::constant_data& cdata, res::resource_system& res_sys, const rnd::driver::binding_table& bindings, rnd::shader_config::load_result& result)
{
	ASSERT_MSG(tags.size() == headers.size(), "tags and headers sizes should be equal");

	std::string& problems = result.error;
	result.sources.reserve(headers.size());
	// A program that declares nothing gets the phong block, so the engine's phong library builds with any material (#1461).
	const std::string material_text = rnd::material_block_glsl(cdata.material.empty() ? rnd::phong_material_block() : cdata.material);
	std::vector<rnd::mapped_includes> stages;
	std::vector<std::string> bodies;
	stages.reserve(headers.size());
	bodies.reserve(headers.size());
	for (std::size_t index = 0; index < headers.size(); ++index)
	{
		auto& header = headers[index];
		rnd::mapped_includes expanded = rnd::expand_includes_with_lines(header.body, tags[index], res_sys, &result.files, material_text);
		for (rnd::include_problem& problem : expanded.problems) {
			problems += std::format("'{}': '{}' line {}: {}\n", header.title, problem.file.view(), problem.line, problem.message);
			result.problems.push_back(make_problem(std::move(problem.file), problem.line, "shader/include", std::move(problem.message)));
		}
		result.sources.push_back(expanded.sources);
		add_reserved_slot_problems(header.body, expanded.sources, result.problems);
		bodies.push_back(header.body);
		stages.push_back(std::move(expanded));
	}
	add_material_block_problems(stages, bodies, tags, cdata, result.problems);

	// One injected define per line: a line break would shift the kinds the build log names, or start a #line that
	// closes the block early. Such entries are not injected and fail the load.
	const auto has_line_break = [](std::string_view text) { return text.find_first_of("\r\n") != std::string_view::npos; };
	std::vector<std::string> broken_defines;
	std::ostringstream addition_defines;
	for (const auto& [name, value] : cdata.constants) {
		if (has_line_break(name) || has_line_break(value)) {
			broken_defines.push_back(name);
			continue;
		}
		addition_defines << std::format("#define {} {}\n", name, value);
	}

	for (const auto& def : cdata.defines) {
		if (has_line_break(def)) {
			broken_defines.push_back(def);
			continue;
		}
		addition_defines << std::format("#define {}\n", def);
	}

	const std::string defines_title = rnd::format_program_defines(rnd::program_define_entries(cdata));
	if (!defines_title.empty()) {
		for (auto& header : headers) {
			header.title.insert(header.title.find_first_of('.'), defines_title);
		}
	}

	if (!defines_title.empty()) {
		result.program += " " + defines_title;
	}

	for (std::size_t index = 0; index < headers.size(); ++index) {
		auto& header = headers[index];
		// Lines count from the top of the source after the #include lines were replaced by the files.
		const std::string errors = rnd::expand_binding_macros(header.body, bindings);
		if (!errors.empty()) {
			problems += std::format("'{}': {}", header.title, errors);
			add_macro_problems(errors, header.body, result.sources[index], result.problems);
		}
		// The defines are source number N (one past the stage's files, which problems_of_build_log reads as "injected"),
		// then the compiler numbers the lines after them as the file does again (source 0: the stage).
		const rnd::source_location after_version = rnd::locate_line(header.body, first_code_line(header.body));
		const std::string inserted = std::format("#line 1 {}\n", result.sources[index].size())
			+ engine_defines(header.type) + std::string{ addition_defines.view() }
			+ std::format("#line {} {}\n", after_version.line + 1, after_version.source);
		if (!rnd::insert_after_version(header.body, inserted)) {
			problems += std::format("'{}': the source has to begin with a #version directive\n", header.title);
			result.problems.push_back(make_problem(tags[index], 0, "shader/load", "the source has to begin with a #version directive"));
		}
		for (const std::string& name : broken_defines) {
			std::string message = std::format("define \"{}\" has a line break in its value; injected defines are one line each", name);
			problems += std::format("'{}': {}\n", header.title, message);
			result.problems.push_back(make_problem(tags[index], 0, "shader/load", std::move(message)));
		}
	}
	for (rnd::shader_problem& problem : result.problems) {
		problem.program = result.program;
	}
}

rnd::shader_config::load_result rnd::shader_config::load(res::resource_system& res_sys, const driver::binding_table& bindings) const
{
	return load(cdata, res_sys, bindings);
}

rnd::shader_config::load_result rnd::shader_config::load(const constant_data& cdata, res::resource_system& res_sys, const driver::binding_table& bindings)
{
	return load(cdata, res_sys, bindings, load_options{});
}

rnd::shader_config::load_result rnd::shader_config::load(const constant_data& cdata, res::resource_system& res_sys, const driver::binding_table& bindings,
	const load_options& options)
{
    std::vector<res::tag> tags;
    std::vector<res::tag> unreadable;	// stages that could not be read: still files of the source, one may appear later
    std::vector<driver::shader_header> headers;
	headers.reserve(3);
    tags.reserve(3);

	auto culc_shader_type = [](const std::string_view ext)
		{
			if (ext == "vert") return driver::shader_header::shader_type::VERTEX;
			if (ext == "frag") return driver::shader_header::shader_type::FRAGMENT;
			if (ext == "geom") return driver::shader_header::shader_type::GEOMETRY;
			return driver::shader_header::shader_type::VERTEX;
		};

	for (const auto& tag : cdata.program)
	{
		if (!tag.is_valid()) continue;

		auto shaderCode = res_sys.require_sync<res::text_resource>(tag).get_sync();
		if (shaderCode) {
            headers.push_back(driver::shader_header{ 
                .title = std::string{tag.name()}, 
                .body = shaderCode->c_str(), 
                .type = culc_shader_type(tag.extension())
                });
			tags.push_back(tag);
		} else {
			unreadable.push_back(tag);
		}
	}

    load_result result;
    for (const auto& tag : cdata.program) {
        if (tag.is_valid()) {
            result.program += result.program.empty() ? std::string{ tag.name() } : " + " + std::string{ tag.name() };
        }
    }
    result.files = tags;
    result.files.insert(result.files.end(), unreadable.begin(), unreadable.end());
    preprocess_shader_code(tags, headers, cdata, res_sys, bindings, result);
    if (result.error.empty() && headers.empty()) {
        result.error = "no stage of the program could be read\n";
        for (const res::tag& tag : unreadable) {
            result.problems.push_back(make_problem(tag, 0, "shader/load", "the stage cannot be read"));
        }
        if (result.problems.empty()) {
            result.problems.push_back(make_problem(res::tag{}, 0, "shader/load", "the program has no stage"));
        }
        for (shader_problem& problem : result.problems) {
            problem.program = result.program;
        }
    }
    if (!result.error.empty()) {
        if (!options.quiet) {
            egLOG_ERROR("shader/load", "shader not loaded:\n{}", result.error);
        }
        return result;
    }
    result.headers = std::move(headers);
    return result;
}
