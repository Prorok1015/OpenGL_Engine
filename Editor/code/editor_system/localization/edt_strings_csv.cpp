#include "edt_strings_csv.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <utility>

namespace
{
	constexpr std::string_view k_bom = "\xEF\xBB\xBF";

	bool needs_quotes(std::string_view cell)
	{
		if (cell.empty()) return false;
		if (cell.front() == ' ' || cell.back() == ' ') return true;
		return cell.find_first_of(",;\t\"\r\n") != std::string_view::npos;
	}

	bool is_utf8(std::string_view text)
	{
		for (std::size_t i = 0; i < text.size();) {
			const auto lead = static_cast<unsigned char>(text[i]);
			const std::size_t size = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 && lead >= 0xC2 ? 2 : (lead & 0xF0) == 0xE0 ? 3
				: (lead & 0xF8) == 0xF0 && lead <= 0xF4 ? 4 : 0;
			if (size == 0 || i + size > text.size()) return false;
			std::uint32_t code = size == 1 ? lead : lead & (0x7F >> size);
			for (std::size_t j = 1; j < size; ++j) {
				const auto next = static_cast<unsigned char>(text[i + j]);
				if ((next & 0xC0) != 0x80) return false;
				code = (code << 6) | (next & 0x3F);
			}
			if ((size == 3 && code < 0x800) || (size == 4 && (code < 0x10000 || code > 0x10FFFF))) return false;
			if (code >= 0xD800 && code <= 0xDFFF) return false;
			i += size;
		}
		return true;
	}

	char separator_of(std::string_view text)
	{
		bool quoted = false;
		for (const char c : text) {
			if (c == '"') quoted = !quoted;
			if (quoted) continue;
			if (c == ',' || c == ';' || c == '\t') return c;
			if (c == '\r' || c == '\n') break;
		}
		return ',';
	}
}

std::string edt::with_unix_newlines(std::string_view text)
{
	std::string out;
	out.reserve(text.size());
	for (std::size_t i = 0; i < text.size(); ++i) {
		if (text[i] != '\r') {
			out += text[i];
			continue;
		}
		out += '\n';
		if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
	}
	return out;
}

std::string edt::write_csv(const csv_rows& rows)
{
	std::string out{ k_bom };
	for (const std::vector<std::string>& row : rows) {
		for (std::size_t i = 0; i < row.size(); ++i) {
			if (i != 0) out += ',';
			if (!needs_quotes(row[i])) {
				out += row[i];
				continue;
			}
			out += '"';
			for (const char c : row[i]) {
				if (c == '"') out += '"';
				out += c;
			}
			out += '"';
		}
		out += "\r\n";
	}
	return out;
}

edt::parsed_csv edt::parse_csv(std::string_view text)
{
	parsed_csv out;
	if (text.size() > k_max_csv_bytes) {
		out.error = std::format("the file is larger than {} MiB", k_max_csv_bytes / (1024 * 1024));
		return out;
	}
	if (text.starts_with(k_bom)) text.remove_prefix(k_bom.size());
	if (!is_utf8(text)) {
		out.error = "the file is not UTF-8: in Excel save it as \"CSV UTF-8\"";
		return out;
	}
	char separator = 0;
	if (text.starts_with("sep=") && text.size() > 4) {
		separator = text[4];
		const std::size_t end = text.find('\n');
		text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
		out.skipped_lines = 1;
	}
	if (separator != ',' && separator != ';' && separator != '\t') separator = separator_of(text);

	std::vector<std::string> row;
	std::string cell;
	bool quoted = false;
	bool anything = false;
	const auto end_cell = [&] {
		row.push_back(with_unix_newlines(cell));
		cell.clear();
	};
	const auto end_row = [&] {
		end_cell();
		out.rows.push_back(std::exchange(row, {}));
		anything = false;
	};
	for (std::size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (quoted) {
			if (c != '"') {
				cell += c;
			} else if (i + 1 < text.size() && text[i + 1] == '"') {
				cell += '"';
				++i;
			} else {
				quoted = false;
				if (i + 1 < text.size() && text[i + 1] != separator && text[i + 1] != '\r' && text[i + 1] != '\n') {
					const std::size_t row_number = out.rows.size() + 1 + out.skipped_lines;
					out.rows.clear();
					out.error = std::format("row {}: text follows a closing quote", row_number);
					return out;
				}
			}
			continue;
		}
		if (c == '"' && cell.empty()) {
			quoted = true;
			anything = true;
		} else if (c == separator) {
			end_cell();
			anything = true;
		} else if (c == '\r' || c == '\n') {
			if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
			end_row();
			if (out.rows.size() > k_max_csv_rows) {
				out.rows.clear();
				out.error = std::format("the file has more than {} rows", k_max_csv_rows);
				return out;
			}
		} else {
			cell += c;
			anything = true;
		}
	}
	if (quoted) {
		out.rows.clear();
		out.error = "a quoted cell has no closing quote";
		return out;
	}
	if (anything) end_row();
	return out;
}
