#include <snk/scene/scn_timeline_fields.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_schema_components.h>
#include <format>
#include <utility>

namespace
{
	bool kind_fits(scn::timeline_value_type type, desc::field_kind kind)
	{
		using scn::timeline_value_type;
		switch (type) {
		case timeline_value_type::float_: return kind == desc::field_kind::f32;
		case timeline_value_type::vec2: return kind == desc::field_kind::vec2;
		case timeline_value_type::vec3: return kind == desc::field_kind::vec3;
		case timeline_value_type::vec4:
		case timeline_value_type::color: return kind == desc::field_kind::vec4 || kind == desc::field_kind::color;
		case timeline_value_type::quat: return kind == desc::field_kind::quat;
		case timeline_value_type::bool_: return kind == desc::field_kind::boolean;
		case timeline_value_type::enum_: return kind == desc::field_kind::enumeration;
		case timeline_value_type::tag: return kind == desc::field_kind::res_tag || kind == desc::field_kind::desc_ref;
		}
		return false;
	}

	std::string not_animatable(const desc::resolved_field& field, std::string_view path, std::string_view component)
	{
		if (!field.addressable) {
			return std::format("'{}' of '{}' is not animatable: its type, or a structure on the way, is polymorphic or has no default constructor, so its members have no known offset", path, component);
		}
		if (field.schema && field.schema->nullable) {
			return std::format("'{}' of '{}' is not animatable: it is an optional value, which may be absent", path, component);
		}
		return std::format("'{}' of '{}' is not animatable: only a plain bool, float, vector, color or quat member is", path, component);
	}
}

scn::timeline_field scn::check_timeline_field(const component_catalog* catalog, std::string_view component, std::string_view path,
	timeline_value_type type, bool has_descs)
{
	timeline_field out;
	const auto refused = [&out](std::string_view at, std::string reason) {
		out.at = at;
		out.reason = std::move(reason);
		return out;
	};
	out.entry = catalog ? catalog->find(component) : nullptr;
	if (!out.entry) {
		return refused("/component", std::format("no component '{}'", component));
	}
	if (!out.entry->schema) {
		return refused("/component", std::format("component '{}' has no schema: none of its fields can be animated", component));
	}
	const desc::resolved_field field = desc::resolve_field(*out.entry->schema, path);
	if (!field.reason.empty()) {
		return refused("/path", field.reason);
	}
	if (!kind_fits(type, field.kind)) {
		return refused("/type", std::format("'{}' of '{}' is a {} field, the track's keys do not fit it", path, component, desc::to_string(field.kind)));
	}
	out.blob = scn::is_schema_component(*out.entry);
	out.kind = field.kind;

	if (!is_written_through_entry(type)) {
		if (field.offset == desc::k_not_animatable) {
			return refused("/path", not_animatable(field, path, component));
		}
		out.offset = field.offset;
		if (out.blob && field.offset + timeline_field_bytes(type) > out.entry->schema->schema->layout.size) {
			return refused("/path", std::format("'{}' of '{}' lies outside the component", path, component));
		}
		return out;
	}

	if (field.parent_offset == desc::k_not_animatable || !field.leaf || !field.leaf->equal || !field.leaf->assign || !out.entry->patch_field) {
		return refused("/path", field.addressable ? std::format("'{}' of '{}' is not animatable: the structure that holds it has no known place in the component", path, component)
			: not_animatable(field, path, component));
	}
	if (field.kind == desc::field_kind::desc_ref && !has_descs) {
		return refused("/path", std::format("'{}' of '{}' references descs: the bind has no desc_system to read them", path, component));
	}
	out.leaf = field.leaf;
	out.parent_offset = field.parent_offset;
	return out;
}
