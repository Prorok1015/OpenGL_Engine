#include "edt_history_memory.h"
#include "edt_data_document.h"
#include "edt_document_history.h"
#include "edt_mesh_document.h"
#include "edt_mesh_history.h"
#include "edt_prefab_document.h"
#include "edt_scene_document.h"
#include <snk/common/eng_memory_report.h>
#include <snk/editor/edt_document_manager.h>
#include <optional>

void edt::count_history(const document_history& history, history_memory& to)
{
	for (const history_record& record : history.records()) {
		for (const auto& change : record.changes) {
			if (const auto* snapshot = dynamic_cast<const mesh_snapshot_change*>(change.get())) {
				++to.mesh_snapshots;
				to.mesh_bytes += snapshot->bytes();
			} else {
				++to.edits;
			}
		}
	}
}

void edt::report_history_memory(document_manager& documents, ds::memory_rows& rows)
{
	history_memory total;
	documents.for_each([&total](document& open) {
		if (const auto* scene = dynamic_cast<const scene_document*>(&open)) {
			count_history(scene->history(), total);
		} else if (const auto* prefab = dynamic_cast<const prefab_document*>(&open)) {
			count_history(prefab->history(), total);
		} else if (const auto* mesh = dynamic_cast<const mesh_document*>(&open)) {
			count_history(mesh->history(), total);
		} else if (const auto* data = dynamic_cast<const data_document*>(&open)) {
			count_history(data->history(), total);
		}
	});
	rows.cpu("edits to undo", std::nullopt, total.edits);
	rows.cpu("mesh snapshots to undo", total.mesh_bytes, total.mesh_snapshots);
}
