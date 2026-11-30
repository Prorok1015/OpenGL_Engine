#include "edt_search_offers.h"

#include <algorithm>

void edt::search_offers::set(const std::string& session, const std::vector<offer>& offers)
{
	std::erase_if(m_offers, [&session](const offer& each) { return each.session == session; });
	const std::size_t count = std::min(offers.size(), k_max);
	m_offers.insert(m_offers.end(), offers.begin(), offers.begin() + static_cast<std::ptrdiff_t>(count));
}

void edt::search_offers::keep_sessions(const std::vector<std::string>& live)
{
	std::erase_if(m_offers, [&live](const offer& each) {
		return std::find(live.begin(), live.end(), each.session) == live.end();
	});
}
