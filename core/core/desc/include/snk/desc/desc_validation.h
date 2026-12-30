#pragma once
#include <snk/common/snk_api.h>
#include <snk/resource/res_diagnostics.h>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace desc
{
	class desc_base;

	// What a check of a document (desc_system::register_validator) found wrong with it.
	class SNK_API validation_report
	{
	public:
		// Kept per document; more are only counted.
		static constexpr std::size_t max_items = 64;

		// `json_path`: a JSON pointer to the field in the document's file; empty: the whole file.
		void error(std::string_view json_path, std::string message);
		void warning(std::string_view json_path, std::string message);

		// What was kept, then a warning with the count of the rest.
		std::vector<res::diagnostic> take();

	private:
		void add(res::diagnostic_severity severity, std::string_view json_path, std::string message);

		std::vector<res::diagnostic> m_items;
		std::size_t m_left_out = 0;
	};

	using validator_fn = std::function<void(const desc_base&, validation_report&)>;
}
