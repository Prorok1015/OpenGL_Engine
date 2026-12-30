#include <snk/application/application.h>
#include <snk/application/app_loop_run.h>
#include <snk/application/app_loop_service_interface.h>

app::application::application()
{
}

app::application::~application()
{
}

int app::application::run(ds::app_data_storage& storage)
{
	if (!storage.has_value<app::app_loop_service_interface>()) {
		return -1;
	}
	// Every module is initialized by now, so the loop may rely on any service it registered.
	loop_run frames{ storage };
	while (frames.step()) {}
	return 0;
}
