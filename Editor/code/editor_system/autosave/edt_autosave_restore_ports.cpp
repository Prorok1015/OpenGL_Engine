#include "edt_autosave_restore_ports.h"
#include "edt_autosave_restore.h"
#include "edt_data_document.h"
#include "edt_level_controller.h"
#include "edt_mesh_document.h"
#include "edt_prefab_document.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_services.h>
#include <format>
#include <utility>

namespace
{
	using request = edt::autosave_recovery::restore_request;
	using outcome = edt::autosave_recovery::restore_outcome;
	using done_fn = std::function<void(outcome)>;

	outcome outcome_of(std::string error, const edt::document& document)
	{
		if (!error.empty()) return { std::move(error), {}, 0 };
		return { {}, document.id(), document.generation() };
	}
}

void edt::install_restore_ports(autosave_recovery::ports& ports, scene_document& scene, level_controller& level,
	document_manager& documents, editor_services& services, restore_openers openers, std::weak_ptr<int> alive)
{
	const auto open = std::make_shared<const restore_openers>(std::move(openers));

	ports.restore_scene = [open, &scene, &level](const request& asked, done_fn done) {
		open->load_level(asked, [asked, done, &scene, &level](std::string error) {
			if (!error.empty()) {
				done({ std::move(error), {}, 0 });
				return;
			}
			scene.commit("Recovered autosave", commit_mode::state_only);
			if (read_another_file(level.disk_version(), asked.source_version)) level.raise_conflict();
			done(outcome_of({}, scene));
		});
	};

	ports.restore_prefab = [open, &services, alive, frame = ports.register_frame](const request& asked, done_fn done) {
		open->open_prefab(asked.source);
		auto settle = [open, &services, alive, asked, done]() {
			if (!alive.lock()) return false;
			if (open->prefab_opening(asked.source)) return true;
			prefab_document* prefab = open->prefab(asked.source);
			if (!prefab) {
				done({ "the prefab did not open", {}, 0 });
				return false;
			}
			const res::tag copy{ std::format("memory://editor/recovery/{}/{}", asked.serial, asked.working_name) };
			done(outcome_of(restore_prefab_bytes(*services.writable_resources(), *services.resources(), *prefab, copy,
				*asked.bytes, asked.source_version), *prefab));
			return false;
		};
		if (settle()) frame(std::format("edt/autosave_recovery/prefab/{}", asked.serial), std::move(settle));
	};

	ports.restore_mesh = [open](const request& asked, done_fn done) {
		mesh_document* mesh = open->open_mesh(asked.source);
		if (!mesh) {
			done({ "the mesh did not open", {}, 0 });
			return;
		}
		done(outcome_of(restore_mesh_bytes(*mesh, *asked.bytes, asked.source_version), *mesh));
	};

	ports.restore_data = [open](const request& asked, done_fn done) {
		data_document* data = open->open_data(asked.source);
		if (!data) {
			done({ "it did not open as a data document", {}, 0 });
			return;
		}
		done(outcome_of(restore_data_bytes(*data, *asked.bytes, asked.source_version), *data));
	};

	ports.restore_shader_source = [open, &documents](const request& asked, done_fn done) {
		shader_restore_result restored = restore_shader_source(documents, open->open_shader, asked.source, *asked.bytes,
			asked.source_version);
		done({ std::move(restored.error), restored.document, restored.generation });
	};
}
