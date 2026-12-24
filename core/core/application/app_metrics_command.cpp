#include <snk/application/app_metrics_command.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/eng_frame_metrics.h>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace json = boost::json;

namespace
{
	json::array rows_json(const std::vector<ds::metric_row>& rows)
	{
		json::array out;
		out.reserve(rows.size());
		for (const ds::metric_row& row : rows) {
			out.push_back(json::object{ { "name", json::string(row.name) }, { "ms", static_cast<double>(row.ms) },
				{ "worst_ms", static_cast<double>(row.worst_ms) }, { "calls", static_cast<double>(row.calls) } });
		}
		return out;
	}

	const char* gpu_state(const ds::metrics_window* window)
	{
		switch (window ? window->gpu : ds::gpu_metrics::measuring) {
		case ds::gpu_metrics::ready: return "ready";
		case ds::gpu_metrics::unsupported: return "unsupported";
		case ds::gpu_metrics::measuring: break;
		}
		return "measuring";
	}

	json::object lane_json(const ds::task_system& tasks, ds::lane which)
	{
		const ds::lane_load load = tasks.load(which);
		return json::object{ { "threads", tasks.thread_count(which) }, { "queued", load.queued }, { "running", load.running } };
	}

	json::object tasks_json(const ds::task_system& tasks, const cmd::log_read_filter* filter, const cmd::origin& from)
	{
		const auto shown = [&](const std::string& text) {
			return json::string(filter && filter->redact ? filter->redact(text, from) : text);
		};
		json::array list;
		for (const ds::task_info& task : tasks.snapshot()) {
			list.push_back(json::object{ { "id", task.id }, { "name", shown(task.name) }, { "category", shown(task.category) },
				{ "running", task.status == ds::task_status::running }, { "progress", static_cast<double>(task.progress) }, { "note", shown(task.progress_text) } });
		}
		return json::object{ { "compute", lane_json(tasks, ds::lane::compute) }, { "io", lane_json(tasks, ds::lane::io) },
			{ "main_queued", tasks.pending_main(ds::main_class::general) },
			{ "gpu_upload_queued", tasks.pending_main(ds::main_class::gpu_upload) }, { "list", std::move(list) } };
	}

	json::value bytes_json(const std::optional<std::uint64_t>& bytes)
	{
		return bytes ? json::value(*bytes) : json::value(nullptr);
	}

	json::array memory_rows_json(const std::vector<ds::memory_row>& rows)
	{
		json::array out;
		out.reserve(rows.size());
		for (const ds::memory_row& row : rows) {
			out.push_back(json::object{ { "module", json::string(row.module) }, { "what", json::string(row.what) },
				{ "bytes", bytes_json(row.bytes) }, { "count", row.count } });
		}
		return out;
	}

	json::object memory_json(const ds::memory_snapshot& memory)
	{
		json::object out{ { "rows", memory_rows_json(memory.cpu) }, { "accounted_bytes", memory.accounted() },
			{ "unaccounted_bytes", bytes_json(memory.unaccounted()) }, { "process_bytes", nullptr }, { "walk_ms", static_cast<double>(memory.walk_ms) } };
		if (memory.process) {
			out["process_bytes"] = memory.process->bytes;
			out["process_kind"] = memory.process->kind == ds::process_memory_kind::resident ? "resident" : "committed";
		}
		return out;
	}

	json::object video_memory_json(const ds::memory_snapshot& memory)
	{
		json::object out{ { "rows", memory_rows_json(memory.video) } };
		if (memory.textures) {
			out["texture_bytes"] = memory.textures->bytes;
			out["texture_budget_bytes"] = memory.textures->budget;
			out["textures_unloaded"] = memory.textures->unloaded;
		}
		return out;
	}

	bool wanted(const cmd::call& request, std::string_view section)
	{
		const json::value* sections = request.args.as_object().if_contains("sections");
		return !sections || std::ranges::any_of(sections->as_array(), [&](const json::value& name) { return name.as_string() == section; });
	}

