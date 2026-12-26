#pragma once
#include "pmg_desc_finder.h"
#include <snk/project_migration/pmg_anim_compose.h>
#include <snk/project_migration/pmg_scan.h>
#include <boost/json.hpp>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// What engine.anim_clips does with the controllers (#1474): works out what every model plays in the files as they are, changes
// the files in memory, works it out again and puts right what differs. Writes nothing.
namespace prj::migration::anim
{
	struct players_plan
	{
		// The file with players instead of controllers; null: nothing to change.
		std::shared_ptr<const boost::json::value> changed;
		// A file it depends on is changed by a type step first: what comes of it is known only then.
		bool later = false;
		// For the report: what was done that is not plain, and what stays.
		std::vector<std::string> notes;
		std::vector<std::string> left;
	};

	struct planner_source
	{
		// The JSON of a project file whose clips have moved to their files. Throws when it cannot be read.
		std::function<boost::json::value(const std::string& path)> read;
		// Whether the step may change this file of the project.
		std::function<bool(const std::string& path)> migrates;
		// The type steps ran, so a file of an older format stays one.
		bool types_done = false;
		// What the scan found, before any step.
		const scan_result& scan;
		// True ends the work with anim::stopped. May be empty.
		std::function<bool()> stop;
	};

	class player_planner
	{
	public:
		player_planner(const desc_finder& finder, planner_source source);

		const players_plan& plan(const std::string& path);

	private:
		struct entry
		{
			prefab_file before;
			prefab_file after;
			std::shared_ptr<const boost::json::value> read;
			std::shared_ptr<boost::json::value> edited;
			std::string path;
			bool migrates = false;
			enum class state { fresh, busy, done } at = state::fresh;
			// It or a file it is made from names a controller.
			bool of_controllers = false;
			// Every model of it plays what it did, so a plain instance of it does too.
			bool same = false;
			players_plan plan;
		};
		struct unit_of_file;

		entry& open(const boost::json::value& reference);
		entry& open_tag(const res::tag& tag);
		std::string name_of(const std::string& path) const;
		void work_out(entry& file);
		void work_out(entry& file, unit_of_file& unit);
		bool is_same(const std::string& name) const;
		limits limits_of() const;

		const desc_finder& m_finder;
		planner_source m_source;
		std::map<std::string, std::unique_ptr<entry>> m_files;
		std::map<std::string, entry*> m_by_reference;
		composer m_before;
		composer m_after;
	};
}
