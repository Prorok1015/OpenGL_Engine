#pragma once
#include <snk/command/cmd_json_schema.h>

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

// What an agent may ask of a capture (viewport.capture, camera.capture): one place for the MCP bridge and the commands that capture for an agent.
namespace edt::agent_capture
{
	// A request for 8192 x 8192 is a quarter of a gigabyte of readback and copies; the answer is a PNG that has to be base64 encoded and sent.
	inline constexpr std::int64_t max_side = 2048;
	inline constexpr std::int64_t max_pixels = max_side * max_side;
	// The view is read back whole before it is scaled down to that, on the main thread: a view of 8 Mpixels (4K UHD fits) is 32 MiB, plus the
	// flipped copy. A bigger view is refused for an agent instead of read.
	inline constexpr std::int64_t max_source_pixels = 8LL * 1024 * 1024;
	// Longest side of the picture when the agent names neither a size nor max_side (the design's 1280 pixels).
	inline constexpr std::int64_t default_side = 1280;

	// The agent may ask for less than a ceiling, never for more.
	inline void ceiling(boost::json::object& object, const char* key, std::int64_t limit)
	{
		std::int64_t value = limit;
		if (const boost::json::value* given = object.if_contains(key)) {
			if (const std::optional<std::int64_t> number = cmd::json_schema::integer_of(*given)) {
				value = std::min(*number, limit);
			}
		}
		object[key] = value;
	}

	// Limits the size an agent asks of a capture. A size that is not an integer is left for the schema check of the registry to refuse. Returns the
	// reason when the request is too big. The side the agent does not name is derived by the command from the aspect of the view (a tall view and
	// width=2048 would be 2048 x 8192), so the limits go into the request too (max_side, max_pixels): the command refuses a derived side or a pixel
	// count over them before it reads the view back.
	inline std::optional<std::string> limit_args(boost::json::value& args)
	{
		if (!args.is_object()) {
			return std::nullopt;
		}
		boost::json::object& object = args.as_object();
		bool sized = false;
		for (const char* side : { "width", "height" }) {
			const boost::json::value* value = object.if_contains(side);
			if (value == nullptr) {
				continue;
			}
			sized = true;
			const std::optional<std::int64_t> number = cmd::json_schema::integer_of(*value);
			if (number && *number > max_side) {
				return std::string(side) + " is limited to " + std::to_string(max_side) + " pixels for an agent";
			}
		}
		if (!sized && !object.contains("max_side")) {
			object["max_side"] = default_side;
		}
		ceiling(object, "max_side", max_side);
		ceiling(object, "max_pixels", max_pixels);
		ceiling(object, "max_source_pixels", max_source_pixels);
		return std::nullopt;
	}
}
