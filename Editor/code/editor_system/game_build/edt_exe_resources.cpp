#include "edt_exe_resources.h"
#include "edt_path_text.h"
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace
{
	constexpr std::size_t k_ico_header = 6;
	constexpr std::size_t k_ico_entry = 16;
	// An entry of the group names its image by a 16-bit id instead of the 32-bit offset in the file.
	constexpr std::size_t k_group_entry = 14;

	std::uint32_t read_le(std::span<const std::byte> bytes, std::size_t at, std::size_t count)
	{
		std::uint32_t value = 0;
		for (std::size_t i = 0; i < count; ++i) value |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8 * i);
		return value;
	}

	void put16(std::vector<std::byte>& out, std::uint16_t value)
	{
		out.push_back(static_cast<std::byte>(value & 0xff));
		out.push_back(static_cast<std::byte>(value >> 8));
	}

	void put32(std::vector<std::byte>& out, std::uint32_t value)
	{
		put16(out, static_cast<std::uint16_t>(value & 0xffff));
		put16(out, static_cast<std::uint16_t>(value >> 16));
	}

	void put_text(std::vector<std::byte>& out, std::u16string_view text)
	{
		for (const char16_t c : text) put16(out, static_cast<std::uint16_t>(c));
		put16(out, 0);
	}

	void align4(std::vector<std::byte>& out)
	{
		while (out.size() % 4 != 0) out.push_back(std::byte{ 0 });
	}

	// One node of a version resource: {length, value length, text?, key, padding, value, padding, children}.
	std::vector<std::byte> node(std::u16string_view key, bool text, std::uint16_t value_length, const std::vector<std::byte>& value,
		const std::vector<std::vector<std::byte>>& children)
	{
		std::vector<std::byte> out;
		put16(out, 0);
		put16(out, value_length);
		put16(out, text ? 1 : 0);
		put_text(out, key);
		align4(out);
		out.insert(out.end(), value.begin(), value.end());
		for (const auto& child : children) {
			align4(out);
			out.insert(out.end(), child.begin(), child.end());
		}
		const auto length = static_cast<std::uint16_t>(out.size());
		out[0] = static_cast<std::byte>(length & 0xff);
		out[1] = static_cast<std::byte>(length >> 8);
		return out;
	}

	std::vector<std::byte> string_entry(std::u16string_view key, std::u16string_view text)
	{
		std::vector<std::byte> value;
		put_text(value, text);
		return node(key, true, static_cast<std::uint16_t>(text.size() + 1), value, {});
	}
}

std::optional<edt::exe_version> edt::parse_exe_version(std::string_view text)
{
	exe_version out{};
	std::size_t parts = 0;
	const char* at = text.data();
	const char* const end = at + text.size();
	while (parts < out.size()) {
		const auto [next, error] = std::from_chars(at, end, out[parts]);
		if (error != std::errc{} || next == at) return std::nullopt;
		++parts;
		at = next;
		if (at == end) break;
		if (*at != '.' || parts == out.size()) return std::nullopt;
		++at;
	}
	if (parts < 3 || at != end) return std::nullopt;
	return out;
}

std::optional<edt::icon_resources> edt::parse_icon(std::span<const std::byte> ico)
{
	if (ico.size() > k_max_icon_file || ico.size() < k_ico_header || read_le(ico, 0, 2) != 0 || read_le(ico, 2, 2) != 1) return std::nullopt;
	const std::size_t count = read_le(ico, 4, 2);
	if (count == 0 || ico.size() < k_ico_header + count * k_ico_entry) return std::nullopt;
	icon_resources out;
	out.group.assign(ico.begin(), ico.begin() + k_ico_header);
	out.group.reserve(k_ico_header + count * k_group_entry);
	// Entries may share bytes: what they add up to is bounded too.
	std::size_t total = 0;
	for (std::size_t i = 0; i < count; ++i) {
		const std::size_t entry = k_ico_header + i * k_ico_entry;
		const std::size_t size = read_le(ico, entry + 8, 4);
		const std::size_t offset = read_le(ico, entry + 12, 4);
		if (size == 0 || offset > ico.size() || size > ico.size() - offset) return std::nullopt;
		total += size;
		if (total > 2 * k_max_icon_file) return std::nullopt;
		out.group.insert(out.group.end(), ico.begin() + entry, ico.begin() + entry + 12);
		put16(out.group, static_cast<std::uint16_t>(i + 1));
		out.images.emplace_back(ico.begin() + offset, ico.begin() + offset + size);
	}
	return out;
}

