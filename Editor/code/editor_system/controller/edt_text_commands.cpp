#include "edt_text_commands.h"

#include <snk/common/ds/ds_store.hpp>
#include <snk/scene/scn_text.h>

#include <boost/describe.hpp>
#include <boost/mp11/algorithm.hpp>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_max_text_bytes = 64 * 1024;
	constexpr std::size_t k_max_tag_chars = 512;
	// A float the layout would read as a size: finite and within what a text box can mean.
	constexpr double k_max_number = 1.0e6;

	template<class Enum>
	std::optional<Enum> enum_from_name(std::string_view name)
	{
		std::optional<Enum> found;
		boost::mp11::mp_for_each<boost::describe::describe_enumerators<Enum>>([&](auto item) {
			if (name == item.name) found = item.value;
		});
		return found;
	}

	std::optional<double> number_of(const json::value* value)
	{
		if (value == nullptr) return std::nullopt;
		if (value->is_double()) return value->as_double();
		if (value->is_int64()) return static_cast<double>(value->as_int64());
		if (value->is_uint64()) return static_cast<double>(value->as_uint64());
		return std::nullopt;
	}

	cmd::result refuse(std::string why)
	{
		return cmd::result::failure(cmd::codes::invalid_args, std::move(why));
	}

	// The tags an agent may name: a `.font.desc` of the project or the engine (or a memory:// one a test stores). The path after the scheme
	// is relative: no leading slash, no drive or scheme colon, no percent escape, no `..`, no backslash; the resolver checks it again.
	bool font_tag_ok(std::string_view text)
	{
		if (text.empty()) return true;
		if (text.size() > k_max_tag_chars) return false;
		constexpr std::string_view k_schemes[] = { "res://", "engine://", "memory://" };
		const auto scheme = std::ranges::find_if(k_schemes, [&](std::string_view prefix) { return text.starts_with(prefix); });
		if (scheme == std::ranges::end(k_schemes)) return false;
		const std::string_view rest = text.substr(scheme->size());
		if (rest.empty() || rest.front() == '/') return false;
		if (rest.find("..") != std::string_view::npos || rest.find_first_of("\\:%") != std::string_view::npos) return false;
		if (*scheme != "memory://" && !rest.ends_with(".font.desc")) return false;
		return std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
	}

	template<class Enum>
	std::optional<cmd::result> read_enum(const json::object& args, const char* key, Enum& out)
	{
		const json::value* value = args.if_contains(key);
		if (value == nullptr) return std::nullopt;
		const auto parsed = value->is_string() ? enum_from_name<Enum>(std::string_view(value->as_string())) : std::nullopt;
		if (!parsed) return refuse(std::string(key) + " is not one of its values");
		out = *parsed;
		return std::nullopt;
	}

	std::optional<cmd::result> read_number(const json::object& args, const char* key, double low, bool low_open, float& out)
	{
		const json::value* value = args.if_contains(key);
		if (value == nullptr) return std::nullopt;
		const std::optional<double> number = number_of(value);
		const bool below = number && (low_open ? *number <= low : *number < low);
		if (!number || !std::isfinite(*number) || below || *number > k_max_number) {
			return refuse(std::string(key) + " must be a number " + (low_open ? "above " : "of at least ") + std::to_string(static_cast<int>(low)) + " and at most 1000000");
		}
		out = static_cast<float>(*number);
		return std::nullopt;
	}

	cmd::result measure(const ds::app_data_storage& services, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		const json::value* text_value = args.if_contains("text");
		if (text_value == nullptr || !text_value->is_string()) return refuse("text is required: the string to measure");
		const std::string_view text(text_value->as_string());
		if (text.size() > k_max_text_bytes) return refuse("text is longer than 65536 bytes");

		scn::text_measure_request request;
		request.text = text;
		if (const json::value* font = args.if_contains("font")) {
			if (!font->is_string() || !font_tag_ok(std::string_view(font->as_string()))) {
				return refuse("font must be empty or the res:// or engine:// path of a .font.desc: relative, with no '..', ':' or '%'");
			}
			request.font = res::tag{ std::string(font->as_string()) };
		}
		if (auto bad = read_number(args, "size", 0.0, true, request.size)) return *bad;
		if (auto bad = read_number(args, "line_spacing", 0.0, true, request.line_spacing)) return *bad;
		if (const json::value* box = args.if_contains("box")) {
			const json::array* pair = box->if_array();
			const std::optional<double> width = pair && pair->size() == 2 ? number_of(&(*pair)[0]) : std::nullopt;
			const std::optional<double> height = pair && pair->size() == 2 ? number_of(&(*pair)[1]) : std::nullopt;
			const auto fine = [](const std::optional<double>& value) { return value && std::isfinite(*value) && *value >= 0.0 && *value <= k_max_number; };
			if (!fine(width) || !fine(height)) return refuse("box must be [width, height], two numbers from 0 to 1000000");
			request.box = { static_cast<float>(*width), static_cast<float>(*height) };
		}
		if (const json::value* lines = args.if_contains("max_lines")) {
			const std::int64_t* count = lines->if_int64();
			if (count == nullptr || *count < 0 || *count > 100000) return refuse("max_lines must be an integer from 0 to 100000");
			request.max_lines = static_cast<std::uint32_t>(*count);
		}
		if (auto bad = read_enum(args, "wrap", request.wrap)) return *bad;
		if (auto bad = read_enum(args, "overflow", request.overflow)) return *bad;
		if (auto bad = read_enum(args, "align_h", request.align_h)) return *bad;
		if (auto bad = read_enum(args, "align_v", request.align_v)) return *bad;

		const scn::text_measure measured = scn::measure_text(services, request);
		json::object answer{ { "size", json::array{ measured.size.x, measured.size.y } }, { "lines", static_cast<std::int64_t>(measured.lines) },
			{ "truncated", measured.truncated }, { "ready", measured.ready }, { "font_missing", measured.font_missing } };
		if (!measured.ready) {
			answer["note"] = "a font of the chain is still loading, or the editor has no text support: the size is zero, not a guess; call again";
		} else if (measured.font_missing) {
			answer["note"] = "no font of the chain loaded (a missing or broken font file): nothing was laid out";
		}
		return cmd::result::success(std::move(answer));
	}
}

