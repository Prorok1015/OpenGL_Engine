#include "edt_timeline_targets.h"
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_fields.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <optional>

namespace json = boost::json;

namespace
{
	constexpr int k_depth_of_structures = 4;

	std::optional<scn::timeline_value_type> type_of(desc::field_kind kind)
	{
		using scn::timeline_value_type;
		switch (kind) {
		case desc::field_kind::f32: return timeline_value_type::float_;
		case desc::field_kind::vec2: return timeline_value_type::vec2;
		case desc::field_kind::vec3: return timeline_value_type::vec3;
		case desc::field_kind::vec4: return timeline_value_type::vec4;
		case desc::field_kind::color: return timeline_value_type::color;
		case desc::field_kind::quat: return timeline_value_type::quat;
		case desc::field_kind::boolean: return timeline_value_type::bool_;
		case desc::field_kind::enumeration: return timeline_value_type::enum_;
		case desc::field_kind::res_tag:
		case desc::field_kind::desc_ref: return timeline_value_type::tag;
		default: return std::nullopt;
		}
	}

	json::array numbers(std::initializer_list<float> values)
	{
		json::array out;
		for (const float value : values) out.push_back(desc::float_json_number(value));
		return out;
	}

	void add_transform(const entt::registry& reg, entt::entity entity, std::vector<edt::timeline_target_field>& out)
	{
		if (!reg.all_of<scn::local_transform>(entity)) return;
		const std::array<float, 4> position = scn::timeline_channel_now(reg, entity, scn::k_trs_position);
		const std::array<float, 4> rotation = scn::timeline_channel_now(reg, entity, scn::k_trs_rotation);
		const std::array<float, 4> scale = scn::timeline_channel_now(reg, entity, scn::k_trs_scale);
		using scn::timeline_value_type;
		out.push_back({ "transform", "/position", "Position", timeline_value_type::vec3, numbers({ position[0], position[1], position[2] }), {} });
		out.push_back({ "transform", "/rotation", "Rotation", timeline_value_type::quat, numbers({ rotation[3], rotation[0], rotation[1], rotation[2] }), {} });
		out.push_back({ "transform", "/scale", "Scale", timeline_value_type::vec3, numbers({ scale[0], scale[1], scale[2] }), {} });
	}

	// The value of a material track's first key is what the object is drawn with now, by the rule of the bind. Unreadable:
	// the track is refused, never a neutral value.
	void add_material(const entt::registry& reg, entt::entity entity, std::vector<edt::timeline_target_field>& out)
	{
		const auto* component = reg.try_get<scn::material_desc_component>(entity);
		if (!component) return;
		const std::shared_ptr<scn::material_desc> material = component->mlt_desc.get();
		std::string refused;
		if (const auto* layout = reg.ctx().find<scn::material_params_layout>(); layout && layout->state && !layout->state->phong) {
			refused = "the world's materials are made by a module's material compiler";
		} else if (!material) {
			refused = "the material of the node is not loaded";
		} else if (material->shader.is_valid() && !material->shader.get()) {
			refused = "the shader of the material is not loaded";
		}
		std::vector<scn::timeline_material_param> params = scn::timeline_material_params(reg, entity);
		if (params.empty()) {
			// Not loaded yet: phong's, so the menu says why it offers none of them.
			using scn::timeline_value_type;
			params = { { "albedo", timeline_value_type::color }, { "emissive", timeline_value_type::color },
				{ "shininess", timeline_value_type::float_ }, { "alpha_cutoff", timeline_value_type::float_ } };
		}
		for (const scn::timeline_material_param& param : params) {
			const std::array<float, 4> held = scn::timeline_material_now(reg, entity, param.name);
			json::value value = desc::float_json_number(held[0]);
			if (const std::size_t count = scn::stride_of(param.type); count > 1) {
				json::array items;
				for (std::size_t i = 0; i < count; ++i) items.push_back(desc::float_json_number(held[i]));
				value = std::move(items);
			}
			out.push_back({ "material", "/uniforms/" + param.name, "Material " + param.name, param.type, std::move(value), refused });
		}
	}

	// A node without a name: what it is (its first component) and its id.
	std::string unnamed(const std::vector<edt::timeline_target_field>& fields, std::uint64_t id)
	{
		const auto first = std::ranges::find_if(fields, [](const edt::timeline_target_field& field) {
			return field.component != "transform" && field.component != "material";
		});
		return (first != fields.end() ? first->component : std::string{ "node" }) + " " + desc::format_node_id(id);
	}

	struct component_walk
	{
		const scn::component_catalog& catalog;
		const desc::desc_system& descs;
		const std::string& component;
		// The component as the live world holds it now.
		const json::value values;
		std::vector<edt::timeline_target_field>& out;

