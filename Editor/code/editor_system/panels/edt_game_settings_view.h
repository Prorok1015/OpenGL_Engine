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

	std::string source_text(gs::setting_source source);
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
	// here, never clamped (gs::game_settings::set clamps a number; the person typed it and should hear it was not taken).
	edit_result check_bool(const row& setting);
	edit_result check_int(const row& setting, long long value);
	edit_result check_real(const row& setting, double value);
	edit_result check_text(const row& setting, std::string_view value);

	// Checks and then writes; the player's file is written right after (a failed save keeps the value in memory and says so).
	edit_result set_bool(gs::game_settings& settings, const row& setting, bool value);
	edit_result set_int(gs::game_settings& settings, const row& setting, long long value);
	edit_result set_real(gs::game_settings& settings, const row& setting, double value);
	edit_result set_text(gs::game_settings& settings, const row& setting, std::string_view value);
	edit_result reset(gs::game_settings& settings, const row& setting);

	// What the panel shows: the rows of the first loaded module's settings, rebuilt when the registry or the settings changed.
	// The pointer to the settings is never kept: every call asks the registry again.
	class model
	{
	public:
		// Once a frame, before the rows are read. True when the rows were rebuilt.
		bool refresh(const gs::game_settings_registry* registry);

		const std::string& module() const { return m_module; }
		const std::vector<row>& rows() const { return m_rows; }
		// A refresh behind us that found no module, or a module with no setting.
		bool empty() const { return m_rows.empty(); }

		edit_result set_bool(std::uint32_t id, bool value);
		edit_result set_int(std::uint32_t id, long long value);
		edit_result set_real(std::uint32_t id, double value);
		edit_result set_text(std::uint32_t id, std::string_view value);
		edit_result reset(std::uint32_t id);
		edit_result reset_all();

	private:
		const row* find(std::uint32_t id) const;
		gs::game_settings* settings() const;

		const gs::game_settings_registry* m_registry = nullptr;
		std::string m_module;
		std::uint64_t m_registry_revision = ~std::uint64_t{ 0 };
		std::uint64_t m_generation = ~std::uint64_t{ 0 };
		const void* m_identity = nullptr;
		std::vector<row> m_rows;
	};
}
