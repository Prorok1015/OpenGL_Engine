#include <snk/project/prj_game_version.h>
#include <charconv>
#include <cstddef>
#include <system_error>

std::optional<prj::game_version> prj::parse_game_version(std::string_view text)
{
	game_version out{};
	std::size_t parts = 0;
	const char* at = text.data();
	const char* const end = at + text.size();
	while (parts < out.size()) {
		const auto [next, error] = std::from_chars(at, end, out[parts]);
		if (error != std::errc{} || next == at) return std::nullopt;
		++parts;
		at = next;
		if (at == end) break;
		if (*at != '.' || parts == out.size()) return std::nullopt;
		++at;
	}
	if (parts < 3 || at != end) return std::nullopt;
	return out;
}