		void fields(const desc::type_schema& schema, const std::string& prefix, const std::string& label, int depth)
		{
			for (const desc::field_schema& field : schema.fields) {
				if (field.editor_hidden) continue;
				const std::string pointer = prefix + field.key;
				const std::string shown = label + (label.empty() ? "" : " / ") + field.name;
				if (field.kind == desc::field_kind::structure && depth < k_depth_of_structures) {
					if (const desc::type_schema* inner = descs.find_schema(field.ref_type)) fields(*inner, pointer, shown, depth + 1);
					continue;
				}
				const std::optional<scn::timeline_value_type> type = type_of(field.kind);
				if (!type) continue;
				const scn::timeline_field checked = scn::check_timeline_field(&catalog, component, pointer, *type, true);
				const json::value* held = desc::json_pointer_get(values, pointer);
				json::value value = held ? *held : field.default_value;
				// A desc writes a quat as x, y, z, w; a key of a track holds w, x, y, z.
				if (const json::array* quat = value.if_array(); quat && *type == scn::timeline_value_type::quat && quat->size() == 4) {
					value = json::array{ (*quat)[3], (*quat)[0], (*quat)[1], (*quat)[2] };
				}
				std::string refused = checked.reason;
				if (refused.empty() && (value.is_null() || (value.is_string() && value.get_string().empty()))) {
					refused = "it has no value to start a track with";
				}
				out.push_back({ component, pointer, shown, *type, std::move(value), std::move(refused) });
			}
		}
	};
}

std::vector<edt::timeline_target_node> edt::timeline_targets(const editor_services& services, const std::string& world,
	const std::vector<std::uint64_t>& path, const scn::timeline_desc& clip)
{
	std::vector<timeline_target_node> out;
	scn::context_set* level = services.level_set();
	const auto contexts = services.ctx_manager.lock();
	const desc::desc_system* descs = services.descs();
	if (!level || !contexts || !contexts->game_layer() || !descs || path.empty() || !level->has(world)) return out;
	const entt::registry& reg = level->get(world).state();
	const scn::component_catalog& catalog = contexts->game_layer()->catalog();

	const auto view = reg.view<const scn::node_id_component>();
	std::vector<std::pair<std::vector<std::uint64_t>, entt::entity>> nodes;
	for (const entt::entity entity : view) {
		const auto& id = view.get<const scn::node_id_component>(entity).path;
		if (id.size() >= path.size() && std::equal(path.begin(), path.end(), id.begin())) {
			nodes.emplace_back(std::vector<std::uint64_t>(id.begin(), id.end()), entity);
		}
	}
	std::ranges::sort(nodes, {}, [](const auto& node) -> const std::vector<std::uint64_t>& { return node.first; });

	for (const auto& [id, entity] : nodes) {
		timeline_target_node node;
		node.path = id;
		for (std::size_t i = path.size(); i < id.size(); ++i) node.target.push_back(desc::format_node_id(id[i]));
		const auto* name = reg.try_get<scn::name_component>(entity);
		add_transform(reg, entity, node.fields);
		add_material(reg, entity, node.fields);
		catalog.for_each([&](const scn::component_entry& entry) {
			// A resource of the world is no node's: a track of it never plays.
			if (entry.category == scn::component_category::ctx) return;
			if (!entry.schema || !entry.schema->schema || !entry.write || !scn::holds(entry, reg, entity)) return;
			json::object values;
			if (!entry.write(*entry.schema, reg, entity, values)) return;
			component_walk{ catalog, *descs, entry.name, std::move(values), node.fields }.fields(*entry.schema->schema, {}, entry.name, 0);
		});
		node.name = name && !name->name.empty() ? name->name : unnamed(node.fields, id.back());
		for (timeline_target_field& field : node.fields) {
			const bool taken = std::ranges::any_of(clip.tracks, [&](const scn::timeline_track& track) {
				return track.target == node.target && track.component == field.component && track.path == field.path;
			});
			if (taken) field.refused = "the clip has a track for it already";
		}
		out.push_back(std::move(node));
	}
	return out;
}

edt::timeline_offer edt::timeline_offer_of(const editor_services& services, const timeline_node_preview& preview, std::uint64_t owner,
	const res::tag& clip_file, const std::optional<timeline_node_preview::target>& selected, const scn::timeline_desc& clip)
{
	std::optional<timeline_node_preview::target> root = preview.previewed(owner);
	if (!root) root = selected ? preview.player_above(clip_file, *selected) : preview.node_playing(clip_file);
	if (!root) {
		return { {}, selected ? "no player of this clip is on the selected node or above it: preview the clip on a node first"
			: "select the node of the level the clip animates" };
	}
	if (std::string why = preview.key_refusal(owner, *root); !why.empty()) return { {}, std::move(why) };
	timeline_offer out{ timeline_targets(services, root->world, root->path, clip), {} };
	if (out.nodes.empty()) out.refused = "the node is not in the live world";
	return out;
}

bool edt::is_component_shown_as(std::string_view component, std::string_view shown)
{
	constexpr std::string_view suffix = "_desc";
	if (component == shown) return true;
	if (!shown.ends_with(suffix)) return false;
	shown.remove_suffix(suffix.size());
	return component.starts_with("scn.") && component.substr(4) == shown;
}
