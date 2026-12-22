#include <snk/render/text/rnd_stream_layout.h>

#include <snk/render/shader/rnd_shader_bindings.h>

#include <array>
#include <format>
#include <regex>
#include <string_view>

std::optional<std::string> rnd::stream_layout_problem(const std::string& vertex_source)
{
	struct attribute
	{
		std::string_view type;
		std::string_view meaning;
	};
	static constexpr std::array<attribute, 3> k_stream{ { { "vec3", "position" }, { "vec2", "uv" }, { "vec4", "colour" } } };
	static const std::regex k_input(R"(layout\s*\(\s*location\s*=\s*(\d+)\s*\)\s*in\s+(\w+))");

	const std::string code = blank_comments(vertex_source);
	bool has_position = false;
	for (std::sregex_iterator found(code.begin(), code.end(), k_input), end; found != end; ++found) {
		const std::string location = (*found)[1].str();
		const std::string type = (*found)[2].str();
		if (location.size() != 1 || location[0] < '0' || location[0] > '2') {
			return std::format("input at location {}: the text's vertex has locations 0 (position), 1 (uv) and 2 (colour)",
				location);
		}
		const attribute& expected = k_stream[static_cast<std::size_t>(location[0] - '0')];
		if (type != expected.type) {
			return std::format("location {} is the {} ({}), the shader reads a {}", location, expected.meaning, expected.type,
				type);
		}
		has_position = has_position || location == "0";
	}
	if (!has_position) {
		return std::string("no 'layout (location = 0) in vec3' position");
	}
	return std::nullopt;
}
