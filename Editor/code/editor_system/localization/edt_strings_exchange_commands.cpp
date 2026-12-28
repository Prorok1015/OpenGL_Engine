#include "edt_strings_exchange_commands.h"
#include "edt_strings_csv.h"
#include "../controller/edt_code_commands.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/platform/plt_random_access_file.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_strings_desc.h>

#include <boost/json.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <span>
#include <system_error>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;
namespace exchange = edt::strings_exchange;

namespace
{
	constexpr std::size_t k_max_reported = 200;
	constexpr std::size_t k_shown_lines = 15;
	constexpr std::size_t k_shown_bytes = 120;
	constexpr std::size_t k_refusal_bytes = 1024;
	constexpr std::size_t k_key_bytes = 256;
	constexpr std::size_t k_report_names = 100;
	// The schema subset has no maxLength, so the limit of a path is enforced here.
	constexpr std::size_t k_path_bytes = 1024;

	std::string utf8_of(const fs::path& path)
	{
		const std::u8string text = path.generic_u8string();
		return { text.begin(), text.end() };
	}

	fs::path path_of(std::string_view text)
	{
		return fs::path(std::u8string(text.begin(), text.end()));
	}

	std::string read_file(const fs::path& path, std::string_view name, std::string& out)
	{
		std::error_code ec;
		const std::uintmax_t size = fs::file_size(path, ec);
		if (ec) return std::format("{} cannot be read: {}", name, ec.message());
		if (size > edt::k_max_csv_bytes) return std::format("the file is larger than {} MiB", edt::k_max_csv_bytes / (1024 * 1024));
		std::ifstream in(path, std::ios::binary);
		out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		return in.bad() || out.size() != size ? std::format("{} cannot be read", name) : std::string{};
	}

	// The partial file has a name nobody can guess and is made new: a link or a file that waits for it is not written.
	std::string write_file(const fs::path& path, std::string_view name, const std::string& text)
	{
		std::random_device random;
		fs::path partial = path;
		partial += std::format(".{:08x}{:08x}.partial", random(), random());
		// The reason names the absolute path, which an agent is not told.
		if (const std::string why = edt::write_new_file(partial, text); !why.empty()) {
			egLOG_WARN("editor", "localization: {}", text_escape::escaped_text(why, k_refusal_bytes));
			return std::format("{} could not be written: the console has the cause", name);
		}
		std::error_code ec;
		fs::rename(partial, path, ec);
		if (!ec) return {};
		std::error_code ignored;
		fs::remove(partial, ignored);
		return std::format("{} could not be written: {}", name, ec.message());
	}

	std::string text_arg(const cmd::call& call, std::string_view name)
	{
		const json::value* value = call.args.as_object().if_contains(name);
		const json::string* text = value ? value->if_string() : nullptr;
		return text ? std::string(text->data(), text->size()) : std::string{};
	}

	bool flag_arg(const cmd::call& call, std::string_view name)
	{
		const json::value* value = call.args.as_object().if_contains(name);
		return value && value->is_bool() && value->as_bool();
	}

	// The reason may quote the CSV or a table.
	cmd::result refusal(std::string code, const std::string& why)
	{
		return cmd::result::failure(std::move(code), why.size() <= k_refusal_bytes ? why
			: text_escape::escaped_text(why, k_refusal_bytes));
	}

	void tell_agent_action(const edt::strings_exchange_deps& deps, const cmd::call& call, std::string_view command,
		const std::string& target, std::size_t bytes)
	{
		if (call.from.kind != cmd::origin_kind::agent) return;
		deps.events.agent_action.emit(edt::agent_action_info{ std::string(command), target, bytes, call.from.session });
	}

