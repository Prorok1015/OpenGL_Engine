#pragma once
#include "edt_clip_choice.h"
#include <functional>
#include <string_view>

namespace edt
{
	class editor_context;
	struct editor_services;
	class inspector_panel;
	class scene_document;

	// The "Preview" toggle under a timeline_player_desc component of a level's node in the Inspector (#1539), and under a
	// prefab instance whose root has a player of its own (#1474): it shows the
	// live player's preview and runs timeline.preview as a person's call. A model gets the list of its clips beside it
	// (#2017), under its animation_collection_desc when it has no toggle of its own. `editor_system` only creates it.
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
		// `without_player`: a node whose player is not in the live world shows the toggle too, off and grey.
		void draw(bool without_player);
		// Whether the selected node of the level itself has a component of this type: the toggle is drawn under one of them.
		bool has_component(std::string_view type) const;
		void invoke_preview(const boost::json::object& args);

		ports m_ports;
		clip_choice m_choice;
		int m_section_id = 0;
	};
}
