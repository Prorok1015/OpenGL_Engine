#include <snk/scene/scn_ecs_assembler.h>
#include "scn_ui_rects.h"
#include <entt/entt.hpp>
#include <snk/resource/res_system.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/common/logger/engine_log.h>

namespace scn {

	void ecs_assembler::assemble_and_apply(
		entt::registry& reg,
		entt::entity e,
		std::string actual_type,
		const res::res_handle<desc::desc_base>& parent_desc,
		const boost::json::object& overrides,
		const std::string_view name,
		bool is_hot_reload) const
	{
		if (!ENGINE_VERIFY(!parent_desc.has_error(), "component '{}': parent desc '{}' failed to load, skipping", name, res::refused_tag(parent_desc).view())) {
			return;
		}

		if (actual_type.empty() && parent_desc.is_valid()) {
			actual_type = parent_desc->get_type();
		}

		if (actual_type.empty()) return;

		const spawner_pair* found = find_spawner(actual_type);
		if (!found) {
			egLOG_WARN("assembler/warning", "No ECS spawner for desc type: {0}", actual_type);
			return;
		}

		bool is_structural = (found->category == spawner_category::structural);

		if (parent_desc.is_valid() && !is_hot_reload && !is_structural) {
			scn::tracked_component_info info{ actual_type, parent_desc.get_tag(), boost::json::object(overrides, boost::json::storage_ptr{}) }; // kept past the caller (#827)
			// Fill before the registry signals, so hot_reload_manager sees the source desc.
			if (reg.all_of<scn::component_tracker>(e)) {
				reg.patch<scn::component_tracker>(e, [&] (scn::component_tracker& tracker) {
					tracker.tracked_components[std::string(name)] = std::move(info);
				});
			} else {
				scn::component_tracker tracker;
				tracker.tracked_components[std::string(name)] = std::move(info);
				reg.emplace<scn::component_tracker>(e, std::move(tracker));
			}
		}

		if (overrides.empty() && parent_desc.is_valid()) {
			if (is_hot_reload && found->patch) {
				found->patch(reg, e, *parent_desc);
			} else {
				run_spawner(*found, reg, e, *parent_desc, name);
			}
			return;
		}

		auto temp_desc = m_desc_sys.create_instance(actual_type, res::tag{});
		if (!temp_desc) {
			egLOG_ERROR("assembler/error", "Failed to create temporary desc of type: {0}", actual_type);
			return;
		}

		if (parent_desc.is_valid()) {
			parent_desc->copy_to(*temp_desc);
		}

		if (!overrides.empty() && parent_desc.is_valid()) {
			// Effective data is serialize(parent) with the overrides merged in recursively; a plain deserialize of
			// the overrides would replace a nested object whole and lose the sibling fields the parent set.
			boost::json::object effective;
			parent_desc->serialize(effective);
			// A guard (#1236): this is the process's memory, so an old module's inline desc without __version is of the
			// current format. Today it is not read back here: temp_desc has no tag, an inline desc needs an owner with
			// one, and the handle comes from copy_to. The root is read by deserialize, not migrated.
			for (auto& member : effective) {
				m_desc_sys.stamp_unversioned(member.value());
			}
			desc::json_deep_merge(effective, overrides);
			temp_desc->deserialize(m_desc_sys, effective);
		} else if (!overrides.empty()) {
			temp_desc->deserialize(m_desc_sys, overrides);
		}

		if (is_hot_reload && found->patch) {
			found->patch(reg, e, *temp_desc);
		} else {
			run_spawner(*found, reg, e, *temp_desc, name);
		}
	}

	void ecs_assembler::trigger_hot_reload_for_component(entt::registry& reg, const res::res_handle<desc::desc_base>& changed_desc) const
	{
		std::vector<entt::entity> rebuilt;
		auto view = reg.view<scn::component_tracker>();
		for (auto entity : view) {
			auto& tracker = view.get<scn::component_tracker>(entity);

			for (const auto& [comp_name, info] : tracker.tracked_components) {
				if (info.source_desc == changed_desc.get_tag()) {
					assemble_and_apply(
						reg,
						entity,
						info.type_name,
						changed_desc,
						info.local_overrides,
						comp_name,
						true
					);
					rebuilt.push_back(entity);
				}
			}
		}
		detail::refill_ui_items(reg, rebuilt);
	}
}