#include "edt_embedded_references.h"
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_system.h>
#include <functional>
#include <map>
#include <optional>
#include <string>

namespace
{
	namespace json = boost::json;

	json::object reference_object(const res::asset_id& guid, const res::tag& path)
	{
		json::object out;
		out["guid"] = res::to_text(guid);
		out["path"] = path.view();
		return out;
	}

	// The guid `previous` wrote for each path (a path it wrote with two guids has none): the replaced file's, as in write_references.
	using kept_guids = std::map<std::string, std::optional<res::asset_id>, std::less<>>;

	void collect_kept(const json::value& value, kept_guids& kept, int depth)
	{
		if (depth > 64) {
			return;
		}
		if (const json::object* object = value.if_object()) {
			if (!object->contains("__type")) {
				if (const auto read = res::reference_from_json(value); read && !read->guid.is_nil() && !read->path.view().empty() && object->contains("path")) {
					const auto [at, inserted] = kept.try_emplace(std::string{ read->path.view() }, read->guid);
					if (!inserted && at->second && !(*at->second == read->guid)) {
						at->second = std::nullopt;
					}
					return;
				}
			}
			for (const auto& member : *object) {
				collect_kept(member.value(), kept, depth + 1);
			}
		} else if (const json::array* array = value.if_array()) {
			for (const json::value& element : *array) {
				collect_kept(element, kept, depth + 1);
			}
		}
	}

	struct rule
	{
		const res::resource_system& resources;
		kept_guids kept;

		std::optional<res::asset_id> id_for(const res::tag& path) const
		{
			if (resources.has_asset_index()) {
				if (auto id = resources.asset_id_of(path); id && !id->is_nil()) {
					return id;
				}
			}
			const auto found = kept.find(path.view());
			if (found == kept.end() || !found->second) {
				return std::nullopt;
			}
			if (resources.has_asset_index()) {
				if (const auto now = resources.asset_path_of(*found->second); now && !(*now == path)) {
					return std::nullopt;
				}
			}
			return found->second;
		}
	};
}

edt::reference_normalizer edt::asset_reference_normalizer(const res::resource_system& resources, const json::value& previous)
{
	rule written{ resources, {} };
	collect_kept(previous, written.kept, 0);
	return [written = std::move(written), &resources](const json::value& in) -> json::value {
		if (const json::string* text = in.if_string()) {
			const res::tag path{ std::string(text->data(), text->size()) };
			if (path.protocol() != res::tag::default_protocol()) {
				return in;
			}
			const auto guid = written.id_for(path);
			return guid ? json::value(reference_object(*guid, path)) : in;
		}
		const json::object* object = in.if_object();
		if (!object || object->contains("__type")) {
			return in;
		}
		const auto read = res::reference_from_json(in);
		if (!read) {
			return in;
		}
		if (!read->guid.is_nil()) {
			if (!resources.has_asset_index()) {
				return in;
			}
			const auto now = resources.asset_path_of(read->guid);
			if (!now || now->protocol() != res::tag::default_protocol() || *now == read->path) {
				return in;
			}
			return reference_object(read->guid, *now);
		}
		if (read->path.protocol() != res::tag::default_protocol()) {
			return in;
		}
		const auto guid = written.id_for(read->path);
		return guid ? json::value(reference_object(*guid, read->path)) : in;
	};
}
