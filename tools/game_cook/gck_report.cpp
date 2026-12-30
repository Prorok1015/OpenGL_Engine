#include <snk/game_cook/gck_report.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <map>
#include <stdexcept>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_largest_files = 20;

	json::array texts(const std::vector<std::string>& values)
	{
		json::array out;
		for (const std::string& value : values) out.emplace_back(value);
		return out;
	}

	std::string megabytes(std::uint64_t bytes)
	{
		return std::format("{:.2f} MB", static_cast<double>(bytes) / 1'000'000.0);
	}

	// Text inside a table cell or a code span of the summary: file names come from the project.
	std::string cell(std::string_view text)
	{
		std::string out;
		for (const char c : text) {
			if (c == '|' || c == '`' || c == '\\') out += '\\';
			out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
		}
		return out;
	}

	// The values of report_json; anything else throws.
	std::string string_of(const json::object& object, std::string_view key)
	{
		return std::string(object.at(key).as_string());
	}

	std::vector<std::string> strings_of(const json::value& list)
	{
		std::vector<std::string> out;
		for (const json::value& value : list.as_array()) out.emplace_back(value.as_string());
		return out;
	}

	template<class Enum>
	Enum named(std::string_view name, Enum last)
	{
		for (int i = 0; i <= static_cast<int>(last); ++i) {
			if (gck::name_of(static_cast<Enum>(i)) == name) return static_cast<Enum>(i);
		}
		throw std::invalid_argument("an unknown name");
	}

	struct type_total
	{
		std::size_t files = 0;
		std::uint64_t size = 0;
		std::uint64_t raw_size = 0;
	};
}

std::size_t gck::cook_report::count(severity level) const
{
	return static_cast<std::size_t>(std::ranges::count(problems, level, &problem::level));
}

std::string_view gck::name_of(problem_kind kind)
{
	switch (kind) {
	case problem_kind::missing_reference: return "missing_reference";
	case problem_kind::wrong_type: return "wrong_type";
	case problem_kind::wrong_case: return "wrong_case";
	case problem_kind::bad_name: return "bad_name";
	case problem_kind::forbidden_scheme: return "forbidden_scheme";
	case problem_kind::editor_only: return "editor_only";
	case problem_kind::invalid_file: return "invalid_file";
	case problem_kind::missing_id: return "missing_id";
	case problem_kind::duplicate_id: return "duplicate_id";
	case problem_kind::outdated: return "outdated";
	case problem_kind::override_record: return "override_record";
	case problem_kind::raw_model: return "raw_model";
	case problem_kind::declared_asset: return "declared_asset";
	case problem_kind::project: return "project";
	case problem_kind::output: return "output";
	case problem_kind::localization: return "localization";
	}
	return "unknown";
}

std::string_view gck::name_of(severity level)
{
	return level == severity::error ? "error" : "warning";
}

std::string_view gck::name_of(cook_status status)
{
	switch (status) {
	case cook_status::ok: return "ok";
	case cook_status::failed: return "failed";
	case cook_status::cancelled: return "cancelled";
	}
	return "unknown";
}

std::string gck::to_text(const problem& found)
{
	std::string text = std::format("{}: ", name_of(found.level));
	if (!found.file.empty()) {
		text += found.file;
		if (!found.json_pointer.empty()) text += ' ' + found.json_pointer;
		text += ": ";
	}
	text += found.message;
	if (found.chain.size() > 1) {
		text += " (";
		for (std::size_t i = 0; i < found.chain.size(); ++i) {
			if (i > 0) text += " -> ";
			text += found.chain[i];
		}
		text += ')';
	}
	return text;
}

std::string gck::report_json(const cook_report& report)
{
	json::object root;
	root["report_format"] = 1;
	root["status"] = name_of(report.status);
	root["project"] = report.project;
	root["engine"] = report.engine;
	root["project_engine"] = report.project_engine;
	root["pack_size"] = report.pack_size;
	root["elapsed_ms"] = report.elapsed.count();
	json::array problems;
	for (const problem& found : report.problems) {
		problems.push_back(json::object{ { "level", name_of(found.level) }, { "kind", name_of(found.kind) }, { "file", found.file },
			{ "json_pointer", found.json_pointer }, { "message", found.message }, { "chain", texts(found.chain) },
			{ "items", texts(found.items) } });
	}
	root["problems"] = std::move(problems);
	json::array files;
	for (const packed_file& file : report.files) {
		files.push_back(json::object{ { "path", file.path }, { "type", file.type }, { "size", file.size }, { "raw_size", file.raw_size },
			{ "reached_by", file.reached_by } });
		if (!file.texture.empty()) files.back().as_object()["texture"] = file.texture;
	}
	root["files"] = std::move(files);
	root["textures"] = json::object{ { "compressed", report.textures_compressed }, { "from_cache", report.textures_from_cache } };
	root["unreached"] = texts(report.unreached);
	json::array removed;
	for (const removed_override& record : report.removed_overrides) {
		removed.push_back(json::object{ { "file", record.file }, { "json_pointer", record.json_pointer }, { "what", record.what } });
	}
	root["removed_overrides"] = std::move(removed);
	root["migrated"] = texts(report.migrated);
	return json::serialize(root);
}

