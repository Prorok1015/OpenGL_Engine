#pragma once
#include <snk/project_migration/pmg_assets.h>
#include <snk/common/fs_paths.h>
#include <snk/project/prj_json_text.h>
#include <snk/project/prj_manifest.h>
#include <snk/model_codec/res_reference.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_asset_walk.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prj::migration
{
	inline constexpr std::uint64_t k_max_desc_bytes = std::uint64_t{ 64 } << 20;

	inline boost::json::value parse_desc_text(std::string_view text, std::string_view what)
	{
		if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
		boost::system::error_code error;
		boost::json::parse_options options;
		options.max_depth = 128;
		boost::json::value root = boost::json::parse(text, error, {}, options);
		if (error || !root.is_object()) throw std::runtime_error(std::format("{} is no JSON object", what));
		return root;
	}

	// A project file by its project-relative path: as this migration left it (the step), or as it is on the disk (the scan).
	using project_reader = std::function<std::string(const std::string& path)>;

	// The descs a desc refers to, as res:// stacks them: the project's files, then the read-only layers (the
	// engine's), highest first; engine:// names the lowest layer only.
	class desc_finder
	{
	public:
		desc_finder(const project_assets& assets, project_reader read)
			: m_assets(assets)
			, m_read(std::move(read))
		{
			for (const auto& [path, asset] : assets.assets()) m_project.emplace(key_of(asset.res_path), path);
		}

		static std::string key_of(std::string_view res_path) { return res::asset_name_key(res_path, res::asset_names_case_insensitive); }

		const project_assets& assets() const { return m_assets; }

		// A {guid, path} names the file that holds its guid now, else its path.
		res::tag tag_of(const boost::json::value& value) const
		{
			if (value.is_string()) return res::tag{ std::string_view(value.as_string()) };
			const std::optional<res::reference> reference = res::reference_from_json(value);
			if (!reference) throw std::runtime_error(std::format("{} is no reference", boost::json::serialize(value)));
			if (!reference->guid.is_nil()) {
				if (std::optional<res::tag> held = m_assets.path_of(reference->guid)) return *held;
			}
			if (reference->path.view().empty()) {
				throw std::runtime_error(std::format("{} names an ID no file holds", boost::json::serialize(value)));
			}
			return reference->path;
		}

		// The path text a stage compares by: a text as it is, {guid, path} by its path (by its guid's file without one).
		std::string stage_path(const boost::json::value& value) const
		{
			if (value.is_null()) return {};
			if (value.is_string()) return std::string(value.as_string());
			if (const std::optional<res::reference> reference = res::reference_from_json(value); reference && !reference->path.view().empty()) {
				return reference->path.string();
			}
			return tag_of(value).string();
		}

		// The file of the project a tag names (a migration may change it); none when read() takes it from a read-only layer.
		std::optional<std::string> project_path(const res::tag& tag) const
		{
			if (tag.protocol() != res::tag::default_protocol()) return std::nullopt;
			const auto found = m_project.find(key_of(tag.relative()));
			return found == m_project.end() ? std::nullopt : std::optional{ found->second };
		}

		boost::json::object read(const res::tag& tag) const
		{
			const std::string_view protocol = tag.protocol();
			const std::string relative(tag.relative());
			if (protocol == res::tag::default_protocol()) {
				if (const auto in_project = m_project.find(key_of(relative)); in_project != m_project.end()) {
					return parse_desc_text(m_read(in_project->second), in_project->second).as_object();
				}
			}
			if (protocol == res::tag::default_protocol() || protocol == res::tag::engine) {
				const std::vector<std::filesystem::path>& layers = m_assets.read_only_layers();
				const std::size_t count = protocol == res::tag::engine ? std::min<std::size_t>(layers.size(), 1) : layers.size();
				for (std::size_t i = count; i-- > 0;) {
					const std::filesystem::path& layer = protocol == res::tag::engine ? layers.front() : layers[i];
					const prj::project_file_text in_layer = prj::read_project_file(layer, fs_paths::path_from_utf8(relative), k_max_desc_bytes);
					if (!in_layer.error.empty()) throw std::runtime_error(std::format("{}: {}", tag.view(), in_layer.error));
					if (in_layer.exists) return parse_desc_text(in_layer.text, tag.view()).as_object();
				}
			}
			throw std::runtime_error(std::format("{} is neither in the project nor in the engine's files", tag.view()));
		}

	private:
		const project_assets& m_assets;
		project_reader m_read;
		// key_of a res path -> the project file the walk lists for it.
		std::map<std::string, std::string> m_project;
	};
}
