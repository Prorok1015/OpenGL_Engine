#include "edt_manifest_patch.h"

#include <boost/json.hpp>

#include <format>
#include <vector>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_bom = "\xEF\xBB\xBF";

	struct member
	{
		std::string key;
		std::size_t key_begin = 0;
		std::size_t value_begin = 0;
		std::size_t value_end = 0;
	};

	struct object_layout
	{
		std::size_t open = 0;
		std::size_t close = 0;
		std::vector<member> members;
	};

	bool is_space(char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	std::size_t skip_space(std::string_view text, std::size_t at)
	{
		while (at < text.size() && is_space(text[at])) ++at;
		return at;
	}

	std::size_t string_end(std::string_view text, std::size_t quote)
	{
		for (std::size_t at = quote + 1; at < text.size(); ++at) {
			if (text[at] == '\\') {
				++at;
			} else if (text[at] == '"') {
				return at + 1;
			}
		}
		return text.size();
	}

	std::size_t value_end(std::string_view text, std::size_t at)
	{
		int depth = 0;
		for (; at < text.size(); ++at) {
			const char c = text[at];
			if (c == '"') {
				at = string_end(text, at) - 1;
				if (depth == 0) return at + 1;
			} else if (c == '{' || c == '[') {
				++depth;
			} else if (c == '}' || c == ']') {
				if (depth == 0) return at;
				if (--depth == 0) return at + 1;
			} else if (depth == 0 && (c == ',' || is_space(c))) {
				return at;
			}
		}
		return at;
	}

	// `text` is known to parse as an object, so the scan needs no checks of the syntax.
	object_layout layout_of(std::string_view text)
	{
		object_layout out;
		out.open = skip_space(text, text.starts_with(k_bom) ? k_bom.size() : 0);
		std::size_t at = skip_space(text, out.open + 1);
		while (at < text.size() && text[at] == '"') {
			member found;
			found.key_begin = at;
			const std::size_t key_end = string_end(text, at);
			found.key = std::string(json::parse(json::string_view(text.data() + at, key_end - at)).get_string());
			found.value_begin = skip_space(text, skip_space(text, key_end) + 1);
			found.value_end = value_end(text, found.value_begin);
			at = skip_space(text, found.value_end);
			out.members.push_back(std::move(found));
			if (at < text.size() && text[at] == ',') at = skip_space(text, at + 1);
		}
		out.close = at;
		return out;
	}

	std::string_view line_end_of(std::string_view text)
	{
		return text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
	}

	std::string inserted(std::string_view text, const object_layout& layout, const std::string& entry)
	{
		std::string out(text);
		const std::string eol(line_end_of(text));
		if (layout.members.empty()) {
			out.replace(layout.open + 1, layout.close - layout.open - 1, eol + "    " + entry + eol);
			return out;
		}
		const std::size_t first = layout.members.front().key_begin;
		const std::string_view before_first = text.substr(layout.open + 1, first - layout.open - 1);
		const std::size_t newline = before_first.rfind('\n');
		const std::string separator = newline == std::string_view::npos
			? std::string(" ") : eol + std::string(before_first.substr(newline + 1));
		out.insert(layout.members.back().value_end, "," + separator + entry);
		return out;
	}

	std::string erased(std::string_view text, const object_layout& layout, std::size_t index)
	{
		std::string out(text);
		const member& gone = layout.members[index];
		if (layout.members.size() == 1) {
			out.erase(layout.open + 1, layout.close - layout.open - 1);
		} else if (index + 1 < layout.members.size()) {
			out.erase(gone.key_begin, layout.members[index + 1].key_begin - gone.key_begin);
		} else {
			const std::size_t previous = layout.members[index - 1].value_end;
			out.erase(previous, gone.value_end - previous);
		}
		return out;
	}
}

namespace
{
// `value`: the JSON text of the member.
edt::manifest_patch_result set_member(std::string_view text, std::string_view key, const std::optional<std::string>& value)
{
	const std::string_view body = text.starts_with(k_bom) ? text.substr(k_bom.size()) : text;
	boost::system::error_code failed;
	const json::value parsed = json::parse(json::string_view(body.data(), body.size()), failed);
	if (failed || !parsed.is_object()) {
		return { {}, "the manifest is not a JSON object" };
	}

	std::string out(text);
	for (;;) {
		const object_layout layout = layout_of(out);
		std::size_t found = layout.members.size();
		for (std::size_t i = 0; i < layout.members.size(); ++i) {
			if (layout.members[i].key == key) found = i;
		}
		if (!value) {
			if (found == layout.members.size()) break;
			out = erased(out, layout, found);
			continue;
		}
		const std::string& written = *value;
		if (found != layout.members.size()) {
			const member& old = layout.members[found];
			out.replace(old.value_begin, old.value_end - old.value_begin, written);
		} else {
			const std::string name = json::serialize(json::value(json::string_view(key.data(), key.size())));
			out = inserted(out, layout, name + ": " + written);
		}
		break;
	}

	json::object expected = parsed.get_object();
	const json::string_view member_key(key.data(), key.size());
	if (value) {
		expected[member_key] = json::parse(json::string_view(value->data(), value->size()));
	} else {
		expected.erase(member_key);
	}
	const std::string_view written = std::string_view(out).substr(text.size() - body.size());
	const json::value after = json::parse(json::string_view(written.data(), written.size()), failed);
	if (failed || after != json::value(std::move(expected))) {
		return { {}, "the manifest could not be changed without damaging it" };
	}
	return { std::move(out), {} };
}
}

edt::manifest_patch_result edt::set_manifest_string(std::string_view text, std::string_view key,
	std::optional<std::string_view> value)
{
	return set_member(text, key, value ? std::optional(json::serialize(json::value(json::string_view(value->data(), value->size())))) : std::nullopt);
}

edt::manifest_patch_result edt::set_manifest_number(std::string_view text, std::string_view key, std::optional<float> value)
{
	return set_member(text, key, value ? std::optional(std::format("{}", *value)) : std::nullopt);
}

edt::manifest_patch_result edt::set_manifest_string_in(std::string_view text, std::string_view object, std::string_view key,
	std::optional<std::string_view> value)
{
	const std::string_view body = text.starts_with(k_bom) ? text.substr(k_bom.size()) : text;
	boost::system::error_code failed;
	const json::value parsed = json::parse(json::string_view(body.data(), body.size()), failed);
	if (failed || !parsed.is_object()) return { {}, "the manifest is not a JSON object" };

	std::string_view held;
	if (const json::value* found = parsed.get_object().if_contains(json::string_view(object.data(), object.size()))) {
		if (!found->is_object()) return { {}, std::format("\"{}\" of the manifest is not an object", object) };
		for (const member& of : layout_of(text).members) {
			if (of.key == object) held = text.substr(of.value_begin, of.value_end - of.value_begin);
		}
	} else if (!value) {
		return { std::string(text), {} };
	} else {
		return set_member(text, object, json::serialize(json::object{
			{ json::string_view(key.data(), key.size()), json::string_view(value->data(), value->size()) } }));
	}

	manifest_patch_result inner = set_manifest_string(held, key, value);
	if (!inner.error.empty()) return inner;
	const bool emptied = json::parse(inner.text).get_object().empty();
	return set_member(text, object, emptied ? std::nullopt : std::optional(inner.text));
}
