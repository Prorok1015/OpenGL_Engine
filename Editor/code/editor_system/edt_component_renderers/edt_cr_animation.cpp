#include "edt_cr_internal.h"
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/model_codec/res_reference.h>
#include <imgui.h>
#include <cstddef>
#include <optional>
#include <string>

void edt::edt_cr_animation_register(edt::renderer_registrar& registry)
{
	// --- animation_collection_desc (read-only) ---
	registry.add<scn::animation_collection_desc>([](scn::prefab_desc::prefab_comp_node& comp) -> bool {
		auto it = comp.overrides.find("clips");
		if (it == comp.overrides.end() || !it->value().is_array()) {
			ImGui::TextDisabled("No clips");
			return false;
		}

		const auto& clips = it->value().as_array();
		ImGui::Text("Clips: %zu", clips.size());
		ImGui::Separator();

		for (std::size_t i = 0; i < clips.size(); ++i) {
			if (!clips[i].is_object()) continue;
			const auto& clip = clips[i].as_object();

			const auto* name = clip.if_contains("name");
			ImGui::BulletText("%s", name && name->is_string() ? name->as_string().c_str() : "unnamed");
			const auto* timeline = clip.if_contains("timeline");
			const auto file = timeline ? res::reference_from_json(*timeline) : std::nullopt;
			ImGui::Indent();
			if (file && file->path.is_valid()) {
				ImGui::TextDisabled("%s", std::string{ file->path.view() }.c_str());
			} else {
				ImGui::TextDisabled("No .anim.desc: the clip does not play. Migrate the project or import the model again");
			}
			ImGui::Unindent();
		}

		return false;
	});
}
