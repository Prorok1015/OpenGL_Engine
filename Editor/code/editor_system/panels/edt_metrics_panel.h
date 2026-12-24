#pragma once
#include <snk/editor/edt_panel_base.h>
#include "edt_metrics_model.h"

namespace edt
{
	// View > Metrics (#1815): the frame, the CPU by stage and system, the GPU by pass, the draws and the tasks.
	class metrics_panel final : public panel_base
	{
	public:
		explicit metrics_panel(metrics_model::invoke_fn invoke);

	protected:
		void on_render() override;

	private:
		metrics_model m_model;
	};
}
