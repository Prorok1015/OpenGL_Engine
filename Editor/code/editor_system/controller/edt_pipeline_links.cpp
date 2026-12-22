#include "edt_pipeline_links.h"
#include <format>

namespace json = boost::json;

namespace
{
	bool name_taken(const json::array& links, std::size_t except, std::string_view name)
	{
		for (std::size_t i = 0; i < links.size(); ++i) {
			if (i == except || !links[i].is_object()) continue;
			const json::object& entry = links[i].as_object();
			const json::value* other = entry.if_contains("name");
			if (other && other->is_string() && other->as_string() == name) return true;
			// The names of a repeat group's passes are taken too.
			const json::value* group = entry.contains("repeat") ? entry.if_contains("passes") : nullptr;
			if (group && group->is_array() && name_taken(group->get_array(), group->get_array().size(), name)) return true;
		}
		return false;
	}

	// Null for a repeat group too: the window shows one and changes nothing of it.
	json::object* link_at(json::array& links, std::size_t index)
	{
		const bool link = index < links.size() && links[index].is_object() && !links[index].as_object().contains("repeat");
		return link ? &links[index].as_object() : nullptr;
	}
}

std::string edt::pipeline_links::name_of_pass(std::string_view parent)
{
	const std::size_t slash = parent.find_last_of('/');
	std::string_view name = slash == std::string_view::npos ? parent : parent.substr(slash + 1);
	constexpr std::string_view suffix = ".pass.desc";
	if (name.ends_with(suffix)) name.remove_suffix(suffix.size());
	return std::string(name);
}

std::string edt::pipeline_links::unique_name(const json::array& links, std::string_view base)
{
	const std::string root = base.empty() ? "pass" : std::string(base);
	if (!name_taken(links, links.size(), root)) return root;
	for (int number = 2;; ++number) {
		std::string candidate = std::format("{}_{}", root, number);
		if (!name_taken(links, links.size(), candidate)) return candidate;
	}
}

std::string edt::pipeline_links::name_problem(const json::array& links, std::size_t index, std::string_view name)
{
	if (name.empty()) return "a pass needs a name";
	if (name_taken(links, index, name)) return std::format("'{}' is the name of another pass", name);
	return {};
}

std::string edt::pipeline_links::parent_problem(std::string_view parent)
{
	if (parent.empty()) return "a pass needs a file";
	if (!parent.starts_with("res://")) return "only a res:// file can be the pass of a link";
	return {};
}

bool edt::pipeline_links::add(json::array& links, std::string_view parent, int pass_version)
{
	if (!parent_problem(parent).empty()) return false;
	json::object link;
	link["__type"] = "pass_desc";
	link["__version"] = pass_version;
	link["name"] = unique_name(links, name_of_pass(parent));
	link["__parent"] = parent;
	links.push_back(std::move(link));
	return true;
}

bool edt::pipeline_links::remove(json::array& links, std::size_t index)
{
	if (index >= links.size()) return false;
	links.erase(links.begin() + static_cast<std::ptrdiff_t>(index));
	return true;
}

bool edt::pipeline_links::move(json::array& links, std::size_t index, int delta)
{
	if (index >= links.size() || delta == 0) return false;
	const std::ptrdiff_t target = static_cast<std::ptrdiff_t>(index) + delta;
	if (target < 0 || target >= static_cast<std::ptrdiff_t>(links.size())) return false;
	json::value taken = std::move(links[index]);
	links.erase(links.begin() + static_cast<std::ptrdiff_t>(index));
	links.insert(links.begin() + target, std::move(taken));
	return true;
}

bool edt::pipeline_links::rename(json::array& links, std::size_t index, std::string_view name)
{
	json::object* link = link_at(links, index);
	if (!link || !name_problem(links, index, name).empty()) return false;
	const json::value* current = link->if_contains("name");
	if (current && current->is_string() && current->as_string() == name) return false;
	(*link)["name"] = name;
	return true;
}

bool edt::pipeline_links::set_enabled(json::array& links, std::size_t index, bool value)
{
	json::object* link = link_at(links, index);
	if (!link || enabled(*link) == value) return false;
	if (value) {
		link->erase("enabled");
	} else {
		(*link)["enabled"] = false;
	}
	return true;
}

bool edt::pipeline_links::set_target_is_texture(json::array& links, std::size_t index, std::optional<bool> value)
{
	json::object* link = link_at(links, index);
	if (!link || target_is_texture(*link) == value) return false;
	if (value) {
		json::value& when = (*link)["when"];
		if (!when.is_object()) when = json::object{};
		json::value& view = when.as_object()["view"];
		if (!view.is_object()) view = json::object{};
		view.as_object()["target_is_texture"] = *value;
		return true;
	}
	if (json::value* when = link->if_contains("when"); when && when->is_object()) {
		if (json::value* view = when->as_object().if_contains("view"); view && view->is_object()) {
			view->as_object().erase("target_is_texture");
			if (view->as_object().empty()) when->as_object().erase("view");
		}
		if (when->as_object().empty()) link->erase("when");
	}
	return true;
}

bool edt::pipeline_links::set_parent(json::array& links, std::size_t index, std::string_view parent)
{
	json::object* link = link_at(links, index);
	if (!link || !parent_problem(parent).empty()) return false;
	const json::value* current = link->if_contains("__parent");
	if (current && current->is_string() && current->as_string() == parent) return false;
	(*link)["__parent"] = parent;
	return true;
}

std::optional<bool> edt::pipeline_links::target_is_texture(const json::object& link)
{
	const json::value* when = link.if_contains("when");
	if (!when || !when->is_object()) return std::nullopt;
	const json::value* view = when->as_object().if_contains("view");
	if (!view || !view->is_object()) return std::nullopt;
	const json::value* flag = view->as_object().if_contains("target_is_texture");
	if (!flag || !flag->is_bool()) return std::nullopt;
	return flag->as_bool();
}

bool edt::pipeline_links::enabled(const json::object& link)
{
	const json::value* flag = link.if_contains("enabled");
	return !(flag && flag->is_bool() && !flag->as_bool());
}
