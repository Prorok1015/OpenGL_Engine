#pragma once
#include <entt/fwd.hpp>
#include <functional>

namespace gui
{
	struct theme_semantic_colors;
}

namespace edt
{
	class editor_context;
	struct editor_services;
	class inspector_panel;
	class scene_document;

	// The selected node's particle emitters play in the level in Edit, with "Restart", "Pause" and the count of the living
	// under the component in the Inspector (#2040). Nothing of it is saved. `editor_system` creates it and ticks it.
	class particle_preview_component
	{
	public:
		struct ports
		{
			editor_context& context;
			editor_services& services;
			scene_document& state;
			inspector_panel& inspector;
			// The Inspector shows a node of the prefab editor, not the level's selection.
			std::function<bool()> inspector_on_prefab = {};
		};

		explicit particle_preview_component(ports from);
		~particle_preview_component();
		particle_preview_component(const particle_preview_component&) = delete;
		particle_preview_component& operator=(const particle_preview_component&) = delete;

		void tick();

	private:
		// The selected node in its live world; null registry without one.
		struct live
		{
			entt::registry* registry = nullptr;
			entt::entity entity;
		};
		live selected_node() const;
		void draw(const gui::theme_semantic_colors& colors);

		ports m_ports;
		int m_section_id = 0;
	};
}
