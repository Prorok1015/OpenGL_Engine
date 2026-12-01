#include "rnd_texture_commands.h"
#include <snk/command/cmd_types.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::int64_t default_count = 20;
	// No budget until US-65-G: the textures are never evicted.
	constexpr std::uint64_t texture_budget_bytes = 0;
}

cmd::registration rnd::register_texture_commands(cmd::command_registry& registry, const texture_manager& textures)
{
	cmd::command_desc desc;
	desc.id = "render.textures";
	desc.summary = "Estimated video memory of the renderer's textures: the total, the budget (0: none) and the largest textures";
	desc.category = cmd::agent_category::read;
	desc.args_schema = json::parse(R"json({
		"type": "object",
		"properties": {
			"count": { "type": "integer", "minimum": 0, "maximum": 1000,
				"description": "How many of the largest textures to list (default 20)" }
		},
		"additionalProperties": false
	})json");
	desc.result_schema = json::parse(R"json({
		"type": "object",
		"properties": {
			"bytes": { "type": "integer", "minimum": 0 },
			"budget_bytes": { "type": "integer", "minimum": 0 },
			"slots": { "type": "integer", "minimum": 0 },
			"filled": { "type": "integer", "minimum": 0 },
			"largest": { "type": "array", "items": {
				"type": "object",
				"properties": {
					"tag": { "type": "string" },
					"bytes": { "type": "integer", "minimum": 0 },
					"width": { "type": "integer", "minimum": 0 },
					"height": { "type": "integer", "minimum": 0 }
				},
				"required": ["tag", "bytes", "width", "height"],
				"additionalProperties": false
			} }
		},
		"required": ["bytes", "budget_bytes", "slots", "filled", "largest"],
		"additionalProperties": false
	})json");
	desc.invoke = [&textures](const cmd::call& request) {
		std::int64_t count = default_count;
		if (request.args.is_object()) {
			if (const json::value* given = request.args.as_object().if_contains("count"); given && given->is_int64()) {
				count = given->as_int64();
			}
		}
		const texture_stats stats = textures.stats();
		json::array largest;
		for (const texture_memory_entry& entry : textures.largest(static_cast<std::size_t>(count))) {
			largest.push_back(json::object{
				{ "tag", std::string(entry.tag.view()) },
				{ "bytes", entry.bytes },
				{ "width", entry.width },
				{ "height", entry.height } });
		}
		return cmd::result::success(json::object{
			{ "bytes", stats.bytes },
			{ "budget_bytes", texture_budget_bytes },
			{ "slots", stats.slots },
			{ "filled", stats.filled },
			{ "largest", std::move(largest) } });
	};
	return registry.add(std::move(desc));
}
