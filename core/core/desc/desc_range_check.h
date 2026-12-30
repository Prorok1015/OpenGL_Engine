#pragma once
#include <boost/json/object.hpp>

namespace desc
{
	struct type_schema;
	class schema_registry;

	// A warning of the load on this thread for each number of `body` outside its field's range. The value is kept.
	void report_values_out_of_range(const type_schema& schema, const boost::json::object& body, const schema_registry& types);
}
