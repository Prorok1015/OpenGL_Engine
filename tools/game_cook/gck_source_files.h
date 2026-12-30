#pragma once
#include <snk/game_cook/gck_report.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gck
{
	struct source_file
	{
		std::filesystem::path file;
		// The tags it answers to in the pack: "res://a.desc"; for a file of the engine "engine://a.desc", and res:// too
		// unless the project has a file of that path.
		std::vector<std::string> paths;
		bool of_engine = false;
		std::optional<res::asset_id> id;
		// Why its .resource gives no ID; empty when it does, or there is none.
		std::string id_problem;
		bool editor_only = false;
		// "compression" of the settings in its .resource; empty: not named.
		std::string compression;

		const std::string& path() const { return paths.front(); }
	};

	// The files of a project and of the engine as they are on the disk, by the exact names the disk has.
	class source_files
	{
	public:
		// `content_roots`: highest priority first, as in the manifest. Stops early, leaving files out, once `stopped` says so.
		source_files(const std::filesystem::path& engine_resources, const std::vector<std::filesystem::path>& content_roots,
			const std::function<bool()>& stopped);

		const std::vector<source_file>& files() const { return m_files; }

		// `path` as pack_path_of gives it.
		std::optional<std::size_t> find(std::string_view path) const;
		std::optional<std::size_t> find(const res::asset_id& id) const;
		// The path that differs from `path` in the case of ASCII letters only; empty when there is none.
		std::string other_case(std::string_view path) const;
		// The files with the ID of a file before them, and that file.
		const std::vector<std::pair<std::size_t, std::size_t>>& duplicate_ids() const { return m_duplicate_ids; }
		// Whether the engine has a file of the same path, which this file of the project stands in for.
		bool overrides_engine(std::size_t index) const;
		// The files of the project below `folder` ("res://cards/"), sorted.
		std::vector<std::size_t> below(std::string_view folder) const;

	private:
		void add_layers(const std::vector<std::filesystem::path>& layers, bool engine_only, const std::function<bool()>& stopped);
		void index();

		std::vector<source_file> m_files;
		std::unordered_map<std::string, std::size_t> m_by_path;
		std::unordered_map<std::string, std::string> m_by_folded_path;
		std::unordered_map<res::asset_id, std::size_t> m_by_id;
		std::vector<std::pair<std::size_t, std::size_t>> m_duplicate_ids;
	};
}
