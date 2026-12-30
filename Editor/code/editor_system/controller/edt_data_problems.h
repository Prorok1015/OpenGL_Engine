#pragma once
#include <snk/desc/desc_base.hpp>
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/resource/res_diagnostics.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace desc { class desc_system; }

namespace edt
{
	// The load warnings and errors of the game module's data documents as the problems of the source "data" (#2256): documents
	// only the game loads would otherwise show them nowhere, and what the module's checks find (desc_system::register_validator).
	// A few documents are loaded at a time and none is kept; checks run one at a time on a compute thread. Main thread.
	class data_problem_publisher
	{
	public:
		static constexpr const char* source = "data";
		static constexpr std::size_t k_max_at_once = 4;
		static constexpr std::size_t k_max_rows = 200;

		using lister = std::function<std::vector<res::tag>()>;
		// What a file is now as a text that changes when its bytes do; empty: no such file.
		using stamper = std::function<std::string(const res::tag&)>;
		// `again`: the document has been read before, and a cached copy of it may hold what it referred to then.
		using loader = std::function<res::res_handle<desc::desc_base>(const res::tag&, bool again)>;

		// Null: no checks. `descs` and `tasks` outlive the loads: clear() or drop_loads() waits for a running check.
		struct checks
		{
			const desc::desc_system* descs = nullptr;
			ds::task_system* tasks = nullptr;
		};

		// Once a frame. When `revision` (of the asset database) moved, the documents whose files changed are read again; when
		// `code` (the game layer's generation) moved, all of them.
		void follow(problem_list& problems, std::uint64_t revision, std::uint64_t code, const lister& list, const stamper& stamp,
			const loader& load, const checks& check);
		// Drops the rows and the loads; the next follow() starts over. Before the game layer of the loads goes.
		void clear(problem_list& problems);
		// As clear(), when the problem list is already gone.
		void drop_loads();
		~data_problem_publisher() { drop_loads(); }

		bool reading() const { return !m_loading.empty() || !m_waiting.empty(); }

	private:
		struct verdict
		{
			std::vector<problem> rows;
			// The document, its parent and what it refers to, and their stamps joined.
			std::vector<res::tag> files;
			std::string stamp;
		};

		struct loading
		{
			res::tag document;
			res::res_handle<desc::desc_base> handle;
			ds::task_handle<std::vector<res::diagnostic>> check = {};
		};

		static std::string stamp_of(const std::vector<res::tag>& files, const stamper& stamp);
		void relist(const lister& list, const stamper& stamp);
		// True once the document has its verdict.
		bool judge(loading& now, const stamper& stamp, const checks& check);
		bool check_running() const;
		void publish(problem_list& problems);

		std::uint64_t m_revision = ~std::uint64_t{ 0 };
		std::uint64_t m_code = 0;
		std::map<std::string, verdict, std::less<>> m_verdicts;
		std::vector<res::tag> m_waiting;
		std::vector<loading> m_loading;
		// Checks of documents that are gone, still running: drop_loads() waits for them too.
		std::vector<ds::task_handle<std::vector<res::diagnostic>>> m_abandoned;
		std::vector<problem> m_rows;
	};
}
