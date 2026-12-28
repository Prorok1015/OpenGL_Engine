#pragma once
#include <snk/render/rnd_pipeline_desc.h>

#include <boost/json/value.hpp>

#include <optional>
#include <string>

namespace rnd
{
	// A param {"setting": name} with its declaration put into it, so that the pass reads the number by itself; compile_pipeline
	// makes it, no file has it.
	boost::json::value bound_setting(const std::string& name, const pipeline_setting_desc& declared);
	// The declaration of a bound param; nullopt for any other one.
	std::optional<pipeline_setting_desc> setting_of(const boost::json::value& param);
}
