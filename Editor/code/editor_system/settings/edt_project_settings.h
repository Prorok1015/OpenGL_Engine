#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The manifest's settings a person edits in the editor: `default_pipeline` (#2110) and `start_scene` (#2173). No ImGui here.
namespace edt::project_settings
{
	inline constexpr std::string_view k_linear_pipeline = "res://pipelines/linear.pipeline.desc";
	inline constexpr std::string_view k_engine_pipeline = "res://pipelines/default.pipeline.desc";

	enum class lighting
	{
		classic,
		linear,
		custom,
	};

	struct ports
	{
		std::function<std::optional<std::filesystem::path>()> project_root;
		std::function<bool(const std::string& tag)> exists;
		// Draws with the pipeline at once; an empty text is the engine's.
		std::function<void(const std::string& tag)> apply;
		// The pipeline `apply` was last given, or the one the project was opened with.
		std::function<std::string()> drawn;
		// render/default_pipeline (cfg or --set) wins over the manifest.
		std::function<bool()> forced;
		// Why the project may not be written now (a migration); nullopt when it may.
		std::function<std::optional<std::string>()> write_blocker;
		// The open project now starts with this level.
		std::function<void(const std::string& tag)> apply_start_level;
		// The start level of the open project; empty when it has none.
		std::function<std::string()> start_level;
	};

	struct state
	{
		lighting choice = lighting::classic;
		// The manifest's `default_pipeline`; empty when it has none.
		std::string pipeline;
		bool missing = false;
		bool linear_available = false;
		bool forced = false;
		// The manifest's `start_scene`; empty when it has none.
		std::string start_level;
		bool start_level_missing = false;
		// Why the manifest cannot be edited.
		std::string error;
	};

	class model
	{
	public:
		explicit model(ports to) : m_ports(std::move(to)) {}

		// Reads the manifest and remembers its choice as the one revert() puts back.
		void open();
		void reload();
		// Reads the manifest again when the file changed since.
		void follow_disk();
		const state& view() const { return m_state; }

		// `custom` is the path of lighting::custom. Returns why nothing was written, empty when it was.
		std::string choose(lighting choice, std::string_view custom = {});
		bool can_revert() const { return m_state.error.empty() && m_opened != m_state.pipeline; }
		std::string revert();
		// Returns why nothing was written, empty when it was.
		std::string set_start_level(const std::string& tag);
		const std::string& opened() const { return m_opened; }

	private:
		std::string write(const std::string& pipeline);
		std::string write_member(std::string_view key, const std::string& value);
		// Draws what the manifest says after it was changed outside.
		void apply_outside_change();
		void refresh();

		ports m_ports;
		state m_state;
		std::string m_text;
		std::string m_opened;
	};
}
