#pragma once
#include <format>
#include <string>
#include <string_view>

// Base only (include_base/, not installed in the SDK): the text of a reference refused because it closes a cycle of
// desc references (#958), and the chain the editor reads back out of it.
namespace res
{
	inline constexpr std::string_view k_reference_cycle_lead = "' comes back to the file that refers to it (";
	inline constexpr std::string_view k_reference_cycle_tail = "): a cycle of references keeps every file in it loaded "
		"for good. Which reference is refused depends on which file loaded first";

	// `chain`: "owner -> target -> ... -> owner", from the file whose reference is refused.
	inline std::string reference_cycle_text(std::string_view target, std::string_view chain)
	{
		return std::format("'{}{}{}{}", target, k_reference_cycle_lead, chain, k_reference_cycle_tail);
	}

	// The chain of a reference_cycle_text; empty for any other reason.
	inline std::string_view reference_cycle_chain(std::string_view reason)
	{
		const std::size_t lead = reason.find(k_reference_cycle_lead);
		if (lead == std::string_view::npos || !reason.ends_with(k_reference_cycle_tail)) return {};
		const std::size_t from = lead + k_reference_cycle_lead.size();
		const std::size_t to = reason.size() - k_reference_cycle_tail.size();
		return from <= to ? reason.substr(from, to - from) : std::string_view{};
	}
}
