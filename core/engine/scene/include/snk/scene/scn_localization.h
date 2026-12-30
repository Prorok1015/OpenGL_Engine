#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_strings.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The localization of the running project (EPIC-76 3.3, 3.4). The language is what `engine/language` says (--set over the
// player over the project), the system's when it says nothing, matched with the languages of the manifest: the code, its
// primary language, else the base. Main thread only.
namespace res
{
	class resource_system;
}

namespace loc
{
	inline constexpr std::string_view k_language_setting = "engine/language";
	inline constexpr std::string_view k_manifest = "res://locale/localization.desc";

	// "ru_RU.UTF-8" -> "ru-RU"; empty for "C", "POSIX" and what names no language.
	SNK_API std::string language_of_posix_locale(std::string_view locale);
	// The language of the user's system, as a BCP-47 code; empty when the system names none.
	SNK_API std::string system_language();
	// The code of `available` that `wanted` asks for (compared without case): itself, else its primary language.
	SNK_API std::optional<std::string> match_language(std::string_view wanted, std::span<const std::string> available);
	// Lets the player's settings keep `engine/language`. While the engine starts, before a game module is loaded.
	SNK_API void open_language_setting();

	// A language code of a project is at most this long (BCP-47 with a script and a region: "zh-Hant-TW").
	inline constexpr std::size_t k_max_language_code = 15;

	// The bus event of every world, once a frame after the strings changed: another language, or a table read again.
	// A world made later does not get it: read language() when it starts. A replay tells it in the recorded frame.
	struct strings_changed
	{
		// The language shown, ended by a zero; empty when the project has none any more.
		char language[k_max_language_code + 1];
		bool language_changed;
	};

	SNK_API std::string strings_changed_json(const strings_changed& event);

	struct language_info
	{
		std::string code;
		// As a language menu shows it.
		std::string name;

		bool operator==(const language_info&) const = default;
	};

	class SNK_API localization
	{
	public:
		localization(res::resource_system& resources, const res::tag& manifest, std::string system_language);
		~localization();
		localization(const localization&) = delete;
		localization& operator=(const localization&) = delete;

		// Once a frame, before anything that shows text: takes a language that was set and files that changed. A new
		// language is shown when all its tables are loaded; until then the previous one stays.
		void update();

		// Goes up when a string may differ from what it was: the language changed, or a table or the manifest.
		std::uint64_t generation() const;
		// The language shown; empty while there is none.
		const std::string& language() const;
		const std::vector<language_info>& languages() const;
		// The player's choice, saved at once and shown by the next update(); "" is the system's language. False, and
		// nothing set, for a language the project does not have.
		bool set_language(std::string_view code);
		// True, with `out` filled, once after each change of what format() answers. The engine posts it as strings_changed.
		bool take_change(strings_changed& out);
		// The language of a replayed recording, shown instead of the setting until end_override(); an empty code (an old
		// recording) shows the setting. Meanwhile set_language changes what is shown and leaves the player's settings.
		void override_language(std::string_view code);
		void end_override();
		// The editor's preview: a language of the project or k_pseudo_language, shown instead of the setting and under
		// override_language(); "" is none. set_language suspends it until resume_preview(), so that the choice of a game
		// in Play is seen.
		void set_preview(std::string_view code);
		const std::string& preview() const;
		bool preview_suspended() const;
		void resume_preview();
		// While held, what is loaded is not shown until show_held_strings(): a replay shows it in the recorded frame.
		void hold_strings(bool held);
		// A change is on its way: a language or a table is chosen or loading.
		bool strings_pending() const;
		// What is on its way is loaded: the next update() shows it.
		bool strings_ready() const;
		// The language that is on its way; the one shown when none is.
		const std::string& coming_language() const;
		// The next update() shows what is on its way, held or not; nothing when none is.
		void show_held_strings();
		// Loads what is on its way and shows it, unless held. Blocks until then. Main thread.
		void finish_loading();
		// What is shown has not been told by take_change() yet.
		bool change_untold() const;
		// Nothing is waiting to be read: what was set is shown.
		bool settled() const;
		// The project has a manifest, and its first tables are still loading.
		bool first_language_pending() const;
		// What writes the player's settings; a choice must not wait for the shutdown a crash never reaches.
		void set_save(std::function<void()> save);

		// Replaces `out` with the string of `key`; the key itself when nothing has it (false). A key, an argument or a
		// count that is missing is logged once a key and generation.
		bool format(std::string& out, std::string_view key, std::span<const argument> arguments = {}) const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