	cmd::result export_strings(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		std::string error;
		// As it was asked: an agent is not told where the project lies.
		const std::string name = text_arg(call, "path");
		if (name.size() > k_path_bytes) return refusal(cmd::codes::invalid_args, "the path is longer than 1024 bytes");
		const fs::path path = edt::csv_path(name, deps.project_root(), call.from.kind != cmd::origin_kind::ui, error);
		if (!error.empty()) return refusal(cmd::codes::invalid_args, error);
		std::error_code ec;
		if (fs::exists(path, ec) && !flag_arg(call, "overwrite")) {
			return refusal(cmd::codes::invalid_args, std::format("{} exists: pass overwrite to replace it", name));
		}
		exchange::project_tables project;
		std::vector<res::tag> not_writable;
		if (std::string why = edt::load_project_tables(deps.resources, deps.descs, deps.layout(), project, not_writable); !why.empty()) return refusal(cmd::codes::failed, why);
		const exchange::export_result made = exchange::export_csv(project, text_arg(call, "language"));
		if (!made.error.empty()) return refusal(cmd::codes::invalid_args, made.error);
		if (std::string why = write_file(path, name, made.csv); !why.empty()) return refusal(cmd::codes::failed, why);
		tell_agent_action(deps, call, "localization.export", name, made.csv.size());
		const auto listed = [](const std::vector<std::string>& keys) {
			json::array out;
			for (std::size_t i = 0; i < keys.size() && i < k_max_reported; ++i) out.emplace_back(keys[i]);
			return out;
		};
		return cmd::result::success(json::object{ { "path", name }, { "rows", made.rows }, { "formula_keys", listed(made.formula_keys) },
			{ "rewritten_keys", listed(made.rewritten_keys) }, { "too_large", made.too_large } });
	}

	struct read_import
	{
		exchange::import_plan plan;
		std::vector<res::tag> not_writable;
		// Of the CSV and the tables the plan was made from.
		std::string version;
		cmd::result refusal = cmd::result::success();
	};

	read_import plan_of(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		read_import out;
		const auto refuse = [&out](std::string code, const std::string& why) {
			out.refusal = refusal(std::move(code), why);
		};
		std::string error;
		const std::string name = text_arg(call, "path");
		if (name.size() > k_path_bytes) {
			refuse(cmd::codes::invalid_args, "the path is longer than 1024 bytes");
			return out;
		}
		const fs::path path = edt::csv_path(name, deps.project_root(), call.from.kind != cmd::origin_kind::ui, error);
		if (!error.empty()) {
			refuse(cmd::codes::invalid_args, error);
			return out;
		}
		std::string csv;
		if (std::string why = read_file(path, name, csv); !why.empty()) {
			refuse(cmd::codes::invalid_args, why);
			return out;
		}
		exchange::project_tables project;
		if (std::string why = edt::load_project_tables(deps.resources, deps.descs, deps.layout(), project, out.not_writable); !why.empty()) {
			refuse(cmd::codes::failed, why);
			return out;
		}
		std::string read_bytes = csv;
		for (const exchange::table_file& table : project.tables) {
			for (const std::string_view part : { std::string_view{ table.language }, std::string_view{ table.file.view() },
				std::string_view{ table.text } }) {
				read_bytes += '\0';
				read_bytes += part;
			}
		}
		out.version = edt::code_version_of(std::as_bytes(std::span(read_bytes)));
		out.plan = exchange::plan_import(project, csv);
		if (!out.plan.error.empty()) {
			refuse(cmd::codes::invalid_args, out.plan.error);
			return out;
		}
		for (const exchange::changed_table& table : out.plan.files) {
			if (std::ranges::find(out.not_writable, table.file) != out.not_writable.end()) {
				refuse(cmd::codes::invalid_args, std::format("{} is not a file of the project to write", table.file.string()));
			} else if (deps.has_unsaved(table.file)) {
				refuse(cmd::codes::busy, std::format("{} is open with unsaved changes: save or discard them first", table.file.string()));
			}
		}
		return out;
	}

	json::object report_of(const exchange::import_plan& plan, const std::string& version, bool written)
	{
		json::array files;
		for (const exchange::changed_table& table : plan.files) files.emplace_back(table.file.string());
		json::array issues;
		for (std::size_t i = 0; i < plan.issues.size() && i < k_max_reported; ++i) {
			const exchange::issue& found = plan.issues[i];
			issues.push_back(json::object{ { "what", found.what }, { "key", text_escape::escaped_text(found.key, k_key_bytes) }, { "form", found.form }, { "row", found.row } });
		}
		return { { "language", plan.language }, { "changed_keys", plan.changed_keys }, { "files", std::move(files) },
			{ "issues", std::move(issues) }, { "issue_count", plan.issues.size() }, { "written", written }, { "version", version } };
	}

