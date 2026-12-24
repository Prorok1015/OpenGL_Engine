#pragma once
#include "edt_autosave_recovery.h"
#include <functional>
#include <memory>
#include <string>

namespace edt
{
	class data_document;
	class document_manager;
	struct editor_services;
	class level_controller;
	class mesh_document;
	class prefab_document;
	class scene_document;

	// How the editor opens a document of each kind; what a restore then does with it is install_restore_ports'.
	struct restore_openers
	{
		// Loads request.bytes as the level of request.source; `loaded` gets why not, empty: it is the open level now.
		std::function<void(const autosave_recovery::restore_request&, std::function<void(std::string error)> loaded)> load_level;
		// Starts to open the prefab; `prefab_opening` is true until it ended, `prefab` is then the open document or null.
		std::function<void(const res::tag&)> open_prefab;
		std::function<bool(const res::tag&)> prefab_opening;
		std::function<prefab_document*(const res::tag&)> prefab;
		// The open document, or null.
		std::function<mesh_document*(const res::tag&)> open_mesh;
		std::function<data_document*(const res::tag&)> open_data;
		// The shader becomes a document of the manager, or is one already.
		std::function<bool(const res::tag&)> open_shader;
	};

	// The restore ports of `ports` (#1187): each opens the document, takes the autosave into it and raises its disk conflict when
	// it read another file than the autosave was made over (#1823). `ports.register_frame` must be set already: a prefab may
	// open over several frames. `alive` ends a wait whose editor is gone.
	void install_restore_ports(autosave_recovery::ports& ports, scene_document& scene, level_controller& level,
		document_manager& documents, editor_services& services, restore_openers openers, std::weak_ptr<int> alive);
}
