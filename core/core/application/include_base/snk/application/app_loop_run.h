#pragma once
#include <snk/application/app_loop_service_interface.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/snk_api.h>

namespace app
{
	// One run of the frame loop, a frame at a time: for a host whose frames are called from outside, as in a browser (#2281).
	class SNK_API loop_run
	{
	public:
		// `storage` holds the loop's app_loop_service_interface and outlives the run.
		explicit loop_run(ds::app_data_storage& storage);

		// Makes one frame, the first call after the loop's init(). False: the loop is over and terminated. An exception of
		// init() or of the frame ends the run too: the loop is terminated, then the exception goes on.
		bool step();

	private:
		enum class state { new_run, running, over };

		void terminate_after_error();

		ds::app_data_storage& m_storage;
		app_loop_service_interface& m_loop;
		state m_state = state::new_run;
	};
}
