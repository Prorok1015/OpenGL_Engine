#pragma once
#include <boost/json.hpp>
#include <algorithm>

namespace desc
{
	// The answer of boost::json's == without its copies: object::equal of Boost (1.84 to 1.88) deep-copies every member
	// it compares (`for(auto e : *this)`), so comparing two large objects copies one of them.
	inline bool same_json(const boost::json::value& a, const boost::json::value& b);

	inline bool same_json(const boost::json::object& a, const boost::json::object& b)
	{
		return a.size() == b.size() && std::ranges::all_of(a, [&b](const boost::json::key_value_pair& member) {
			const boost::json::value* other = b.if_contains(member.key());
			return other && same_json(member.value(), *other);
		});
	}

	inline bool same_json(const boost::json::value& a, const boost::json::value& b)
	{
		if (const boost::json::object* object = a.if_object()) {
			return b.is_object() && same_json(*object, b.get_object());
		}
		if (const boost::json::array* array = a.if_array()) {
			return b.is_array() && std::ranges::equal(*array, b.get_array(),
				[](const boost::json::value& left, const boost::json::value& right) { return same_json(left, right); });
		}
		return a == b;
	}
}
