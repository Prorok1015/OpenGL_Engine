#include "edt_link_follower.h"
#include <algorithm>
#include <utility>

void edt::link_follower::follow(document_id link, reread callback)
{
	forget(link);
	const document_id parent = m_documents.link_parent(link);
	const document* parent_document = parent != 0 ? m_documents.find(parent) : nullptr;
	if (!parent_document || !m_documents.find(link)) {
		return;
	}
	m_entries.push_back({ link, parent, parent_document->generation(), std::move(callback) });
}

bool edt::link_follower::following(document_id link) const
{
	return std::ranges::any_of(m_entries, [link](const entry& item) { return item.link == link; });
}

void edt::link_follower::forget(document_id link)
{
	std::erase_if(m_entries, [link](const entry& item) { return item.link == link; });
}

std::size_t edt::link_follower::tick()
{
	std::erase_if(m_entries, [this](const entry& item) { return !m_documents.find(item.link) || !m_documents.find(item.parent); });
	std::vector<document_id> due;
	for (auto& item : m_entries) {
		const std::uint64_t now = m_documents.find(item.parent)->generation();
		if (now != item.seen) {
			item.seen = now;
			due.push_back(item.link);
		}
	}
	// A callback may close documents or follow other links: each is looked up again by its id.
	std::size_t told = 0;
	for (const document_id link : due) {
		const auto found = std::ranges::find(m_entries, link, &entry::link);
		if (found == m_entries.end() || !found->callback || !m_documents.find(link)) {
			continue;
		}
		const reread callback = found->callback;
		callback(link);
		++told;
	}
	return told;
}
