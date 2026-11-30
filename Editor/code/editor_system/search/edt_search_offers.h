#pragma once
#include <snk/editor/edt_search_index.h>

#include <cstddef>
#include <string>
#include <vector>

namespace edt
{
	// What an agent's search.query found, as the person may go to it with a click (#1512): the last few results the agent got, by the agent session.
	// Not a command and not an event: the agents status popup reads it. A result is kept by its source and id and looked up again at the click.
	class search_offers
	{
	public:
		static constexpr std::size_t k_max = 5;

		struct offer
		{
			std::string session;
			std::string source;
			std::string id;
			// As the person reads them (one line, capped): what Show compares with the result as it is by then.
			std::string title;
			std::string path;
		};

		// Replaces the offers of `session` with these (at most k_max, the ones that have something to go to).
		void set(const std::string& session, const std::vector<offer>& offers);
		// Drops the offers of a session that ended.
		void drop_session(const std::string& session);
		const std::vector<offer>& all() const { return m_offers; }

	private:
		std::vector<offer> m_offers;
	};
}
