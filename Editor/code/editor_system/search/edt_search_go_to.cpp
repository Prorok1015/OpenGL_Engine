#include "edt_search_go_to.h"

bool edt::has_go_to(const search_hit& hit)
{
	return hit.result.kind != search_kind::notice && (!hit.result.command.empty() || static_cast<bool>(hit.result.reveal));
}

bool edt::go_to_result(const search_hit& hit, const go_to_ports& ports)
{
	bool done = false;
	if (!hit.result.command.empty()) {
		done = ports.run_command && ports.run_command(hit.result.command);
	} else if (hit.result.reveal) {
		done = hit.result.reveal();
	}
	if (!done) return false;
	const search_result& result = hit.result;
	const bool opens_a_window = result.kind == search_kind::panel || result.kind == search_kind::setting;
	if (opens_a_window && ports.focus_window) {
		ports.focus_window(result.kind == search_kind::panel || result.path.empty() ? result.title : result.path.front());
	}
	return true;
}
