#pragma once

#include <cstdint>
#include <string_view>
#include <snk/common/snk_api.h>

namespace engine
{
	// What this thread does now, for the code that logs without knowing who called it (EPIC-73, #1817): a warning or an error
	// logged while the scope lives ends with it and with the scopes around it, the innermost first:
	//   nothing to spawn [in: system 'game::spawn' of world 'main' < command 'app.advance']
	// Costs two stores until something is logged. Put it where work of others is run, not around a message that names its
	// subject itself. The names must live as long as the scope.
	class SNK_API log_operation
	{
	public:
		// `apart`: the work is not a part of what runs on this thread around it (a task run inline by whoever waits for it).
		enum class chain : std::uint8_t { nested, apart };

		// `owner`: what has it, as "world" and its name; an empty one is left out.
		log_operation(std::string_view what, std::string_view name, std::string_view owner_kind = {}, std::string_view owner = {},
			chain within = chain::nested) noexcept;
		~log_operation();
		log_operation(const log_operation&) = delete;
		log_operation& operator=(const log_operation&) = delete;

		std::string_view what() const noexcept { return m_what; }
		std::string_view name() const noexcept { return m_name; }
		std::string_view owner_kind() const noexcept { return m_owner_kind; }
		std::string_view owner() const noexcept { return m_owner; }
		// The one around this; null for the outermost and for one that stands apart.
		const log_operation* outer() const noexcept { return m_within == chain::nested ? m_previous : nullptr; }

	private:
		std::string_view m_what;
		std::string_view m_name;
		std::string_view m_owner_kind;
		std::string_view m_owner;
		const log_operation* m_previous;
		chain m_within;
	};
}
