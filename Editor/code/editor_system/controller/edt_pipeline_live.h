#pragma once
#include <snk/editor/edt_document.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace desc { class desc_system; }

namespace edt
{
	class data_document;

	// What a copy of `document` holds: the file its Save would write, without the file's ID. nullopt while it cannot be saved.
	std::optional<std::vector<std::byte>> live_pipeline_bytes(const data_document& document, desc::desc_system& descs);

	// The unsaved edits of the open pipeline documents, as the views draw them (EPIC-85 section 5, #1628): each edited one has a
	// memory:// copy that the renderer draws instead of the file, from the first edit until the document closes. A copy is written
	// once a frame at most, and the next one only after the renderer built the last. Main thread.
	class pipeline_live_publisher
	{
	public:
		struct ports
		{
			std::function<bool(const res::tag& copy, const std::vector<std::byte>& bytes)> write;
			std::function<void(const res::tag& copy)> erase;
			std::function<void(const res::tag& file, const res::tag& copy)> set_live;
			std::function<void(const res::tag& file)> clear_live;
			std::function<bool(const res::tag& file)> building;
		};

		explicit pipeline_live_publisher(ports to) : m_ports(std::move(to)) {}
		~pipeline_live_publisher() { clear(); }
		pipeline_live_publisher(const pipeline_live_publisher&) = delete;
		pipeline_live_publisher& operator=(const pipeline_live_publisher&) = delete;

		// Once a frame for each open pipeline document. `bytes` is asked only when a copy is to be written; nullopt (the value
		// cannot be written as a file) leaves the last copy.
		void follow(document_id id, const res::tag& file, std::uint64_t generation, bool dirty,
			const std::function<std::optional<std::vector<std::byte>>()>& bytes);
		// The document closed: its copy goes, and the views draw the file.
		void forget(document_id id);
		void clear();
		// The files that have a copy now.
		void for_each_file(const std::function<void(const res::tag& file)>& visit) const;

	private:
		struct shadow
		{
			res::tag file;
			res::tag copy;
			std::uint64_t generation = 0;
			bool live = false;
		};

		void drop(shadow& document);

		ports m_ports;
		std::map<document_id, shadow> m_documents;
		std::uint64_t m_copies = 0;
	};
}