	cmd::result import_strings(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		const read_import read = plan_of(deps, call);
		if (!read.refusal.ok) return read.refusal;
		if (text_arg(call, "version") != read.version) {
			return refusal(cmd::codes::stale, "the .csv or a string table changed since that version: call localization.import_check again");
		}
		if (read.plan.files.empty()) return cmd::result::success(report_of(read.plan, read.version, false));
		if (const auto blocker = deps.layout().write_blocker) {
			if (std::optional<std::string> why = blocker()) return cmd::result::failure(cmd::codes::busy, std::move(*why));
		}
		std::size_t bytes = 0;
		const std::string failed = exchange::write_tables(read.plan.files, [&](const res::tag& file, const std::string& text) {
			const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
			if (!deps.resources.store_sync(file, std::vector<std::byte>(data, data + text.size()))) return false;
			deps.resources.signal_changed(file);
			bytes += text.size();
			return true;
		});
		if (!failed.empty()) return refusal(cmd::codes::failed, failed);
		egLOG_INFO("editor", "localization.import: {} keys of '{}' written", read.plan.changed_keys, read.plan.language);
		tell_agent_action(deps, call, "localization.import", read.plan.language, bytes);
		return cmd::result::success(report_of(read.plan, read.version, true));
	}

	cmd::result check_import(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		const read_import read = plan_of(deps, call);
		return read.refusal.ok ? cmd::result::success(report_of(read.plan, read.version, false)) : read.refusal;
	}

	std::optional<std::string> describe_import(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		const read_import read = plan_of(deps, call);
		if (!read.refusal.ok) return "This request will be refused: " + text_escape::escaped_text(read.refusal.error, k_refusal_bytes);
		if (text_arg(call, "version") != read.version) return std::string{ "This request will be refused: the version is not the current one" };
		return std::format("Write {} strings of '{}' from a CSV into {} string tables of the project. The old strings are not kept.",
			read.plan.changed_keys, text_escape::escaped_text(read.plan.language, k_shown_bytes), read.plan.files.size());
	}

	// The person's side: the dialogs of the two menu items. The commands do the work.
	class strings_exchange_menu : public std::enable_shared_from_this<strings_exchange_menu>
	{
	public:
		strings_exchange_menu(edt::action_registry& actions, edt::strings_exchange_deps deps)
			: m_actions(actions), m_deps(std::move(deps)) {}

		const edt::strings_exchange_deps& deps() const { return m_deps; }

		void ask_export()
		{
			exchange::project_tables project;
			std::vector<res::tag> not_writable;
			if (const std::string why = edt::load_project_tables(m_deps.resources, m_deps.descs, m_deps.layout(), project, not_writable); !why.empty()) return tell_error(why);
			std::vector<std::string> languages = project.languages;
			std::erase(languages, project.base);
			if (languages.empty()) return tell_error("the project has no language but the base one");
			std::vector<std::string> answers = languages;
			answers.push_back("Cancel");
			m_deps.dialogs.choose("Export Translation CSV", "The language to translate:", std::move(answers),
				[self = shared_from_this(), languages](std::optional<std::size_t> index) {
					if (index && *index < languages.size()) self->ask_export_path(languages[*index]);
				});
		}

		void ask_import()
		{
			edt::pick_file_options options;
			options.title = "Import Translation CSV";
			options.start_path = m_deps.project_root();
			options.extensions = { ".csv" };
			m_deps.dialogs.pick_file(std::move(options), [self = shared_from_this()](const fs::path& picked) {
				self->confirm_import(utf8_of(picked));
			});
		}

	private:
		void tell_error(const std::string& why)
		{
			m_deps.dialogs.message(edt::message_level::error, why);
		}

