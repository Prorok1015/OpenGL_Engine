#include "edt_strings_exchange_commands.h"
#include "edt_strings_csv.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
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

	std::string utf8_of(const fs::path& path)
	{
		const std::u8string text = path.generic_u8string();
		return { text.begin(), text.end() };
	}

	fs::path path_of(std::string_view text)
	{
		return fs::path(std::u8string(text.begin(), text.end()));
	}

	// Empty, or why the tables of the project cannot be read.
	std::string read_project(const edt::strings_exchange_deps& deps, exchange::project_tables& out,
		std::vector<res::tag>& not_writable)
	{
		const res::tag manifest_tag{ std::string(loc::k_manifest) };
		if (!deps.resources.exists(manifest_tag)) return "the project has no res://locale/localization.desc";
		const auto manifest = deps.resources.require_sync<loc::localization_desc>(manifest_tag).get_sync();
		if (!manifest) return "res://locale/localization.desc did not load";
		out.base = manifest->base;
		const edt::desc_file_layout layout = deps.layout();
		for (const loc::localization_language& language : manifest->languages) {
			out.languages.push_back(language.code);
			for (const res::tag& tag : language.tables) {
				const edt::desc_file_read read = edt::read_desc_file(deps.resources, deps.descs, layout, tag);
				if (!read.error.empty()) return read.error;
				if (!read.top_layer || read.in_open_level) not_writable.push_back(tag);
				out.tables.push_back({ language.code, tag,
					std::string(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size()) });
			}
		}
		return {};
	}

	std::string read_file(const fs::path& path, std::string& out)
	{
		std::error_code ec;
		const std::uintmax_t size = fs::file_size(path, ec);
		if (ec) return std::format("{} cannot be read: {}", utf8_of(path), ec.message());
		if (size > edt::k_max_csv_bytes) return std::format("the file is larger than {} MiB", edt::k_max_csv_bytes / (1024 * 1024));
		std::ifstream in(path, std::ios::binary);
		out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		return in.bad() || out.size() != size ? std::format("{} cannot be read", utf8_of(path)) : std::string{};
	}

	std::string write_file(const fs::path& path, const std::string& text)
	{
		fs::path partial = path;
		partial += ".partial";
		std::error_code ec;
		{
			std::ofstream out(partial, std::ios::binary | std::ios::trunc);
			out.write(text.data(), static_cast<std::streamsize>(text.size()));
			if (!out.flush()) ec = std::make_error_code(std::errc::io_error);
		}
		if (!ec) fs::rename(partial, path, ec);
		if (!ec) return {};
		std::error_code ignored;
		fs::remove(partial, ignored);
		return std::format("{} could not be written: {}", utf8_of(path), ec.message());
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

	void tell_agent_action(const edt::strings_exchange_deps& deps, const cmd::call& call, std::string_view command,
		const std::string& target, std::size_t bytes)
	{
		if (call.from.kind != cmd::origin_kind::agent) return;
		deps.events.agent_action.emit(edt::agent_action_info{ std::string(command), target, bytes, call.from.session });
	}

	cmd::result export_strings(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		std::string error;
		const fs::path path = edt::csv_path(text_arg(call, "path"), deps.project_root(), call.from.kind != cmd::origin_kind::ui, error);
		if (!error.empty()) return cmd::result::failure(cmd::codes::invalid_args, std::move(error));
		std::error_code ec;
		if (fs::exists(path, ec) && !flag_arg(call, "overwrite")) {
			return cmd::result::failure(cmd::codes::invalid_args, std::format("{} exists: pass overwrite to replace it", utf8_of(path)));
		}
		exchange::project_tables project;
		std::vector<res::tag> not_writable;
		if (std::string why = read_project(deps, project, not_writable); !why.empty()) {
			return cmd::result::failure(cmd::codes::failed, std::move(why));
		}
		const exchange::export_result made = exchange::export_csv(project, text_arg(call, "language"));
		if (!made.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, made.error);
		if (std::string why = write_file(path, made.csv); !why.empty()) return cmd::result::failure(cmd::codes::failed, std::move(why));
		tell_agent_action(deps, call, "localization.export", utf8_of(path), made.csv.size());
		json::array formulas;
		for (std::size_t i = 0; i < made.formula_keys.size() && i < k_max_reported; ++i) formulas.emplace_back(made.formula_keys[i]);
		return cmd::result::success(json::object{ { "path", utf8_of(path) }, { "rows", made.rows }, { "formula_keys", std::move(formulas) } });
	}

	struct read_import
	{
		exchange::import_plan plan;
		std::vector<res::tag> not_writable;
		cmd::result refusal = cmd::result::success();
	};

	read_import plan_of(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		read_import out;
		const auto refuse = [&out](std::string code, std::string why) {
			out.refusal = cmd::result::failure(std::move(code), std::move(why));
		};
		std::string error;
		const fs::path path = edt::csv_path(text_arg(call, "path"), deps.project_root(), call.from.kind != cmd::origin_kind::ui, error);
		if (!error.empty()) {
			refuse(cmd::codes::invalid_args, std::move(error));
			return out;
		}
		std::string csv;
		if (std::string why = read_file(path, csv); !why.empty()) {
			refuse(cmd::codes::invalid_args, std::move(why));
			return out;
		}
		exchange::project_tables project;
		if (std::string why = read_project(deps, project, out.not_writable); !why.empty()) {
			refuse(cmd::codes::failed, std::move(why));
			return out;
		}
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

	json::object report_of(const exchange::import_plan& plan, bool written)
	{
		json::array files;
		for (const exchange::changed_table& table : plan.files) files.emplace_back(table.file.string());
		json::array issues;
		for (std::size_t i = 0; i < plan.issues.size() && i < k_max_reported; ++i) {
			const exchange::issue& found = plan.issues[i];
			issues.push_back(json::object{ { "what", found.what }, { "key", found.key }, { "form", found.form } });
		}
		return { { "language", plan.language }, { "changed_keys", plan.changed_keys }, { "files", std::move(files) },
			{ "issues", std::move(issues) }, { "issue_count", plan.issues.size() }, { "written", written } };
	}

	cmd::result import_strings(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		const read_import read = plan_of(deps, call);
		if (!read.refusal.ok) return read.refusal;
		if (flag_arg(call, "dry_run") || read.plan.files.empty()) return cmd::result::success(report_of(read.plan, false));
		if (const auto blocker = deps.layout().write_blocker) {
			if (std::optional<std::string> why = blocker()) return cmd::result::failure(cmd::codes::busy, std::move(*why));
		}
		std::size_t bytes = 0;
		const std::string failed = exchange::write_tables(read.plan, [&](const res::tag& file, const std::string& text) {
			const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
			if (!deps.resources.store_sync(file, std::vector<std::byte>(data, data + text.size()))) return false;
			deps.resources.signal_changed(file);
			bytes += text.size();
			return true;
		});
		if (!failed.empty()) return cmd::result::failure(cmd::codes::failed, failed);
		egLOG_INFO("editor", "localization.import: {} keys of '{}' written", read.plan.changed_keys, read.plan.language);
		tell_agent_action(deps, call, "localization.import", read.plan.language, bytes);
		return cmd::result::success(report_of(read.plan, true));
	}

	std::optional<std::string> describe_import(const edt::strings_exchange_deps& deps, const cmd::call& call)
	{
		const read_import read = plan_of(deps, call);
		if (!read.refusal.ok) return "This request will be refused: " + text_escape::escaped_text(read.refusal.error, k_shown_bytes);
		if (flag_arg(call, "dry_run")) return std::string{ "Only a report: nothing is written." };
		return std::format("Write {} strings of '{}' from a CSV into {} string tables of the project. The old strings are not kept.",
			read.plan.changed_keys, text_escape::escaped_text(read.plan.language, k_shown_bytes), read.plan.files.size());
	}

	std::string lines_of(const exchange::import_plan& plan)
	{
		std::string out;
		for (std::size_t i = 0; i < plan.issues.size() && i < k_shown_lines; ++i) {
			const exchange::issue& found = plan.issues[i];
			out += std::format("\n{}: {} {}", found.what, text_escape::escaped_text(found.key, k_shown_bytes),
				text_escape::escaped_text(found.form, k_shown_bytes));
		}
		if (plan.issues.size() > k_shown_lines) out += std::format("\n... and {} more", plan.issues.size() - k_shown_lines);
		return out;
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
			if (const std::string why = read_project(m_deps, project, not_writable); !why.empty()) return tell_error(why);
			std::vector<std::string> languages = project.languages;
			std::erase(languages, project.base);
			if (languages.empty()) return tell_error("the project has no language but the base one");
			m_deps.dialogs.choose("Export Translation CSV", "The language to translate:", languages,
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
					if (!fs::exists(path_of(path), ec)) return self->run_export(language, path, false);
					self->m_deps.dialogs.choose("Export Translation CSV", path + " exists.", { "Overwrite" },
						[self, language, path](std::optional<std::size_t> index) {
							if (index) self->run_export(language, path, true);
						});
				});
		}

		void run_export(const std::string& language, const std::string& path, bool overwrite)
		{
			const edt::action_result done = m_actions.invoke("localization.export",
				json::object{ { "language", language }, { "path", path }, { "overwrite", overwrite } });
			if (!done.ok) return tell_error(done.error);
			std::string text = "Exported to " + path;
			exchange::project_tables project;
			std::vector<res::tag> not_writable;
			if (read_project(m_deps, project, not_writable).empty()) {
				const std::vector<std::string> formulas = exchange::export_csv(project, language).formula_keys;
				if (!formulas.empty()) {
					text += "\nExcel reads these cells as formulas; do not let it change them:";
					for (std::size_t i = 0; i < formulas.size() && i < k_shown_lines; ++i) {
						text += "\n" + text_escape::escaped_text(formulas[i], k_shown_bytes);
					}
				}
			}
			m_deps.dialogs.message(edt::message_level::info, std::move(text));
		}

		void confirm_import(const std::string& path)
		{
			cmd::call call;
			call.args = json::object{ { "path", path } };
			const read_import read = plan_of(m_deps, call);
			if (!read.refusal.ok) return tell_error(read.refusal.error);
			const std::string report = lines_of(read.plan);
			if (read.plan.files.empty()) {
				m_deps.dialogs.message(edt::message_level::info, "Nothing to change." + report);
				return;
			}
			m_deps.dialogs.choose("Import Translation CSV",
				std::format("{} strings of '{}' change.{}", read.plan.changed_keys, read.plan.language, report), { "Import" },
				[self = shared_from_this(), path](std::optional<std::size_t> index) {
					if (!index) return;
					const edt::action_result done = self->m_actions.invoke("localization.import", json::object{ { "path", path } });
					if (!done.ok) self->tell_error(done.error);
				});
		}

		edt::action_registry& m_actions;
		edt::strings_exchange_deps m_deps;
	};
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
	if (!inside_project) return given.is_absolute() ? given : project_root / given;

	if (project_root.empty()) return refuse("no project is open");
	if (given.has_root_name() || given.has_root_directory() || std::ranges::find(given, fs::path("..")) != given.end()) {
		return refuse("the path must be relative to the project's folder and stay in it");
	}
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
	to_csv.args_schema = json::parse(R"({"type":"object","properties":{"language":{"type":"string","maxLength":15},
		"path":{"type":"string","maxLength":1024},"overwrite":{"type":"boolean"}},"required":["language","path"],"additionalProperties":false})");
	to_csv.result_schema = json::parse(R"({"type":"object","properties":{"path":{"type":"string"},"rows":{"type":"integer"},
		"formula_keys":{"type":"array","items":{"type":"string"}}},"required":["path","rows","formula_keys"],"additionalProperties":false})");
	to_csv.category = cmd::agent_category::scene_edit;
	to_csv.mutates = true;
	to_csv.invoke = [menu](const cmd::call& call) { return export_strings(menu->deps(), call); };
	add_command(std::move(to_csv));

	cmd::command_desc from_csv;
	from_csv.id = "localization.import";
	from_csv.summary = "Take the translations of a CSV that localization.export made: only the cells that differ are written, an empty "
		"cell or a missing row changes nothing. dry_run: the report without writing";
	from_csv.args_schema = json::parse(R"({"type":"object","properties":{"path":{"type":"string","maxLength":1024},
		"dry_run":{"type":"boolean"}},"required":["path"],"additionalProperties":false})");
	from_csv.result_schema = json::parse(R"({"type":"object","properties":{"language":{"type":"string"},"changed_keys":{"type":"integer"},
		"files":{"type":"array","items":{"type":"string"}},"issues":{"type":"array","items":{"type":"object"}},"issue_count":{"type":"integer"},
		"written":{"type":"boolean"}},"required":["language","changed_keys","files","issues","issue_count","written"],"additionalProperties":false})");
	from_csv.category = cmd::agent_category::scene_edit;
	from_csv.mutates = true;
	from_csv.destructive = true;
	from_csv.risk = cmd::danger::confirm;
	from_csv.describe = [menu](const cmd::call& call) { return describe_import(menu->deps(), call); };
	from_csv.invoke = [menu](const cmd::call& call) { return import_strings(menu->deps(), call); };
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
