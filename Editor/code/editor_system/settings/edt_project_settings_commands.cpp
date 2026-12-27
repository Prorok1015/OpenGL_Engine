#include "edt_project_settings_commands.h"

#include <snk/command/cmd_types.h>
#include <snk/editor/edt_action_registry.h>

#include <boost/json.hpp>

namespace json = boost::json;

namespace
{
	using namespace edt::project_settings;

	const char* name_of(lighting choice)
	{
		switch (choice) {
		case lighting::classic: return "classic";
		case lighting::linear: return "linear";
		case lighting::custom: return "custom";
		}
		return "";
	}

	json::object report(const state& of)
	{
		return { { "lighting", name_of(of.choice) }, { "pipeline", of.pipeline }, { "missing", of.missing },
			{ "linear_available", of.linear_available }, { "set_at_launch", of.forced } };
	}
}

std::vector<edt::registration> edt::register_project_settings_commands(action_registry& actions, project_settings::ports ports)
{
	std::vector<registration> out;
	const auto add = [&](cmd::command_desc desc) {
		registration added = actions.commands().add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};
	const json::value result_schema = json::parse(R"({"type":"object","properties":{"lighting":{"type":"string"},
		"pipeline":{"type":"string"},"missing":{"type":"boolean"},"linear_available":{"type":"boolean"},
		"set_at_launch":{"type":"boolean"}},"required":["lighting","pipeline","missing","linear_available","set_at_launch"],
		"additionalProperties":false})");

	cmd::command_desc get;
	get.id = "project.settings.get";
	get.summary = "The settings of the open project: lighting (classic, linear or custom) and the pipeline the manifest names";
	get.category = cmd::agent_category::read;
	get.args_schema = cmd::no_args_schema();
	get.result_schema = result_schema;
	get.mutates = false;
	get.invoke = [ports](const cmd::call&) {
		model current(ports);
		current.reload();
		if (!current.view().error.empty()) return cmd::result::failure(cmd::codes::failed, current.view().error);
		return cmd::result::success(report(current.view()));
	};
	add(std::move(get));

	cmd::command_desc set;
	set.id = "project.settings.set";
	set.summary = "Set the project's lighting in project.snkproj and draw with it at once. lighting: classic, linear (only when "
		"project.settings.get says linear_available) or custom with pipeline, a res:// .pipeline.desc";
	set.category = cmd::agent_category::scene_edit;
	set.args_schema = json::parse(R"({"type":"object","properties":{"lighting":{"type":"string","enum":["classic","linear","custom"]},
		"pipeline":{"type":"string"}},"required":["lighting"],"additionalProperties":false})");
	set.result_schema = result_schema;
	set.mutates = true;
	set.invoke = [ports](const cmd::call& call) {
		const json::string_view wanted = call.args.as_object().at("lighting").as_string();
		const lighting choice = wanted == "linear" ? lighting::linear : wanted == "custom" ? lighting::custom : lighting::classic;
		std::string pipeline;
		if (const json::value* named = call.args.as_object().if_contains("pipeline")) {
			pipeline = std::string(std::string_view(named->as_string()));
		}
		model current(ports);
		current.reload();
		if (std::string why = current.choose(choice, pipeline); !why.empty()) {
			return cmd::result::failure(cmd::codes::failed, std::move(why));
		}
		return cmd::result::success(report(current.view()));
	};
	add(std::move(set));
	return out;
}
