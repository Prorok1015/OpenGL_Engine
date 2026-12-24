#pragma once
#include <cstdint>

namespace ds { class memory_rows; }

namespace edt
{
	class document_history;
	class document_manager;

	struct history_memory
	{
		std::uint64_t edits = 0;
		std::uint64_t mesh_snapshots = 0;
		std::uint64_t mesh_bytes = 0;
	};

	void count_history(const document_history& history, history_memory& to);
	// The undo histories of the open documents (#1816): how many edits, and the bytes of the mesh snapshots, the only edits that
	// are large and know their size.
	void report_history_memory(document_manager& documents, ds::memory_rows& rows);
}
