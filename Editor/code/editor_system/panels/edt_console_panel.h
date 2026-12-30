#pragma once
#include <snk/editor/edt_panel_base.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <mutex>
#include <cstddef>

namespace edt
{
	class ui_probe;

	enum class log_level { info, warning, error };

	struct log_entry
	{
		log_level level;
		std::string message;
	};

	class console_panel : public panel_base
	{
	public:
		console_panel();

		void add_log(log_level level, std::string message);
		void clear();

		// Reports the buttons to the headless scripts (area "console"); null: nothing.
		void set_ui_probe(std::shared_ptr<ui_probe> probe) { m_ui_probe = std::move(probe); }

		std::size_t get_log_count() const { return m_logs.size(); }
		std::size_t get_error_count() const;
		std::size_t get_warning_count() const;

	protected:
		void on_render() override;

		static constexpr std::size_t max_log_entries = 10000;

	private:
		mutable std::mutex m_mutex;
		std::vector<log_entry> m_logs;
		bool m_show_info = true;
		bool m_show_warnings = true;
		bool m_show_errors = true;
		bool m_auto_scroll = true;
		std::shared_ptr<ui_probe> m_ui_probe;
	};
}