std::vector<std::byte> edt::version_resource(const exe_version& version, std::u16string_view product)
{
	const std::uint32_t high = (std::uint32_t{ version[0] } << 16) | version[1];
	const std::uint32_t low = (std::uint32_t{ version[2] } << 16) | version[3];
	std::vector<std::byte> fixed;
	for (const std::uint32_t field : { 0xFEEF04BDu, 0x00010000u, high, low, high, low, 0x3Fu, 0u, 0x00040004u, 1u, 0u, 0u, 0u }) {
		put32(fixed, field);
	}
	const std::string dotted = std::format("{}.{}.{}.{}", version[0], version[1], version[2], version[3]);
	const std::u16string text(dotted.begin(), dotted.end());
	const auto table = node(u"040904B0", true, 0, {}, { string_entry(u"FileDescription", product),
		string_entry(u"FileVersion", text), string_entry(u"ProductName", product), string_entry(u"ProductVersion", text) });
	std::vector<std::byte> translation;
	put16(translation, 0x0409);
	put16(translation, 1200);
	return node(u"VS_VERSION_INFO", false, static_cast<std::uint16_t>(fixed.size()), fixed,
		{ node(u"StringFileInfo", true, 0, {}, { table }),
			node(u"VarFileInfo", true, 0, {}, { node(u"Translation", false, 4, translation, {}) }) });
}

std::string edt::stamp_executable(const std::filesystem::path& exe, const std::optional<std::filesystem::path>& icon,
	const exe_version& version, std::u16string_view product)
{
#ifdef _WIN32
	std::optional<icon_resources> images;
	if (icon) {
		std::ifstream in(*icon, std::ios::binary);
		const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		images = parse_icon(std::as_bytes(std::span(bytes)));
		if (!images) return std::format("\"package.icon\": '{}' is not an .ico file", utf8_of(*icon));
	}
	const HANDLE update = BeginUpdateResourceW(exe.c_str(), FALSE);
	if (update == nullptr) return std::format("the resources of the executable cannot be written (error {})", GetLastError());
	const WORD neutral = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
	DWORD failure = 0;
	const auto put = [&](LPCWSTR type, std::size_t id, std::vector<std::byte> data) {
		if (UpdateResourceW(update, type, MAKEINTRESOURCEW(id), neutral, data.data(), static_cast<DWORD>(data.size()))) return true;
		failure = GetLastError();
		return false;
	};
	// 3 is RT_ICON, 14 RT_GROUP_ICON, 16 RT_VERSION.
	bool ok = put(MAKEINTRESOURCEW(16), 1, version_resource(version, product));
	if (images) {
		for (std::size_t i = 0; ok && i < images->images.size(); ++i) ok = put(MAKEINTRESOURCEW(3), i + 1, images->images[i]);
		ok = ok && put(MAKEINTRESOURCEW(14), 1, images->group);
	}
	if (!EndUpdateResourceW(update, ok ? FALSE : TRUE) && ok) {
		failure = GetLastError();
		ok = false;
	}
	if (!ok) return std::format("the resources of the executable were not written (error {})", failure);
	return {};
#else
	static_cast<void>(exe);
	static_cast<void>(icon);
	static_cast<void>(version);
	static_cast<void>(product);
	return {};
#endif
}
