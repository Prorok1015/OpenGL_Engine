#pragma once
#include <snk/editor/edt_document_manager.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace edt
{
	// An open `instance` link follows the generation of the document it was opened from (EPIC-82 14): an edit of the parent
	// by any route (`component.set`, `desc.*`, the Inspector) moves `generation()`, and the link reads what it inherits again.
	// No ImGui; `tick()` is called once a frame.
	class link_follower
	{
	public:
		using reread = std::function<void(document_id link)>;

		explicit link_follower(document_manager& documents) : m_documents(documents) {}

		// Starts following `link`, taking the parent's generation as the one it has seen. Nothing for a document that is not
		// the link of an open parent.
		void follow(document_id link, reread callback);
		void forget(document_id link);
		bool following(document_id link) const;

		// The links whose parent moved on since they last looked are told once each; a link that closed is dropped. The
		// number of links told.
		std::size_t tick();

		std::size_t size() const { return m_entries.size(); }

	private:
		struct entry
		{
			document_id link = 0;
			document_id parent = 0;
			std::uint64_t seen = 0;
			reread callback;
		};

		document_manager& m_documents;
		std::vector<entry> m_entries;
	};
}
