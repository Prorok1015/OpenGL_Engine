#pragma once
#include "edt_asset_picker.h"
#include "edt_data_document_panel.h"
#include "edt_pipeline_check.h"
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace edt
{
	class data_document;
	struct editor_services;

	// What a pipeline window reports to Problems: the rows of its document's check, by the file (an empty list: none).
	using pipeline_problem_sink = std::function<void(const res::tag& file, std::vector<problem> rows)>;

	// The window of a pipeline_desc data document (EPIC-85 section 5, #1628): the fields, Save, banners and status of data_document_panel and
	// the `passes` field as a list of links (name, the pass it is made from, enabled, the view condition, order) over pipeline_links; under
	// each link what it comes to once merged over its pass and the problems the check found at its pointer. The check runs over the value
	// as it is shown, unsaved edits included, whenever the document changes or a pass it names is still loading.
	class pipeline_window_panel final : public data_document_panel
	{
	public:
		pipeline_window_panel(data_document& document, editor_services& services, document_id id, bool quiet = false);
		~pipeline_window_panel() override;

		void set_problem_sink(pipeline_problem_sink sink) { m_sink = std::move(sink); }
		// The renderer's pass types; they outlive the window.
		void set_pass_types(const rnd::pipeline_pass_registry& types) { m_types = &types; }
		const pipeline_check& check() const { return m_check; }
		// Once a frame, drawn or not (the host calls it): the check runs again when the document changed, while a pass is loading and once
		// a second otherwise (a pass file edited or fixed on disk changes the answer with no change of this document), so a window in a
		// hidden tab keeps its Problems rows right. `now` is the clock the throttle reads.
		void update(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

	protected:
		void draw_before_fields() override;
		void draw_after_fields() override;
		bool draw_custom_field(const std::string& label, boost::json::value& value) override;

	private:
		void refresh_check(std::chrono::steady_clock::time_point now);
		void forget_name_edit();
		void draw_group(const boost::json::object& group, std::size_t index) const;
		bool draw_link(boost::json::array& links, std::size_t index);
		bool draw_pass_picker(boost::json::array& links);
		std::vector<problem> rows() const;

		data_document& m_document;
		editor_services& m_services;
		const rnd::pipeline_pass_registry* m_types = nullptr;
		pipeline_checker m_checker;
		pipeline_check m_check;
		std::uint64_t m_checked_generation = ~std::uint64_t{ 0 };
		std::chrono::steady_clock::time_point m_checked_at{};
		// The file the rows were published for: the document may be gone when the window is.
		res::tag m_published_file;
		pipeline_problem_sink m_sink;
		std::vector<problem> m_published;
		bool m_published_any = false;
		// The name being typed, until the field is let go.
		std::size_t m_name_index = ~std::size_t{ 0 };
		std::string m_name_text;
		std::string m_name_refused;
		// The link whose pass the picker changes; links.size() adds one.
		std::size_t m_pick_index = 0;
		bool m_open_picker = false;
		std::uint64_t m_pick_generation = 0;
		std::string m_query;
		picker::page_cache m_page;
	};
}
