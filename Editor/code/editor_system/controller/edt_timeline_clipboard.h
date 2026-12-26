#pragma once
#include <snk/scene/scn_timeline_desc.h>
#include <boost/json/value.hpp>
#include <string>
#include <vector>

namespace edt
{
	// Keys copied in a timeline window (#1992), for a paste into any clip: plain values, nothing of a document.
	struct timeline_clipboard
	{
		struct key
		{
			std::vector<std::string> target;
			std::string component;
			std::string path;
			scn::timeline_value_type type = scn::timeline_value_type::float_;
			// Seconds after the earliest copied key.
			float offset = 0.0f;
			boost::json::value value;
			// Of the segment from this key; null for a track's last key.
			boost::json::value interp;
		};

		std::vector<key> keys;
	};
}
