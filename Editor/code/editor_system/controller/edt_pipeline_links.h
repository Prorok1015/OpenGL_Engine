#pragma once
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace edt::pipeline_links
{
	// The edits of the `passes` array of a pipeline document, without ImGui (#1628). A link is a node `{__type: "pass_desc", __version, name,
	// __parent?, enabled?, when?, <overrides>}` (EPIC-85 section 3.2). Each function returns true when it changed the array; the caller makes
	// the change one edit of its document, so one undo record.

	// `base` with a number after it when a link has the name already.
	std::string unique_name(const boost::json::array& links, std::string_view base);

	// Why `name` cannot be the name of the link at `index` (empty, or taken by another link); empty: it can.
	std::string name_problem(const boost::json::array& links, std::size_t index, std::string_view name);

	// Why `parent` cannot be the pass of a link: a file of the project is named by its res:// tag, as every file a desc refers to is.
	// Empty: it can.
	std::string parent_problem(std::string_view parent);

	// A link to the pass `parent` (see parent_problem), named after its file and put at the end.
	bool add(boost::json::array& links, std::string_view parent, int pass_version);
	bool remove(boost::json::array& links, std::size_t index);
	// `delta` places down (positive) or up; false at an end.
	bool move(boost::json::array& links, std::size_t index, int delta);
	bool rename(boost::json::array& links, std::size_t index, std::string_view name);
	// `enabled` is written only when it is false (true is the default).
	bool set_enabled(boost::json::array& links, std::size_t index, bool enabled);
	// `when.view.<flag>`, a name of rnd::k_view_conditions: none takes the condition out (and the empty `when` with it).
	bool set_view_flag(boost::json::array& links, std::size_t index, std::string_view flag, std::optional<bool> value);
	// False for a parent parent_problem refuses.
	bool set_parent(boost::json::array& links, std::size_t index, std::string_view parent);

	std::optional<bool> view_flag(const boost::json::object& link, std::string_view flag);
	bool enabled(const boost::json::object& link);
	// The file name of a pass tag without its `.pass.desc`: "opaque_screen" of "engine://passes/opaque_screen.pass.desc".
	std::string name_of_pass(std::string_view parent);
}