	constexpr const char* k_args_schema = R"json({
		"type": "object",
		"properties": {
			"sections": { "type": "array", "items": { "type": "string", "enum": ["frame", "cpu", "gpu", "draws", "video_memory", "memory", "tasks"] },
				"description": "Only these parts; default: all" }
		},
		"additionalProperties": false
	})json";

	// `ROWS`, `HELD` and `LANE` stand for the shapes that repeat.
	constexpr std::string_view k_result_schema = R"json({
		"type": "object",
		"properties": {
			"state": { "type": "string", "enum": ["measuring", "ready"], "description": "measuring: no window is over yet, ask again in a second" },
			"frame": { "type": "object", "properties": {
				"frames": { "type": "integer", "minimum": 0, "description": "Frames in the measured window" },
				"ms": { "type": "number" }, "worst_ms": { "type": "number" },
				"wait_ms": { "type": "number", "description": "The sleep of the frame rate limit, part of ms" }
			}, "required": ["frames", "ms", "worst_ms", "wait_ms"], "additionalProperties": false },
			"cpu": { "type": "object", "properties": { "stages": ROWS, "systems": ROWS },
				"required": ["stages", "systems"], "additionalProperties": false },
			"gpu_state": { "type": "string", "enum": ["measuring", "ready", "unsupported"] },
			"gpu": { "type": "object", "properties": { "passes": ROWS }, "required": ["passes"], "additionalProperties": false },
			"draws": { "type": "object", "properties": { "calls": { "type": "number" }, "triangles": { "type": "number" },
				"debug_lines": { "type": "number" }, "debug_lines_dropped": { "type": "number", "description": "Over debug/draw_max_lines of a world" } },
				"required": ["calls", "triangles", "debug_lines", "debug_lines_dropped"], "additionalProperties": false },
			"memory_state": { "type": "string", "enum": ["measuring", "ready"] },
			"memory": { "type": "object", "properties": {
				"rows": HELD,
				"accounted_bytes": { "type": "integer", "minimum": 0, "description": "The sum of the rows with known bytes" },
				"process_bytes": { "type": ["integer", "null"], "description": "The memory of the process; null: the system did not tell" },
				"process_kind": { "type": "string", "enum": ["committed", "resident"],
					"description": "committed: what the process asked for (Windows). resident: what is in RAM now (Linux), may be less than the rows hold" },
				"unaccounted_bytes": { "type": ["integer", "null"], "description": "process_bytes without the rows, 0 when they are more" },
				"walk_ms": { "type": "number", "description": "What the measuring itself took, once a second" }
			}, "required": ["rows", "accounted_bytes", "process_bytes", "unaccounted_bytes", "walk_ms"], "additionalProperties": false },
			"video_memory": { "type": "object", "properties": {
				"rows": HELD,
				"texture_bytes": { "type": "integer", "minimum": 0 },
				"texture_budget_bytes": { "type": "integer", "minimum": 0, "description": "0: no budget" },
				"textures_unloaded": { "type": "integer", "minimum": 0, "description": "By the budget, since the start" }
			}, "required": ["rows"], "additionalProperties": false },
			"tasks": { "type": "object", "properties": {
				"compute": LANE, "io": LANE,
				"main_queued": { "type": "integer", "minimum": 0 }, "gpu_upload_queued": { "type": "integer", "minimum": 0 },
				"list": { "type": "array", "items": { "type": "object", "properties": {
					"id": { "type": "integer" }, "name": { "type": "string" }, "category": { "type": "string" },
					"running": { "type": "boolean" }, "progress": { "type": "number" }, "note": { "type": "string" }
				}, "required": ["id", "name", "category", "running", "progress", "note"], "additionalProperties": false } }
			}, "required": ["compute", "io", "main_queued", "gpu_upload_queued", "list"], "additionalProperties": false }
		},
		"required": ["state"],
		"additionalProperties": false
	})json";
	constexpr std::string_view k_rows_schema = R"json({ "type": "array", "items": { "type": "object", "properties": {
		"name": { "type": "string" }, "ms": { "type": "number" }, "worst_ms": { "type": "number" }, "calls": { "type": "number" }
	}, "required": ["name", "ms", "worst_ms", "calls"], "additionalProperties": false } })json";
	constexpr std::string_view k_held_schema = R"json({ "type": "array", "items": { "type": "object", "properties": {
		"module": { "type": "string" }, "what": { "type": "string" },
		"bytes": { "type": ["integer", "null"], "description": "null: only the count is known" }, "count": { "type": "integer", "minimum": 0 }
	}, "required": ["module", "what", "bytes", "count"], "additionalProperties": false } })json";
	constexpr std::string_view k_lane_schema = R"json({ "type": "object", "properties": {
		"threads": { "type": "integer", "minimum": 0 }, "queued": { "type": "integer", "minimum": 0 }, "running": { "type": "integer", "minimum": 0 }
	}, "required": ["threads", "queued", "running"], "additionalProperties": false })json";

	json::value result_schema()
	{
		std::string text(k_result_schema);
		const auto fill = [&text](std::string_view name, std::string_view shape) {
			for (std::size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + shape.size())) {
				text.replace(at, name.size(), shape);
			}
		};
		fill("ROWS", k_rows_schema);
		fill("HELD", k_held_schema);
		fill("LANE", k_lane_schema);
		return json::parse(text);
	}
}