std::optional<gck::cook_report> gck::report_from_json(std::string_view text)
{
	try {
		const json::value document = json::parse(text);
		const json::object& root = document.as_object();
		if (root.at("report_format").to_number<int>() != 1) return std::nullopt;
		cook_report report;
		report.status = named(string_of(root, "status"), cook_status::cancelled);
		report.project = string_of(root, "project");
		report.engine = string_of(root, "engine");
		report.project_engine = string_of(root, "project_engine");
		report.pack_size = root.at("pack_size").to_number<std::uint64_t>();
		report.elapsed = std::chrono::milliseconds{ root.at("elapsed_ms").to_number<std::int64_t>() };
		for (const json::value& value : root.at("problems").as_array()) {
			const json::object& found = value.as_object();
			report.problems.push_back({ named(string_of(found, "level"), severity::warning), named(string_of(found, "kind"), problem_kind::output),
				string_of(found, "file"), string_of(found, "json_pointer"), string_of(found, "message"), strings_of(found.at("chain")),
				found.contains("items") ? strings_of(found.at("items")) : std::vector<std::string>{} });
		}
		for (const json::value& value : root.at("files").as_array()) {
			const json::object& file = value.as_object();
			report.files.push_back({ string_of(file, "path"), string_of(file, "type"), file.at("size").to_number<std::uint64_t>(),
				string_of(file, "reached_by"), file.at("raw_size").to_number<std::uint64_t>(), file.contains("texture") ? string_of(file, "texture") : std::string{} });
		}
		const json::object& textures = root.at("textures").as_object();
		report.textures_compressed = textures.at("compressed").to_number<std::uint64_t>();
		report.textures_from_cache = textures.at("from_cache").to_number<std::uint64_t>();
		report.unreached = strings_of(root.at("unreached"));
		for (const json::value& value : root.at("removed_overrides").as_array()) {
			const json::object& record = value.as_object();
			report.removed_overrides.push_back({ string_of(record, "file"), string_of(record, "json_pointer"), string_of(record, "what") });
		}
		report.migrated = strings_of(root.at("migrated"));
		return report;
	} catch (const std::exception&) {
		return std::nullopt;
	}
}

std::string gck::report_markdown(const cook_report& report)
{
	std::string text = std::format("# Cook of {}: {}\n\n- Engine: {} (project: {})\n- Files: {}\n- Pack: {}\n- Time: {:.1f} s\n- Errors: {}, warnings: {}\n",
		cell(report.project), name_of(report.status), cell(report.engine), cell(report.project_engine), report.files.size(), megabytes(report.pack_size),
		static_cast<double>(report.elapsed.count()) / 1000.0, report.count(severity::error), report.count(severity::warning));

	if (!report.problems.empty()) {
		text += "\n## Problems\n\n";
		for (const problem& found : report.problems) {
			text += std::format("- {}\n", cell(to_text(found)));
			for (const std::string& item : found.items) text += std::format("  - {}\n", cell(item));
		}
	}
	if (report.status == cook_status::ok && !report.files.empty()) {
		std::map<std::string, type_total> by_type;
		std::vector<const packed_file*> largest;
		for (const packed_file& file : report.files) {
			type_total& total = by_type[file.type];
			++total.files;
			total.size += file.size;
			total.raw_size += file.raw_size;
			largest.push_back(&file);
		}
		if (report.textures_compressed > 0) {
			text += std::format("\n{} textures are compressed for the GPU, {} of them were taken from the cache.\n", report.textures_compressed,
				report.textures_from_cache);
		}
		text += "\n## Size by type\n\n| Type | Files | Before compression | In the pack |\n|---|---|---|---|\n";
		for (const auto& [type, total] : by_type) {
			text += std::format("| {} | {} | {} | {} |\n", cell(type), total.files, megabytes(total.raw_size), megabytes(total.size));
		}
		std::ranges::sort(largest, [](const packed_file* a, const packed_file* b) {
			return a->size != b->size ? a->size > b->size : a->path < b->path;
		});
		largest.resize(std::min(largest.size(), k_largest_files));
		text += "\n## Largest files\n\n| File | Size | Reached by |\n|---|---|---|\n";
		for (const packed_file* file : largest) {
			text += std::format("| {} | {} | {} |\n", cell(file->path), megabytes(file->size), cell(file->reached_by));
		}
	}
	if (!report.unreached.empty()) {
		text += "\n## Not in the pack\n\nNothing refers to these files of the project. A file only code asks for is declared with "
			"`package_asset` in the module or `package.include` in project.snkproj.\n\n";
		for (const std::string& path : report.unreached) text += std::format("- {}\n", cell(path));
	}
	if (!report.migrated.empty()) {
		text += "\n## Migrated in a copy\n\nThe pack holds these files migrated; the project keeps them as they were.\n\n";
		for (const std::string& path : report.migrated) text += std::format("- {}\n", cell(path));
	}
	if (!report.removed_overrides.empty()) {
		text += "\n## Removed override records\n\n";
		for (const removed_override& record : report.removed_overrides) {
			text += std::format("- {} {}: {}\n", cell(record.file), cell(record.json_pointer), cell(record.what));
		}
	}
	return text;
}
