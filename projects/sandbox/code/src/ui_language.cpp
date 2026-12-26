#include "ui_language.h"

#include <snk/ecs/ecs_channel.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/ui/scn_ui_pointer.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <array>
#include <memory>

namespace
{
	// One of each form a Russian plural has, and a number that takes the form of 1 again.
	constexpr std::array<std::int64_t, 4> k_counts{ 1, 2, 5, 21 };

	struct ui_language_state
	{
		std::size_t count = 0;
	};

	class ui_language_system final : public ecs::system_interface
	{
	public:
		explicit ui_language_system(gs::module_context* context) : m_context(context) {}

		void update(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
		{
			auto& state = reg.ctx().emplace<ui_language_state>();
			for (const auto& event : events.events()) {
				const entt::entity element = event.payload.element;
				if (event.payload.kind != scn::ui_pointer_kind::click || !reg.valid(element)) continue;
				const auto* named = reg.try_get<scn::name_component>(element);
				if (!named) continue;
				if (named->name == "next_count") state.count = (state.count + 1) % k_counts.size();
				else if (named->name == "switch_language") next_language();
			}
			show_count(reg, k_counts[state.count]);
		}

	private:
		void next_language() const
		{
			loc::localization& localization = m_context->localization();
			const auto& languages = localization.languages();
			if (languages.empty()) return;
			auto shown = std::ranges::find(languages, localization.language(), &loc::language_info::code);
			if (shown != languages.end()) ++shown;
			if (shown == languages.end()) shown = languages.begin();
			localization.set_language(shown->code);
		}

		static void show_count(entt::registry& reg, std::int64_t count)
		{
			for (const auto [entity, key] : reg.view<const scn::text_key>().each()) {
				if (key.key != "language.cards") continue;
				const loc::argument wanted{ "count", count };
				if (key.args.values == std::vector<loc::argument>{ wanted }) continue;
				reg.patch<scn::text_key>(entity, [&](scn::text_key& written) { written.args.values = { wanted }; });
			}
		}

		gs::module_context* m_context;
	};
}

void sandbox::register_ui_language_system(ecs::system_factory& factory, gs::module_context& context)
{
	factory.register_system<&ui_language_system::update, ui_language_system>(k_ui_language_system,
		{ .phase = ecs::phase::post_update, .before = { "scn::localize_text", "scn::ui_layout" } }, &context);
}
