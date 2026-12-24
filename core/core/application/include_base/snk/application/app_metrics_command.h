#pragma once
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_registry.h>
#include <snk/common/snk_api.h>

namespace ds { class frame_metrics; class task_system; }

namespace app
{
	// Registers `metrics.get{sections?}`: what a frame costs (ds::frame_metrics), who holds the memory and what the tasks do now. Each call keeps the
	// measuring on for frame_metrics::k_watch_time, so the first answer has no times yet (`measuring`). The Metrics panel of
	// the editor calls it too, so a person and an agent read the same numbers. `filter` (may be null) decides what a caller
	// reads of the tasks' names. All of them must outlive the registration.
	[[nodiscard]] SNK_API cmd::registration register_metrics_command(cmd::command_registry& registry, ds::frame_metrics& metrics,
		const ds::task_system& tasks, const cmd::log_read_filter* filter);
}
