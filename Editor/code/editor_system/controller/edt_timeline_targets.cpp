#include "edt_timeline_targets.h"
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_fields.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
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
		const auto* local = reg.try_get<scn::local_transform>(entity);
		if (!local) return;
		const glm::mat4& m = local->local;
		const glm::vec3 position{ m[3] };
		const glm::vec3 scale{ glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])) };
		glm::quat rotation = glm::identity<glm::quat>();
		if (scale.x > 0.0f && scale.y > 0.0f && scale.z > 0.0f) {
			rotation = glm::quat_cast(glm::mat3(glm::vec3(m[0]) / scale.x, glm::vec3(m[1]) / scale.y, glm::vec3(m[2]) / scale.z));
		}
		using scn::timeline_value_type;
		out.push_back({ "transform", "/position", "Position", timeline_value_type::vec3, numbers({ position.x, position.y, position.z }), {} });
		out.push_back({ "transform", "/rotation", "Rotation", timeline_value_type::quat, numbers({ rotation.w, rotation.x, rotation.y, rotation.z }), {} });
		out.push_back({ "transform", "/scale", "Scale", timeline_value_type::vec3, numbers({ scale.x, scale.y, scale.z }), {} });
	}

	// What a parameter the material does not set is drawn with: the shader's declared default, else phong's.
	std::vector<float> undeclared_value(const rnd::material_desc& material, std::string_view name)
	{
		if (const rnd::shader_desc* shader = material.shader.get().get()) {
			for (const rnd::shader_parameter& parameter : shader->parameters) {
				if (parameter.usable && parameter.name == name && !parameter.default_value.empty()) {
					return { parameter.default_value.begin(), parameter.default_value.end() };
				}
			}
		}
		const rnd::material_params phong;
		if (name == "albedo") return { phong.diffuse_color.r, phong.diffuse_color.g, phong.diffuse_color.b, phong.diffuse_color.a };
		if (name == "emissive") return { phong.emissive_color.r, phong.emissive_color.g, phong.emissive_color.b, phong.emissive_color.a };
		return { name == "shininess" ? phong.shininess : phong.alpha_cutoff };
	}

	// The value of a material track's first key is what the object is drawn with now: its own override, else its
	// material (parents and instance overrides composed). Unreadable: the track is refused, never a neutral value.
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
		const auto* own = reg.try_get<scn::material_params_override>(entity);
		for (const char* name : { "albedo", "emissive", "shininess", "alpha_cutoff" }) {
			const std::string path = std::string("/uniforms/") + name;
			const std::optional<scn::material_param_slot> param = scn::material_param_of(path);
			if (!param) continue;
			const bool color = param->type == scn::timeline_value_type::color;
			std::string reason = refused;
			std::vector<float> held;
			if (own && (own->mask & (1u << param->slot))) {
				const glm::vec4& value = own->values[param->slot];
				held = { value.r, value.g, value.b, value.a };
			} else if (reason.empty()) {
				const std::optional<std::vector<float>> set = material->uniform_floats(name);
				held = set ? *set : undeclared_value(*material, name);
				if (material->uniform(name) && !set) reason = "the value of the material is not numbers";
			}
			json::value value;
			if (color && held.size() >= 3) {
				value = numbers({ held[0], held[1], held[2], held.size() > 3 ? held[3] : 1.0f });
			} else if (!color && !held.empty()) {
				value = desc::float_json_number(held[0]);
			} else if (reason.empty()) {
				reason = "the value of the material could not be read";
			}
			out.push_back({ "material", path, std::string("Material ") + name, param->type, std::move(value), std::move(reason) });
		}
	}

	struct component_walk
	{
		const scn::component_catalog& catalog;
		const desc::desc_system& descs;
		const std::string& component;
		const json::object& values;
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
				const json::value* held = desc::json_pointer_get(json::value(values), pointer);
				json::value value = held ? *held : field.default_value;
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
	if (!level || !contexts || !descs || path.empty() || !level->has(world)) return out;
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
		node.name = name ? name->name : std::string{ "node" };
		add_transform(reg, entity, node.fields);
		add_material(reg, entity, node.fields);
		catalog.for_each([&](const scn::component_entry& entry) {
			if (!entry.schema || !entry.schema->schema || !entry.contains || !entry.write || !entry.contains(reg, entity)) return;
			json::object values;
			if (!entry.write(*entry.schema, reg, entity, values)) return;
			component_walk{ catalog, *descs, entry.name, values, node.fields }.fields(*entry.schema->schema, {}, entry.name, 0);
		});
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
