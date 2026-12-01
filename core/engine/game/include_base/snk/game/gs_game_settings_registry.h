#pragma once
#include <snk/common/snk_api.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Base only (include_base/, not installed in the SDK).
//
// Where the host finds the gs::game_settings of a loaded game module (#1544): the settings live in the module layer's own
// storage, which the editor cannot reach, so the layer lists them here under the module's name while it exists. A module
// never sees the registry. Main thread only, like the settings (checked).
namespace gs {
	class game_settings;

	class SNK_API game_settings_registry {
	public:
		// The same module again replaces its entry (warned): a module that loads again has new settings.
		void add(std::string_view module, game_settings& settings);
		// Before the settings are destroyed.
		void remove(const game_settings& settings);

		// Null when no loaded module has settings under that name. Do not keep the pointer: a module's unload or hot reload
		// frees it. Ask again whenever revision() has moved.
		game_settings* find(std::string_view module) const;
		std::vector<std::string> modules() const;
		// Grows with every add() and remove().
		std::uint64_t revision() const;

	private:
		struct entry {
			std::string module;
			game_settings* settings = nullptr;
		};
		std::vector<entry> m_entries;
		std::uint64_t m_revision = 0;
	};
}