cmd::registration app::register_metrics_command(cmd::command_registry& registry, ds::frame_metrics& metrics, const ds::task_system& tasks,
	const cmd::log_read_filter* filter)
{
	cmd::command_desc desc;
	desc.id = "metrics.get";
	desc.summary = "What a frame costs, in ms a frame over the last half second: the CPU by frame stage and world system, the GPU by pipeline pass, "
		"the draws, the memory by module and the video memory by kind (once a second, as the engine estimates them), and the background tasks now. The first call starts the measuring (state: measuring), ask again in a second; it stops 5 seconds "
		"after the last call. The stage `present` includes the wait for vertical sync; gpu and draws are the pipelines' and leave out the editor's own "
		"interface, and gpu the frame's uploads too, so its sum is less than the frame";
	desc.category = cmd::agent_category::read;
	desc.args_schema = json::parse(k_args_schema);
	desc.result_schema = result_schema();
	desc.invoke = [&metrics, &tasks, filter](const cmd::call& request) {
		metrics.watch();
		const ds::metrics_window* window = metrics.window();
		json::object out{ { "state", window ? "ready" : "measuring" } };
		if (window && wanted(request, "frame")) {
			out["frame"] = json::object{ { "frames", window->frames }, { "ms", static_cast<double>(window->frame_ms) },
				{ "worst_ms", static_cast<double>(window->worst_frame_ms) }, { "wait_ms", static_cast<double>(window->wait_ms) } };
		}
		if (window && wanted(request, "cpu")) {
			out["cpu"] = json::object{ { "stages", rows_json(window->stages) }, { "systems", rows_json(window->systems) } };
		}
		if (wanted(request, "gpu")) {
			out["gpu_state"] = gpu_state(window);
			if (window && window->gpu == ds::gpu_metrics::ready) {
				out["gpu"] = json::object{ { "passes", rows_json(window->gpu_passes) } };
			}
		}
		if (window && wanted(request, "draws")) {
			out["draws"] = json::object{ { "calls", static_cast<double>(window->draws) }, { "triangles", static_cast<double>(window->triangles) },
				{ "debug_lines", static_cast<double>(window->debug_lines) }, { "debug_lines_dropped", static_cast<double>(window->debug_lines_dropped) } };
		}
		const bool wants_memory = wanted(request, "memory");
		const bool wants_video = wanted(request, "video_memory");
		if (wants_memory || wants_video) {
			const ds::memory_snapshot* memory = metrics.memory().snapshot();
			out["memory_state"] = memory ? "ready" : "measuring";
			if (memory && wants_memory) out["memory"] = memory_json(*memory);
			if (memory && wants_video) out["video_memory"] = video_memory_json(*memory);
		}
		if (wanted(request, "tasks")) {
			out["tasks"] = tasks_json(tasks, filter, request.from);
		}
		return cmd::result::success(std::move(out));
	};
	return registry.add(std::move(desc));
}
