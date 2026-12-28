#include "rnd_number_setting.h"
#include <snk/config/cfg_variables.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_render_system.h>

#include <boost/json/object.hpp>

#include <charconv>
#include <string_view>
#include <system_error>

namespace json = boost::json;

namespace
{
	// Text, so that "not set" is no number; the manifest's value is beside it, as the default pipeline's is.
	class project_number final : public cfg::variable<std::string>
	{
	public:
		explicit project_number(std::string_view name) : variable(name, std::string{}) {}

		std::optional<float> of_project;
	};

	// At file scope: a value for a variable that is not there yet when the files and --set are read is dropped.
	project_number g_bloom{ "render/bloom" };

	struct raw_number
	{
		std::optional<float> value;
		rnd::setting_problem problem = rnd::setting_problem::none;
	};

	raw_number read_variable(const std::string& key)
	{
		const cfg::variable_base* variable = cfg::find_variable(key);
		if (!variable) {
			return { {}, rnd::setting_problem::no_variable };
		}
		if (const auto* real = dynamic_cast<const cfg::variable<float>*>(variable)) {
			return { real->value() };
		}
		if (const auto* integer = dynamic_cast<const cfg::variable<int>*>(variable)) {
			return { static_cast<float>(integer->value()) };
		}
		const auto* text = dynamic_cast<const cfg::variable<std::string>*>(variable);
		if (!text) {
			return { {}, rnd::setting_problem::no_number };
		}
		if (text->value().empty()) {
			const auto* project = dynamic_cast<const project_number*>(variable);
			return { project ? project->of_project : std::nullopt };
		}
		// Not cfg::parse_float: that one allocates, and throws and catches for a text that is no number, and this runs every frame.
		float number = 0.f;
		const char* const end = text->value().data() + text->value().size();
		const auto [stopped, error] = std::from_chars(text->value().data(), end, number);
		if (error != std::errc{} || stopped != end) {
			return { {}, rnd::setting_problem::no_number };
		}
		return { number };
	}
}

void rnd::set_project_bloom(std::optional<float> strength)
{
	g_bloom.of_project = strength;
}

rnd::setting_reading rnd::read_number_setting(const pipeline_setting_desc& declared)
{
	const raw_number read = read_variable(declared.key);
	if (!read.value) {
		return { declared.default_value, read.problem };
	}
	if (!(*read.value >= declared.min && *read.value <= declared.max)) {
		return { declared.default_value, setting_problem::out_of_range };
	}
	return { *read.value };
}

bool rnd::switches_passes(const number_condition& condition)
{
	const setting_reading now = read_number_setting(condition.declared);
	return now.problem != condition.read.problem || (now.value == 0.f) != (condition.read.value == 0.f);
}

json::value rnd::bound_setting(const std::string& name, const pipeline_setting_desc& declared)
{
	return json::object{ { "setting", name }, { "key", declared.key }, { "default", declared.default_value },
		{ "min", declared.min }, { "max", declared.max } };
}

std::optional<rnd::pipeline_setting_desc> rnd::setting_of(const json::value& param)
{
	const json::object* bound = param.if_object();
	if (!bound || !bound->contains("key")) {
		return std::nullopt;
	}
	const auto number = [bound](std::string_view name) { return static_cast<float>(bound->at(name).to_number<double>()); };
	return pipeline_setting_desc{ std::string{ std::string_view{ bound->at("key").as_string() } }, number("default"), number("min"), number("max") };
}
