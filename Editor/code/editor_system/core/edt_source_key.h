#pragma once
#include <snk/model_codec/res_tag.h>
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace edt
{
	// What makes two tags name one file for the open documents (document_manager::find_by_source): `.` and `..`
	// segments and empty ones folded, letter case ignored where the file system does.
	inline std::string source_key(const res::tag& source)
	{
		std::string protocol{ source.protocol() };
		std::string rest{ source.relative() };
		std::vector<std::string> parts;
		std::size_t start = 0;
		while (start <= rest.size()) {
			std::size_t end = rest.find('/', start);
			if (end == std::string::npos) end = rest.size();
			std::string part = rest.substr(start, end - start);
			start = end + 1;
			if (part.empty() || part == ".") continue;
			if (part == "..") {
				if (!parts.empty()) parts.pop_back();
				continue;
			}
			parts.push_back(std::move(part));
		}
		std::string key = protocol + "://";
		for (const std::string& part : parts) key += part + "/";
#if defined(_WIN32) || defined(__APPLE__)
		std::ranges::transform(key, key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
		return key;
	}
}
