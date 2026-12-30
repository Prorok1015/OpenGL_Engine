#pragma once
#include <snk/desc/desc_base.hpp>
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace edt
{
	// The load warnings and errors of the game module's data documents as the problems of the source "data" (#2256): documents
	// only the game loads would otherwise show them nowhere. A few documents are loaded at a time and none is kept. Main thread.
	class data_problem_publisher
	{
	public:
		static constexpr const char* source = "data";
		static constexpr std::size_t k_max_at_once = 4;
		static constexpr std::size_t k_max_rows = 200;

		using lister = std::function<std::vector<res::tag>()>;
		// What a file is now as a text that changes when its bytes do; empty: no such file.
		using stamper = std::function<std::string(const res::tag&)>;
		using loader = std::function<res::res_handle<desc::desc_base>(const res::tag&)>;

		// Once a frame. When `revision` (of the asset database) moved, the documents whose files changed are read again; when
		// `code` (the game layer's generation) moved, all of them.
		void follow(problem_list& problems, std::uint64_t revision, std::uint64_t code, const lister& list, const stamper& stamp,
			const loader& load);
		// Drops the rows and the loads; the next follow() starts over. Before the game layer of the loads goes.
		void clear(problem_list& problems);
		// As clear(), when the problem list is already gone.
		void drop_loads();

		bool reading() const { return !m_loading.empty() || !m_waiting.empty(); }

	private:
		struct verdict
		{
			std::vector<problem> rows;
			// The document and its parent, and their stamps joined.
			std::vector<res::tag> files;
			std::string stamp;
		};

		struct loading
		{
			res::tag document;
			res::res_handle<desc::desc_base> handle;
		};

		static std::string stamp_of(const std::vector<res::tag>& files, const stamper& stamp);
		void relist(const lister& list, const stamper& stamp);
		// True once the document has its verdict.
		bool judge(const loading& now, const stamper& stamp);
		void publish(problem_list& problems);

		std::uint64_t m_revision = ~std::uint64_t{ 0 };
		std::uint64_t m_code = 0;
		std::map<std::string, verdict, std::less<>> m_verdicts;
		std::vector<res::tag> m_waiting;
		std::vector<loading> m_loading;
		std::vector<problem> m_rows;
	};
}
