#pragma once
#include <functional>

namespace edt
{
	class editor_context;
	struct editor_services;
	class inspector_panel;
	class scene_document;

	// The "Preview" toggle under a timeline_player_desc component of a level's node in the Inspector (#1539): it shows the
	// live player's preview and runs timeline.preview as a person's call. `editor_system` only creates it.
	class timeline_preview_component
	{
	public:
		struct ports
		{
			editor_context& context;
			editor_services& services;
			scene_document& state;
			inspector_panel& inspector;
			// The Inspector shows a node of the prefab editor, not the level's selection: no toggle.
			std::function<bool()> inspector_on_prefab = {};
		};

		explicit timeline_preview_component(ports from);
		~timeline_preview_component();
		timeline_preview_component(const timeline_preview_component&) = delete;
		timeline_preview_component& operator=(const timeline_preview_component&) = delete;

	private:
		void draw();

		ports m_ports;
		int m_section_id = 0;
	};
}
