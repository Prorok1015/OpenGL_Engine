#pragma once
#include <snk/editor/edt_panel_base.h>
#include "edt_task_list_model.h"

namespace edt
{
	// View > Tasks (#1849): what runs and waits in the background, with a cancel for the jobs that take one.
	class task_list_panel final : public panel_base
	{
	public:
		explicit task_list_panel(task_list_model::ports from);

	protected:
		void on_render() override;

	private:
		task_list_model m_model;
	};
}