		void ask_export_path(const std::string& language)
		{
			const std::string initial = utf8_of(m_deps.project_root() / (language + ".csv"));
			m_deps.dialogs.ask_path("Export Translation CSV", "Save the .csv as:", initial,
				[self = shared_from_this(), language](const std::string& path) {
					std::error_code ec;
					std::string refused;
					const fs::path named = edt::csv_path(path, self->m_deps.project_root(), false, refused);
					if (!refused.empty() || !fs::exists(named, ec)) return self->run_export(language, path, false);
					self->m_deps.dialogs.choose("Export Translation CSV", path + " exists.", { "Overwrite", "Cancel" },
						[self, language, path](std::optional<std::size_t> index) {
							if (index == std::optional<std::size_t>{ 0 }) self->run_export(language, path, true);
						});
				});
		}

		void run_export(const std::string& language, const std::string& path, bool overwrite)
		{
			const edt::action_result done = m_actions.invoke("localization.export",
				json::object{ { "language", language }, { "path", path }, { "overwrite", overwrite } });
			if (!done.ok) return tell_error(done.error);
			std::string text = "Exported to " + path;
			const auto name_keys = [&text](std::string_view why, const std::vector<std::string>& keys) {
				if (keys.empty()) return;
				text += std::format("\n{}", why);
				for (std::size_t i = 0; i < keys.size() && i < k_shown_lines; ++i) text += "\n" + text_escape::escaped_text(keys[i], k_shown_bytes);
				if (keys.size() > k_shown_lines) text += std::format("\n... and {} more", keys.size() - k_shown_lines);
			};
			exchange::project_tables project;
			std::vector<res::tag> not_writable;
			if (edt::load_project_tables(m_deps.resources, m_deps.descs, m_deps.layout(), project, not_writable).empty()) {
				const exchange::export_result made = exchange::export_csv(project, language);
				name_keys("Excel reads these cells as formulas; do not let it change them:", made.formula_keys);
				name_keys("Excel may silently rewrite cells of these keys (numbers, dates):", made.rewritten_keys);
				if (made.too_large) text += "\nThe file is larger than an import takes: split the tables before importing it.";
			}
			m_deps.dialogs.message(edt::message_level::info, std::move(text));
		}

		void confirm_import(const std::string& path)
		{
			cmd::call call;
			call.args = json::object{ { "path", path } };
			const read_import read = plan_of(m_deps, call);
			if (!read.refusal.ok) return tell_error(read.refusal.error);
			std::string report = edt::import_report_text(read.plan, k_shown_lines);
			if (read.plan.files.empty()) {
				m_deps.dialogs.message(edt::message_level::info, "Nothing to change." + report);
				return;
			}
			if (const std::string whole = report_file(path); read.plan.issues.size() > k_shown_lines && !whole.empty()) {
				report += "\nThe whole list will be in " + whole;
			}
			m_deps.dialogs.choose("Import Translation CSV",
				std::format("{} strings of '{}' change.{}", read.plan.changed_keys, text_escape::escaped_text(read.plan.language, k_shown_bytes),
					report), { "Import", "Cancel" },
				[self = shared_from_this(), path, version = read.version, plan = read.plan](std::optional<std::size_t> index) {
					if (index != std::optional<std::size_t>{ 0 }) return;
					const edt::action_result done = self->m_actions.invoke("localization.import",
						json::object{ { "path", path }, { "version", version } });
					if (!done.ok) return self->tell_error(done.error);
					self->m_deps.dialogs.message(edt::message_level::info,
						std::format("Imported {} strings.{}", plan.changed_keys, self->save_report(path, plan)));
				});
		}

		// A name beside the .csv that no file has yet; empty when there is none.
		std::string report_file(const std::string& csv) const
		{
			std::string refused;
			const std::string beside = utf8_of(edt::csv_path(csv, m_deps.project_root(), false, refused));
			for (std::size_t i = 1; refused.empty() && i <= k_report_names; ++i) {
				const std::string name = i == 1 ? beside + ".report.txt" : std::format("{}.report-{}.txt", beside, i);
				std::error_code ec;
				if (!fs::exists(path_of(name), ec)) return name;
			}
			return {};
		}

