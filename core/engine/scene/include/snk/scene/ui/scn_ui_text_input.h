#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/ecs/ecs_system.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace ds { class app_data_storage; }

// A line of text the player edits (#2249). The node takes the focus by a ui_capture with `focusable` (with `draggable` the
// mouse selects by dragging); while it has it, the
// typed text of the world goes into `value` and the game's actions are silent. Its children show it: "text" (a text),
// "caret" and "selection" (ui_image nodes with a ui_anchor), each optional.

namespace scn
{
	class ui_text_input_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::ui_text_input_desc> = attrs(
		f("value").tooltip("The text of the field, UTF-8"),
		f("max_length").tooltip("The most characters the field takes; 0: no limit"));
}

namespace scn
{
	struct ui_text_input
	{
		// UTF-8. The game reads it, and writes it with reg.patch.
		std::string value;
		// In characters (code points), not bytes; 0: no limit.
		std::uint32_t max_length = 0;
		std::array<std::uint64_t, 2> reserved{};

		bool operator==(const ui_text_input&) const = default;
	};

	// Where the caret is and where the selection began, as byte offsets into ui_text_input::value at character boundaries;
	// equal: nothing is selected. Added and kept by "scn::ui_text_input".
	struct ui_text_edit
	{
		std::uint32_t cursor = 0;
		std::uint32_t anchor = 0;
		// How far a line longer than the field is shifted left, in UI units, so the caret stays in sight.
		float scroll = 0.f;
		std::array<std::uint64_t, 2> reserved{};

		bool operator==(const ui_text_edit&) const = default;
	};

	enum class ui_text_kind : std::uint8_t { changed, submitted, cancelled, focus_gained, focus_lost };

	// On the bus of the field's world, from "scn::ui_text_input". `submitted`: Enter; `cancelled`: Escape, which also ends the
	// focus; a change the game makes is no `changed`.
	struct ui_text_event
	{
		entt::entity element = entt::null;
		ui_text_kind kind = ui_text_kind::changed;
		std::array<std::uint64_t, 2> reserved{};
	};

	class SNK_API ui_text_input_desc : public desc::schema_desc<ui_text_input_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_text_input_desc";
		using base_type = desc::desc_base;
		ui_text_input_desc() = default;
		~ui_text_input_desc() = default;
		ui_text_input_desc(const ui_text_input_desc&) = default;
		ui_text_input_desc(ui_text_input_desc&&) = default;
		ui_text_input_desc& operator=(const ui_text_input_desc&) = default;
		ui_text_input_desc& operator=(ui_text_input_desc&&) = default;

		std::string value;
		std::uint32_t max_length = 0;

		BOOST_DESCRIBE_CLASS(ui_text_input_desc, (), (value, max_length), (), ())
	};

	// Whether a text field of the world has the focus: what is typed is its, and the game gets no keys.
	SNK_API bool ui_edits_text(const entt::registry& reg);

	SNK_API void assemble_ui_text_input(entt::registry& reg, entt::entity e, const ui_text_input_desc& desc, std::string_view name);
	SNK_API std::string ui_text_event_json(const ui_text_event& event);

	// Registers "scn::ui_text_input" (post_update, after "scn::ui_grid", before "scn::ui_layout"). `services` measures the
	// text for the caret. A field in a grid element stays on the element: when the element takes another item, the game
	// writes that item's value.
	SNK_API void init_ui_text_input_system(ecs::system_factory& factory, ds::app_data_storage& services);
}
