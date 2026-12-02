#pragma once
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// ImGui-free part of the Game Settings panel (#1544, EPIC-66): the settings a loaded game module declared as rows (caption,
// category, description, current value, the layer it comes from), the checks an edit goes through before it reaches
// gs::game_settings, and the words for what an edit answered. Edits go to the player's layer (gs::game_settings::set); the
// project's layer is shown, never written.
namespace edt::game_settings_view
{
	struct row
	{
		std::uint32_t id = 0;
		// The variable, game/<name>.
		std::string name;
		// The caption, or the name when the module gave none.
		std::string label;
		std::string description;
		std::string category;
		gs::setting_kind kind = gs::setting_kind::boolean;
		gs::setting_source source = gs::setting_source::default_value;
		// The current value as text (true/false, a number, or the text itself).
		std::string value;
		double min = 0.0;
		double max = 0.0;
		double step = 0.0;
		std::vector<std::string> options;
		// --set holds the value: an edit is stored for the player's file but does not show.
		bool pinned_by_command_line = false;

		bool has_range() const { return max > min; }
		// The player's layer has a value to take away.
		bool resettable() const { return source == gs::setting_source::user || source == gs::setting_source::command_line; }
	};

	std::string_view source_text(gs::setting_source source);
	std::vector<row> build_rows(const gs::game_settings& settings);

	// The rows (indices into the vector) of one category, in the order the module declared them; an empty category is "General".
	struct group
	{
		std::string category;
		std::vector<std::size_t> rows;
	};
	// `filter`: a case-insensitive part of the caption, the name or the category; empty: everything.
	std::vector<group> make_groups(const std::vector<row>& rows, std::string_view filter);

	struct edit_result
	{
		bool applied = false;
		// What to tell the person; empty for a plain success.
		std::string message;
	};

	// The checks come first: a value outside the range, a NaN, an infinity or a text that is not one of the options is refused
	// here, never clamped (gs::game_settings::set clamps a number; the person typed it and should hear it was not taken). A
	// setting --set holds is refused too: an edit would go to the player's layer and never show.
	edit_result check_bool(const row& setting);
	edit_result check_int(const row& setting, long long value);
	edit_result check_real(const row& setting, double value);
	edit_result check_text(const row& setting, std::string_view value);

	// Checks and then writes; with `user_file` the player's file is written right after (a failed write keeps the value in memory
	// and says so). Without a player's file nothing is saved and nothing is said per edit: the panel says it once.
	edit_result set_bool(gs::game_settings& settings, const row& setting, bool value, bool user_file);
	edit_result set_int(gs::game_settings& settings, const row& setting, long long value, bool user_file);
	edit_result set_real(gs::game_settings& settings, const row& setting, double value, bool user_file);
	edit_result set_text(gs::game_settings& settings, const row& setting, std::string_view value, bool user_file);
	edit_result reset(gs::game_settings& settings, const row& setting, bool user_file);

	// The settings of one loaded module.
	struct section
	{
		std::string module;
		// The settings the rows were read from, compared and never dereferenced.
		const void* identity = nullptr;
		std::uint64_t generation = 0;
		// The generation the model's own last edit left: later edits of the same frame still match, the rows are read again at
		// the next refresh.
		std::uint64_t own_generation = 0;
		std::vector<row> rows;
		// The rows by category for the filter the model has now.
		std::vector<group> groups;
	};

	// What the panel shows: the settings of every loaded module with settings, rebuilt when the registry or a module's settings
	// changed. The pointer to the settings is never kept: every edit asks the registry again and refuses when they are not the
	// ones the rows were read from.
	class model
	{
	public:
		// Once a frame, before the rows are read. True when rows were rebuilt. A frame where nothing moved allocates nothing.
		bool refresh(const gs::game_settings_registry* registry, bool user_file);
		// A part of a caption, a name or a category, without case; empty: everything. Groups are rebuilt only when it changes.
		void set_filter(std::string_view filter);

		const std::vector<section>& sections() const { return m_sections; }
		// No module, or modules with no setting.
		bool empty() const;
		// Whether the module's row `id` is still there.
		bool has_row(std::string_view module, std::uint32_t id) const;
		// False: there is no player's file, edits stay in memory.
		bool user_file() const { return m_user_file; }

		edit_result set_bool(std::string_view module, std::uint32_t id, bool value);
		edit_result set_int(std::string_view module, std::uint32_t id, long long value);
		edit_result set_real(std::string_view module, std::uint32_t id, double value);
		edit_result set_text(std::string_view module, std::uint32_t id, std::string_view value);
		edit_result reset(std::string_view module, std::uint32_t id);
		// Takes every player's value away, also past a setting that cannot be reset.
		edit_result reset_all();

	private:
		struct target
		{
			gs::game_settings* settings = nullptr;
			const row* entry = nullptr;
			std::string problem;
		};
		target find(std::string_view module, std::uint32_t id) const;
		// The edit `apply` makes on what find found; its write is not taken for a foreign change by the next edit.
		template<class Apply>
		edit_result edit(std::string_view module, std::uint32_t id, Apply apply);
		void remember_own_edit(std::string_view module, const gs::game_settings& settings);
		void rebuild(section& part, const gs::game_settings& settings);

		const gs::game_settings_registry* m_registry = nullptr;
		std::uint64_t m_registry_revision = ~std::uint64_t{ 0 };
		bool m_user_file = true;
		std::string m_filter;
		std::vector<section> m_sections;
	};
}