		// The whole report beside the .csv, when the dialog cannot show it all; says where, or nothing.
		std::string save_report(const std::string& csv, const exchange::import_plan& plan) const
		{
			if (plan.issues.size() <= k_shown_lines) return {};
			const std::string name = report_file(csv);
			if (name.empty()) return "\nThe whole report could not be written: too many reports lie beside the file.";
			const std::string why = edt::write_new_file(path_of(name), edt::import_report_text(plan, plan.issues.size()));
			return why.empty() ? "\nThe whole report: " + name : "\nThe whole report could not be written: " + why;
		}

		edt::action_registry& m_actions;
		edt::strings_exchange_deps m_deps;
	};
}

std::string edt::write_new_file(const fs::path& path, std::string_view text)
{
	std::string why;
	std::optional<platform::new_file> file = platform::new_file::create(path, why);
	if (!file) return why;
	why = file->write_at(0, std::as_bytes(std::span(text)));
	if (why.empty()) why = file->flush();
	if (!why.empty()) {
		file.reset();
		std::error_code ignored;
		fs::remove(path, ignored);
	}
	return why;
}

std::string edt::import_report_text(const exchange::import_plan& plan, std::size_t max_lines)
{
	std::string out;
	std::size_t lines = 0;
	for (const bool skipped : { true, false }) {
		for (const exchange::issue& found : plan.issues) {
			if (exchange::was_skipped(found) != skipped || lines++ >= max_lines) continue;
			out += std::format("\n{}{}: {} {}{}", skipped ? "not taken, " : "", found.what,
				text_escape::escaped_text(found.key, k_shown_bytes), text_escape::escaped_text(found.form, k_shown_bytes),
				found.row ? std::format(" (row {})", found.row) : std::string{});
		}
	}
	if (plan.issues.size() > max_lines) out += std::format("\n... and {} more", plan.issues.size() - max_lines);
	return out;
}

std::string edt::load_project_tables(res::resource_system& resources, const desc::desc_system& descs, const desc_file_layout& layout,
	exchange::project_tables& out, std::vector<res::tag>& read_only)
{
	const res::tag manifest_tag{ std::string(loc::k_manifest) };
	if (!resources.exists(manifest_tag)) return std::format("the project has no {}", loc::k_manifest);
	const auto manifest = resources.require_sync<loc::localization_desc>(manifest_tag).get_sync();
	if (!manifest) return std::format("{} did not load", loc::k_manifest);
	out.base = manifest->base;
	for (const loc::localization_language& language : manifest->languages) {
		out.languages.push_back(language.code);
		for (const res::tag& tag : language.tables) {
			const desc_file_read read = read_desc_file(resources, descs, layout, tag);
			if (!read.top_layer || read.in_open_level) read_only.push_back(tag);
			out.tables.push_back({ language.code, tag,
				std::string(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size()), read.error });
		}
	}
	return {};
}

