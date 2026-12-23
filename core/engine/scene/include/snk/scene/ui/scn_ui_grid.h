#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/ecs/ecs_system.h>
#include <snk/model_codec/res_tag.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string_view>

// A scrolling grid of many items with a few live elements (UI_SURFACES 8, #1637): the elements that leave the container on
// one side are given the indices that come in on the other.

namespace scn
{
	class ui_grid_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::ui_grid_desc> = attrs(
		f("item_prefab").filter("prefab.desc").write_if_valid()
			.tooltip("The prefab of an element; elements are made in Play only, the grid is empty in Edit"),
		f("item_size").tooltip("Width and height of an element in UI units"),
		f("spacing").tooltip("UI units between columns and between rows"),
		f("count").tooltip("How many items the grid shows"),
		f("columns").tooltip("1: a list; 0: as many as fit the width"));
}

namespace scn
{
	// On the container: a node whose rect the ui_layout knows. Its items scroll vertically; put a ui_clip on the same node to
	// cut them to it. The elements are children of the node, spawned and removed by the system "scn::ui_grid" alone.
	struct ui_grid
	{
		res::tag item_prefab{};
		glm::vec2 item_size{ 100.f };
		glm::vec2 spacing{ 0.f };
		std::int32_t count = 0;
		std::int32_t columns = 1;

		bool operator==(const ui_grid&) const = default;
	};

	// Added by the system to the container. `offset`, in UI units from the top, is the game's or the input's to write and is
	// kept in 0..max; `max` is the system's.
	struct ui_scroll
	{
		float offset = 0.f;
		float max = 0.f;

		bool operator==(const ui_scroll&) const = default;
	};

	// On the root of an element: the item it shows. The system constructs it with the element and updates it when the element
	// takes another item, after its place is set and before the frame is drawn: observe both signals and fill the element
	// from the index. Also signalled, with the same index, when the element was put back by a hot reload. What the game keeps
	// about an item belongs to the index, not to the element; tweens of an element that takes another item are cancelled.
	struct ui_item
	{
		std::int32_t index = 0;

		bool operator==(const ui_item&) const = default;
	};

	class SNK_API ui_grid_desc : public desc::schema_desc<ui_grid_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_grid_desc";
		using base_type = desc::desc_base;
		ui_grid_desc() = default;
		~ui_grid_desc() = default;
		ui_grid_desc(const ui_grid_desc&) = default;
		ui_grid_desc(ui_grid_desc&&) = default;
		ui_grid_desc& operator=(const ui_grid_desc&) = default;
		ui_grid_desc& operator=(ui_grid_desc&&) = default;

		res::tag item_prefab{};
		glm::vec2 item_size{ 100.f };
		glm::vec2 spacing{ 0.f };
		std::int32_t count = 0;
		std::int32_t columns = 1;

		BOOST_DESCRIBE_CLASS(ui_grid_desc, (), (item_prefab, item_size, spacing, count, columns), (), ())
	};

	SNK_API void assemble_ui_grid(entt::registry& reg, entt::entity e, const ui_grid_desc& desc, std::string_view name);

	// The least scroll that shows the item whole (its top, when it is higher than the container). False, and nothing
	// changes, for an index the grid does not have and for a grid that is not laid out.
	SNK_API bool ui_scroll_to(entt::registry& reg, entt::entity grid, std::int32_t index);

	// Registers "scn::ui_grid" (post_update, before "scn::ui_layout", not in Edit): a world with grids lists both. What a
	// grid cannot show as it is written is a row of ui_layout_problems. A changed field of ui_grid brings the elements to what
	// it needs; a container without an area has none. The editor's Play has no hot reload: an edited item_prefab shows there
	// when Play starts again.
	SNK_API void init_ui_grid_system(ecs::system_factory& factory);
}
