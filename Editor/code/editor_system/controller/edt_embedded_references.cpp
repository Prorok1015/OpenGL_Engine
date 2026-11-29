#include "edt_embedded_references.h"
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_system.h>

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

	std::optional<res::asset_id> id_of(const res::resource_system& resources, const res::tag& path)
	{
		if (!resources.has_asset_index()) {
			return std::nullopt;
		}
		auto id = resources.asset_id_of(path);
		return id && !id->is_nil() ? id : std::nullopt;
	}
}

edt::reference_normalizer edt::asset_reference_normalizer(const res::resource_system& resources)
{
	return [&resources](const json::value& in) -> json::value {
		if (const json::string* text = in.if_string()) {
			const res::tag path{ std::string(text->data(), text->size()) };
			if (path.protocol() != res::tag::default_protocol()) {
				return in;
			}
			const auto guid = id_of(resources, path);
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
		const auto guid = id_of(resources, read->path);
		return guid ? json::value(reference_object(*guid, read->path)) : in;
	};
}
