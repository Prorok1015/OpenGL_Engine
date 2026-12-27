#pragma once
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Prefabs that add each other through override records, found by random search and cut down (#2021): expanded without a limit on
// the instances along one path they never end. "i":"C" stands for an instance of the file C; L is the level.
namespace test_util
{

struct endless_prefabs
{
	std::string_view name;
	std::map<std::string, std::string> files;
};

inline const std::vector<endless_prefabs>& prefabs_without_end()
{
	static const std::vector<endless_prefabs> all{
		{ "m1", {
			{ "A", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000013","overrides":[{"target":["0000000000000012"],"op":"add_node","value":{"__id":"0000000000000013","children":[{"__id":"0000000000000012","components":{"i":"C"}}]}}]}]})" },
			{ "C", R"({"__id":"0000000000000001","components":{"i":"A"}})" },
			{ "L", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000012","children":[{"__id":"0000000000000010","components":{"i":"A"},"overrides":[{"target":["0000000000000013"],"op":"add_node","value":{"__id":"0000000000000012","components":{"i":"C"}}}]}]}]})" },
		} },
		{ "m2", {
			{ "B", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000010","components":{"i":"C"}}]})" },
			{ "C", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000011","overrides":[{"target":["0000000000000010"],"op":"add_node","value":{"__id":"0000000000000013","components":{"i":"B"},"overrides":[{"target":["0000000000000010","0000000000000011"],"op":"add_node","value":{"__id":"0000000000000010"}}]}}]}]})" },
			{ "E", R"({"__id":"0000000000000001","overrides":[{"target":[],"op":"add_node","value":{"__id":"0000000000000011","children":[{"__id":"0000000000000011","children":[{"__id":"0000000000000010"}]}]}}],"children":[{"__id":"0000000000000011","components":{"i":"C"}}]})" },
			{ "L", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000012","components":{"i":"E"}}]})" },
		} },
		{ "cut_min", {
			{ "A", R"({"__id":"0000000000000001","components":{"i":"B"},"children":[{"__id":"0000000000000011"}]})" },
			{ "B", R"({"__id":"0000000000000001","overrides":[{"target":[],"op":"add_node","value":{"__id":"0000000000000013","overrides":[{"target":["0000000000000010","0000000000000011"],"op":"add_node","value":{"__id":"0000000000000011","components":{"i":"B"},"overrides":[{"target":["0000000000000013"],"op":"add_node","value":{"__id":"0000000000000010","components":{"i":"E"}}}]}}]}}]})" },
			{ "C", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000013","components":{"i":"A"},"overrides":[{"target":["0000000000000013"],"op":"add_node","value":{"__id":"0000000000000010","components":{"i":"A"}}}]}]})" },
			{ "E", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000011"}]})" },
			{ "L", R"({"__id":"0000000000000001","children":[{"__id":"0000000000000012","components":{"i":"C"}}]})" },
		} },
	};
	return all;
}

// The files as prefab descs under `folder` ("memory://t/").
inline std::map<std::string, std::string> as_prefab_files(const endless_prefabs& one, std::string_view folder)
{
	std::map<std::string, std::string> out;
	for (const auto& [file, node] : one.files) {
		std::string text = R"({"__type":"prefab_desc","__version":5,)" + node.substr(1);
		constexpr std::string_view reference = R"("i":")";
		for (std::size_t at = text.find(reference); at != std::string::npos; at = text.find(reference, at + reference.size())) {
			text.insert(at + reference.size() + 1, ".prefab.desc");
			text.insert(at + reference.size(), folder);
		}
		out.emplace(std::string(folder) + file + ".prefab.desc", std::move(text));
	}
	return out;
}

}
