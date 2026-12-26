#include "edt_preview_language.h"
#include "../core/edt_settings.h"

#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/scene/scn_localization.h>

#include <boost/json.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace json = boost::json;

namespace
{
	CFG_VAR_DEF_STRING(cfg_preview_language, "editor/preview_language", "");

	constexpr std::string_view k_setting = "preview_language";
}

edt::preview_language::preview_language(ports from)
	: m_ports(std::move(from))
	, m_chosen(*cfg_preview_language)
{
	if (m_chosen.empty() && m_ports.persisted) {
		m_chosen = read_setting(m_ports.resources, k_setting).value_or(std::string{});
		if (m_chosen.size() > loc::k_max_language_code) m_chosen.clear();
	}
	apply();
}

void edt::preview_language::apply()
{
	if (loc::localization* localization = service()) localization->set_preview(m_chosen);
}

std::string edt::preview_language::show(std::string_view code)
{
	loc::localization* localization = service();
	if (!localization || localization->languages().empty()) return "the project has no languages (res://locale/localization.desc)";
	if (!code.empty() && code != loc::k_pseudo_language
		&& std::ranges::find(localization->languages(), code, &loc::language_info::code) == localization->languages().end()) {
		return std::format("'{}' is not a language of the project nor '{}'", code, loc::k_pseudo_language);
	}
	m_chosen = code;
	apply();
	return {};
}

std::string edt::preview_language::choose(std::string_view code)
{
	if (std::string problem = show(code); !problem.empty()) return problem;
	if (m_ports.persisted && !write_setting(m_ports.resources, k_setting, m_chosen)) {
		egLOG_WARN("editor/settings", "edt://settings/{} could not be written: the choice lasts until the editor closes", k_setting);
	}
	return {};
}

void edt::preview_language::on_play_stopped()
{
	if (loc::localization* localization = service()) localization->resume_preview();
}

edt::registration edt::register_preview_language_command(action_registry& actions, preview_language& preview)
{
	cmd::command_desc choose;
	choose.id = "viewport.preview_language";
	choose.summary = "The language the editor shows the project in: a code of its manifest, \"qps\" (the pseudo-locale: accented and "
		"35 % longer base strings) or \"\" for the project's setting. language: the one to show until the editor closes, default "
		"nothing changes. Nothing is written: the choice the person keeps is the one of the Viewport toolbar";
	choose.category = cmd::agent_category::read;
	choose.args_schema = json::parse(R"({"type":"object","properties":{"language":{"type":"string","maxLength":15}},"additionalProperties":false})");
	choose.result_schema = json::parse(R"({"type":"object","properties":{"chosen":{"type":"string"},"shown":{"type":"string"},
		"languages":{"type":"array","items":{"type":"string"}}},"required":["chosen","shown","languages"],"additionalProperties":false})");
	choose.mutates = false;
	choose.invoke = [&preview](const cmd::call& call) {
		if (const json::value* given = call.args.as_object().if_contains("language")) {
			const json::string& code = given->as_string();
			if (std::string problem = preview.show({ code.data(), code.size() }); !problem.empty()) {
				return cmd::result::failure(cmd::codes::invalid_args, std::move(problem));
			}
		}
		const loc::localization* localization = preview.service();
		json::array languages;
		if (localization) {
			for (const loc::language_info& info : localization->languages()) languages.emplace_back(info.code);
		}
		return cmd::result::success(json::object{ { "chosen", preview.chosen() },
			{ "shown", localization ? localization->language() : std::string{} }, { "languages", std::move(languages) } });
	};
	return actions.commands().add(std::move(choose));
}
