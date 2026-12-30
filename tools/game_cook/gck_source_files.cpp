#include "gck_source_files.h"
#include <snk/common/fs_paths.h>
#include <snk/resource/res_asset_walk.h>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>

namespace fs = std::filesystem;

namespace
{
	constexpr std::string_view k_editor_only_flag = "editor_only";
	// The layer add_layers puts the engine in.
	constexpr std::size_t k_engine_layer = 0;

	std::string folded(std::string_view path)
	{
		return res::asset_name_key(path, true);
	}
}

gck::source_files::source_files(const fs::path& engine_resources, const std::vector<fs::path>& content_roots,
	const std::function<bool()>& stopped)
{
	std::vector<fs::path> layers{ engine_resources };
	layers.insert(layers.end(), content_roots.rbegin(), content_roots.rend());
	add_layers(layers, false, stopped);
	// The files of the engine that the project overrides are still engine:// files.
	add_layers({ engine_resources }, true, stopped);
	index();
}

void gck::source_files::add_layers(const std::vector<fs::path>& layers, bool engine_only, const std::function<bool()>& stopped)
{
	std::unordered_set<std::string> taken;
	for (const source_file& known : m_files) {
		taken.insert(known.paths.begin(), known.paths.end());
	}
	// Exact names on every platform: a pack tells letter case apart, so what Windows would merge is two files here.
	const std::vector<res::asset_walk_file> walk = res::walk_asset_layers(layers, stopped, false);
	const res::asset_walk_pairing pairing = res::pair_asset_metas(walk, false);
	for (std::size_t i = 0; i < walk.size(); ++i) {
		const std::string name = fs_paths::generic_utf8_of(walk[i].relative);
		if (res::is_asset_meta_sidecar(name)) {
			continue;
		}
		source_file file;
		file.file = layers[walk[i].layer] / walk[i].relative;
		file.of_engine = walk[i].layer == k_engine_layer;
		if (engine_only) {
			file.paths = { "engine://" + name };
		} else if (file.of_engine) {
			file.paths = { "engine://" + name, "res://" + name };
		} else {
			file.paths = { "res://" + name };
		}
		if (taken.contains(file.path())) {
			continue;
		}
		// A .resource of another layer belongs to the file of that layer: this one has no ID of its own.
		if (const std::optional<std::size_t> meta = pairing.meta_of[i]; meta && walk[*meta].layer == walk[i].layer) {
			const res::asset_walk_file& sidecar = walk[*meta];
			const res::asset_meta_file read = res::read_asset_meta_file(layers[sidecar.layer], sidecar.relative);
			if (read.meta) {
				file.id = read.meta->guid;
				file.editor_only = std::ranges::find(read.meta->flags, k_editor_only_flag) != read.meta->flags.end();
				if (const json::value* compression = read.meta->settings.if_contains("compression")) {
					file.compression = compression->is_string() ? std::string{ std::string_view{ compression->get_string() } } : json::serialize(*compression);
				}
			} else {
				file.id_problem = std::format("'{}' cannot be read: {}", fs_paths::generic_utf8_of(sidecar.relative), read.error);
			}
		}
		m_files.push_back(std::move(file));
	}
}

void gck::source_files::index()
{
	std::ranges::sort(m_files, {}, [](const source_file& file) -> const std::string& { return file.path(); });
	for (std::size_t i = 0; i < m_files.size(); ++i) {
		for (const std::string& path : m_files[i].paths) {
			m_by_path.emplace(path, i);
			m_by_folded_path.emplace(folded(path), path);
		}
		if (m_files[i].id) {
			const auto [holder, first] = m_by_id.emplace(*m_files[i].id, i);
			if (!first) m_duplicate_ids.emplace_back(i, holder->second);
		}
	}
}

std::optional<std::size_t> gck::source_files::find(std::string_view path) const
{
	const auto found = m_by_path.find(std::string{ path });
	return found == m_by_path.end() ? std::nullopt : std::optional{ found->second };
}

std::optional<std::size_t> gck::source_files::find(const res::asset_id& id) const
{
	const auto found = m_by_id.find(id);
	return found == m_by_id.end() ? std::nullopt : std::optional{ found->second };
}

std::string gck::source_files::other_case(std::string_view path) const
{
	const auto found = m_by_folded_path.find(folded(path));
	return found == m_by_folded_path.end() || found->second == path ? std::string{} : found->second;
}

bool gck::source_files::overrides_engine(std::size_t index) const
{
	const source_file& file = m_files[index];
	return !file.of_engine && find("engine://" + std::string{ res::tag{ file.path() }.relative() }).has_value();
}

std::vector<std::size_t> gck::source_files::below(std::string_view folder) const
{
	std::vector<std::size_t> found;
	for (std::size_t i = 0; i < m_files.size(); ++i) {
		if (!m_files[i].of_engine && m_files[i].path().starts_with(folder)) {
			found.push_back(i);
		}
	}
	return found;
}
