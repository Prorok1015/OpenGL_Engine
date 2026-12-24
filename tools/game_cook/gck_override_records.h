#pragma once
#include <snk/game_cook/gck_report.h>
#include <boost/json/value.hpp>
#include <string>
#include <vector>

namespace res { class resource_system; class tag; }
namespace scn { class ecs_assembler; }

// The override records of one desc as a cook takes them into the pack (EPIC-71 section 6.2).
namespace gck
{
	struct record_note
	{
		std::string json_pointer;
		std::string what;
	};

	struct record_cleanup
	{
		std::vector<removed_override> removed;
		// Stale records only a person can decide about: they go into the pack as they are.
		std::vector<record_note> kept;
		// Records, or a node's list of them, nobody could tell about: they go into the pack as they are too.
		std::vector<record_note> unchecked;
		std::string error;
	};

	bool has_override_records(const boost::json::value& document);

	// Brings the "overrides" of `document`, the text of the prefab, world or level `file`, to the current versions and
	// takes the stale ones out; nothing else of it changes. Loads `file`: a main thread call.
	record_cleanup clean_override_records(res::resource_system& resources, const scn::ecs_assembler& assembler,
		const res::tag& file, boost::json::value& document);
}
