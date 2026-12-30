#pragma once
#include "edt_manifest_patch.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The manifest's settings a person edits in the editor: `default_pipeline` (#2110), `bloom` (#2045), `start_scene`
// (#2173) and `package.version` (#2131). No ImGui here.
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

	// The bloom a pipeline takes (#2045).
	struct bloom_range
	{
		float min = 0.f;
		float max = 1.f;
		// Without a "bloom" in the manifest.
		float usual = 0.f;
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
		// Nullopt: the pipeline (empty: the engine's) has no bloom.
		std::function<std::optional<bloom_range>(const std::string& pipeline)> bloom_of;
		// Draws with this bloom at once; nullopt is the pipeline's own.
		std::function<void(std::optional<float>)> draw_bloom;
		std::function<std::optional<float>()> drawn_bloom;
		// render/bloom (cfg or --set) wins over the manifest.
		std::function<bool()> bloom_forced;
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
		// The manifest's `bloom`; none when it has none.
		std::optional<float> bloom;
		// None: the pipeline has no bloom.
		std::optional<bloom_range> takes_bloom;
		bool bloom_forced = false;
		// The manifest's `start_scene`; empty when it has none.
		std::string start_level;
		bool start_level_missing = false;
		// The manifest's `package.version`; empty when it has none or a wrong one.
		std::string game_version;
		bool game_version_wrong = false;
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
		// Writes nothing: the picture while the slider is dragged.
		void preview_bloom(float strength) { m_ports.draw_bloom(strength); }
		void end_preview();
		// Nullopt takes the member out of the manifest. Returns why nothing was written, empty when it was.
		std::string set_bloom(std::optional<float> strength);
		bool can_revert() const
		{
			if (!m_state.error.empty()) return false;
			return m_opened != m_state.pipeline ? !m_state.forced : m_opened_bloom != m_state.bloom;
		}
		std::string revert();
		// Returns why nothing was written, empty when it was.
		std::string set_start_level(const std::string& tag);
		// An empty text takes the version out of the manifest. Returns why nothing was written, empty when it was.
		std::string set_game_version(const std::string& version);
		const std::string& opened() const { return m_opened; }

	private:
		// Writes the two members and draws with them.
		std::string write(const std::string& pipeline, std::optional<float> bloom);
		// Writes what `patch` makes of the manifest, unless the project may not be written or the file changed on disk.
		std::string write_manifest(const std::function<manifest_patch_result(const std::string& text)>& patch);
		// Draws what the manifest says after it was changed outside.
		void apply_outside_change();
		void refresh();

		ports m_ports;
		state m_state;
		std::string m_text;
		std::string m_opened;
		std::optional<float> m_opened_bloom;
	};
}