fs::path edt::csv_path(std::string_view text, const fs::path& project_root, bool inside_project, std::string& error)
{
	error.clear();
	const auto refuse = [&error](std::string why) {
		error = std::move(why);
		return fs::path{};
	};
	const fs::path given = path_of(text);
	std::string extension = utf8_of(given.extension());
	std::ranges::transform(extension, extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
	if (extension != ".csv") return refuse("the path must name a .csv file");
	if (!inside_project && given.is_absolute()) return given;

	if (project_root.empty()) return refuse("no project is open");
	if (given.has_root_name() || given.has_root_directory() || std::ranges::find(given, fs::path("..")) != given.end()) {
		if (inside_project) return refuse("the path must be relative to the project's folder and stay in it");
		return project_root / given;
	}
	if (!inside_project) return project_root.empty() ? refuse("no project is open") : project_root / given;
	std::error_code ec;
	const fs::path root = fs::weakly_canonical(project_root, ec);
	const fs::path full = ec ? fs::path{} : fs::weakly_canonical(root / given, ec);
	if (ec) return refuse(std::format("the path cannot be resolved: {}", ec.message()));
	const fs::path below = full.lexically_relative(root);
	if (below.empty() || *below.begin() == "..") return refuse("the path leaves the project's folder through a link");
	return full;
}

std::vector<edt::registration> edt::register_strings_exchange(action_registry& actions, strings_exchange_deps deps)
{
	const auto menu = std::make_shared<strings_exchange_menu>(actions, std::move(deps));
	std::vector<registration> out;
	const auto add_command = [&](cmd::command_desc desc) {
		registration added = actions.commands().add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};

	cmd::command_desc to_csv;
	to_csv.id = "localization.export";
	to_csv.summary = "Write the strings of one language as a CSV (key, form, note, base, language) for a translator. path: a .csv, "
		"relative to the project's folder (an agent only inside it); an existing file needs overwrite";
	to_csv.args_schema = json::parse(R"({"type":"object","properties":{"language":{"type":"string"},
		"path":{"type":"string"},"overwrite":{"type":"boolean"}},"required":["language","path"],"additionalProperties":false})");
	to_csv.result_schema = json::parse(R"({"type":"object","properties":{"path":{"type":"string"},"rows":{"type":"integer"},
		"formula_keys":{"type":"array","items":{"type":"string"}},"rewritten_keys":{"type":"array","items":{"type":"string"}},
		"too_large":{"type":"boolean"}},"required":["path","rows","formula_keys","rewritten_keys","too_large"],"additionalProperties":false})");
	to_csv.category = cmd::agent_category::scene_edit;
	to_csv.mutates = true;
	// With overwrite it replaces a file.
	to_csv.destructive = true;
	to_csv.invoke = [menu](const cmd::call& call) { return export_strings(menu->deps(), call); };
	add_command(std::move(to_csv));

	cmd::command_desc from_csv;
	from_csv.id = "localization.import";
	from_csv.summary = "Take the translations of a CSV that localization.export made: only the cells that differ are written, an empty "
		"cell or a missing row changes nothing. version: of localization.import_check; refused as stale when the .csv or a table "
		"changed since";
	from_csv.args_schema = json::parse(R"({"type":"object","properties":{"path":{"type":"string"},
		"version":{"type":"string"}},"required":["path","version"],"additionalProperties":false})");
	from_csv.result_schema = json::parse(R"({"type":"object","properties":{"language":{"type":"string"},"changed_keys":{"type":"integer"},
		"files":{"type":"array","items":{"type":"string"}},"issues":{"type":"array","items":{"type":"object"}},"issue_count":{"type":"integer"},
		"written":{"type":"boolean"},"version":{"type":"string"}},"required":["language","changed_keys","files","issues","issue_count","written","version"],
		"additionalProperties":false})");
	from_csv.category = cmd::agent_category::scene_edit;
	from_csv.mutates = true;
	from_csv.destructive = true;
	from_csv.risk = cmd::danger::confirm;
	from_csv.describe = [menu](const cmd::call& call) { return describe_import(menu->deps(), call); };
	from_csv.invoke = [menu](const cmd::call& call) { return import_strings(menu->deps(), call); };

	cmd::command_desc check;
	check.id = "localization.import_check";
	check.summary = "What localization.import of a CSV would write, and what it would not take, with the version to pass to it";
	check.args_schema = json::parse(R"({"type":"object","properties":{"path":{"type":"string"}},
		"required":["path"],"additionalProperties":false})");
	check.result_schema = from_csv.result_schema;
	check.category = cmd::agent_category::read;
	check.invoke = [menu](const cmd::call& call) { return check_import(menu->deps(), call); };
	add_command(std::move(check));
	add_command(std::move(from_csv));

	const auto add_item = [&](const char* id, const char* label, std::function<void()> ask) {
		registration added = actions.add({ .id = id, .label = label, .menu_path = "File", .execute = no_args(std::move(ask)),
			.expose_as_tool = false, .category = cmd::agent_category::not_for_agents });
		if (added.active()) out.push_back(std::move(added));
	};
	add_item("localization.export_menu", "Export Translation CSV...", [menu] { menu->ask_export(); });
	add_item("localization.import_menu", "Import Translation CSV...", [menu] { menu->ask_import(); });
	return out;
}
