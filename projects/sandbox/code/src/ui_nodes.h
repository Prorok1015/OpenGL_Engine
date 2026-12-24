#pragma once
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <entt/entt.hpp>

#include <string>
#include <string_view>
#include <utility>

namespace sandbox
{
	// Writes the text of the node `node` under `under`; nothing when there is no such node or it says that already.
	inline void set_text(entt::registry& reg, entt::entity under, std::string_view node, std::string value)
	{
		const entt::entity e = scn::find_node(reg, under, node);
		if (e == entt::null) return;
		const auto* text = reg.try_get<scn::text_component>(e);
		if (!text || text->text == value) return;
		reg.patch<scn::text_component>(e, [&](scn::text_component& shown) { shown.text = std::move(value); });
	}
}
