#pragma once
#include <snk/editor/edt_registration.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace loc { class localization; }
namespace res { class resource_system; }

namespace edt
{
	class action_registry;

	// The language the editor shows the project in (EPIC-76 US-76-F): "" is what the project's setting says. A setting of
	// the person, in edt://settings/ and never in the project or the player's settings; the cfg editor/preview_language
	// takes its place for a run. A headless run neither reads nor writes the file, so that its pictures do not depend on it.
	class preview_language
	{
	public:
		struct ports
		{
			res::resource_system& resources;
			// Null when the run has no localization.
			std::function<loc::localization*()> localization;
			bool persisted = true;
		};
		explicit preview_language(ports from);

		const std::string& chosen() const { return m_chosen; }
		// The person's choice, written to the file. Empty, or why nothing was changed.
		std::string choose(std::string_view code);
		// The choice of an agent or a script: shown until the editor closes, so that it does not outlive the one who made it.
		std::string show(std::string_view code);
		// The language a game chose in Play was shown until now.
		void on_play_stopped();
		loc::localization* service() const { return m_ports.localization(); }

	private:
		void apply();

		ports m_ports;
		std::string m_chosen;
	};

	[[nodiscard]] registration register_preview_language_command(action_registry& actions, preview_language& preview);
}
