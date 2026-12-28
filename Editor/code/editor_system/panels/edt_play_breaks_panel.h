#pragma once
#include <snk/editor/edt_panel_base.h>
#include "edt_play_breaks.h"
#include <functional>
#include <string>
#include <vector>

namespace edt
{
	class play_session;

	// View > Play Breaks (#565): pause Play when more than N entities have a component.
	class play_breaks_panel final : public panel_base
	{
	public:
		explicit play_breaks_panel(std::function<play_session*()> play);

	protected:
		void on_before_begin() override;
		void on_render() override;

	private:
		std::function<play_session*()> m_play;
		// What is being edited; taken from the session while no field is held.
		std::vector<play_break> m_rows;
		bool m_editing = false;
		std::string m_error;
	};
}
