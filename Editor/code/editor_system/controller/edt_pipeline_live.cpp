#include "edt_pipeline_live.h"
#include "edt_data_document.h"
#include <snk/desc/desc_system.h>
#include <format>

std::optional<std::vector<std::byte>> edt::live_pipeline_bytes(const data_document& document, desc::desc_system& descs)
{
	data_document::save_form form = document.save_bytes();
	if (!form.error.empty() || !form.content.is_object()) {
		return std::nullopt;
	}
	form.content.as_object().erase("__guid");
	return descs.serialize_to_bytes(form.content);
}

void edt::pipeline_live_publisher::follow(document_id id, const res::tag& file, std::uint64_t generation, bool dirty,
	const std::function<std::optional<std::vector<std::byte>>()>& bytes)
{
	auto found = m_documents.find(id);
	if (found == m_documents.end()) {
		// A document that was only opened costs no copy and no build.
		if (!dirty) {
			return;
		}
		found = m_documents.emplace(id, shadow{ .file = file,
			.copy = res::tag{ std::format("memory://editor/pipeline/{}.pipeline.desc", ++m_copies) } }).first;
	}
	shadow& document = found->second;
	// A Save as moved the document to another file.
	if (document.file != file) {
		drop(document);
		document.file = file;
	}
	if (document.generation == generation || (document.live && m_ports.building(document.file))) {
		return;
	}
	document.generation = generation;
	const std::optional<std::vector<std::byte>> content = bytes();
	if (!content || !m_ports.write(document.copy, *content)) {
		return;
	}
	if (!document.live) {
		document.live = true;
		m_ports.set_live(document.file, document.copy);
	}
}

void edt::pipeline_live_publisher::drop(shadow& document)
{
	if (document.live) {
		m_ports.clear_live(document.file);
		m_ports.erase(document.copy);
		document.live = false;
	}
	document.generation = 0;
}

void edt::pipeline_live_publisher::forget(document_id id)
{
	if (const auto found = m_documents.find(id); found != m_documents.end()) {
		drop(found->second);
		m_documents.erase(found);
	}
}

void edt::pipeline_live_publisher::clear()
{
	for (auto& [id, document] : m_documents) {
		drop(document);
	}
	m_documents.clear();
}

void edt::pipeline_live_publisher::for_each_file(const std::function<void(const res::tag& file)>& visit) const
{
	for (const auto& [id, document] : m_documents) {
		if (document.live) {
			visit(document.file);
		}
	}
}