void edt::register_text_commands(cmd::command_registry& commands, const ds::app_data_storage& services, std::vector<registration>& out)
{
	cmd::command_desc measure_text;
	measure_text.id = "text.measure";
	measure_text.summary = "Measure a text without drawing it: the size it takes (the widest line, the lines' height, in the units of `size`), the number "
		"of lines and whether it was cut, laid out with a font, a size and a box as a text component lays it out. `ready: false` means a font is "
		"still loading: call again. Changes nothing";
	measure_text.args_schema = json::parse(R"({"type":"object","properties":{
		"text":{"type":"string","description":"UTF-8; \\n starts a line; at most 65536 bytes."},
		"font":{"type":"string","description":"A .font.desc: res://, engine:// or memory:// path. Empty or absent: the SDK's default font."},
		"size":{"type":"number","minimum":0,"maximum":1000000,"description":"Height of an em, above 0 (default 1)."},
		"box":{"type":"array","items":{"type":"number","minimum":0,"maximum":1000000},"minItems":2,"maxItems":2,"description":"[width, height]; a width of 0 is one line, a height of 0 has no limit (default [0, 0])."},
		"wrap":{"type":"string","enum":["none","word","character"],"description":"Default word."},
		"overflow":{"type":"string","enum":["visible","clip","ellipsis"],"description":"What happens past max_lines or the box height (default visible)."},
		"max_lines":{"type":"integer","minimum":0,"maximum":100000,"description":"0: no limit (default)."},
		"line_spacing":{"type":"number","minimum":0,"maximum":1000000,"description":"Multiplies the font's line height, above 0 (default 1)."},
		"align_h":{"type":"string","enum":["left","center","right"]},
		"align_v":{"type":"string","enum":["top","middle","bottom"]}},
		"required":["text"],"additionalProperties":false})");
	measure_text.result_schema = json::parse(R"({"type":"object","properties":{
		"size":{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":2,"description":"[width, height] in the units of `size`; zero while not ready."},
		"lines":{"type":"integer"},"truncated":{"type":"boolean"},
		"ready":{"type":"boolean","description":"False while a font loads: call again."},
		"font_missing":{"type":"boolean","description":"Ready, but no font of the chain loaded."},
		"note":{"type":"string"}},
		"required":["size","lines","truncated","ready","font_missing"]})");
	measure_text.mutates = false;
	measure_text.category = cmd::agent_category::read;
	measure_text.invoke = [&services](const cmd::call& call) { return measure(services, call); };
	registration added = commands.add(std::move(measure_text));
	if (added.active()) out.push_back(std::move(added));
}
