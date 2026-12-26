#pragma once
#include "edt_timeline_edit.h"
#include "edt_timeline_node_preview.h"
#include <snk/scene/scn_timeline_desc.h>
#include <boost/json/value.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace edt
{
	struct editor_services;

	// What "+ Track" offers (#1991, EPIC-83 US-83-E): the fields of a node and of the nodes under it that a timeline
	// binds, by the rule of the bind itself (scn::check_timeline_field), each with the value the live world holds now.
	struct timeline_target_field
	{
		std::string component;
		std::string path;
		std::string label;
		scn::timeline_value_type type = scn::timeline_value_type::float_;
		// What a first key of the track holds.
		boost::json::value value;
		// Why it cannot be added; empty: it can.
		std::string refused;
	};

	struct timeline_target_node
	{
		// Node ids from the root down; empty: the root itself.
		std::vector<std::string> target;
		// The node ids from the world root.
		std::vector<std::uint64_t> path;
		std::string name;
		std::vector<timeline_target_field> fields;
	};

	// The node at `path` of the live world `world` and everything under it; a field `clip` has a track for already is
	// refused. Empty: no such node.
	std::vector<timeline_target_node> timeline_targets(const editor_services& services, const std::string& world,
		const std::vector<std::uint64_t>& path, const scn::timeline_desc& clip);

	// What the window `owner` of the file `clip_file` offers: the nodes, or why there are none.
	struct timeline_offer
	{
		std::vector<timeline_target_node> nodes;
		std::string refused;
	};

	// The nodes under the one the window previews on; without a preview, under the nearest player of the clip at `selected`
	// or above it; with nothing selected, under the node that plays it. Refused in Play and under another preview: a key
	// would take a temporary value.
	timeline_offer timeline_offer_of(const editor_services& services, const timeline_node_preview& preview, std::uint64_t owner,
		const res::tag& clip_file, const std::optional<timeline_node_preview::target>& selected, const scn::timeline_desc& clip);

	// Whether the Inspector's type `shown` (a desc type, or a module's component) is the catalog's `component`.
	bool is_component_shown_as(std::string_view component, std::string_view shown);
}
