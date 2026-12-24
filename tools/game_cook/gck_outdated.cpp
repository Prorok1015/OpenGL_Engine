#include "gck_outdated.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/project/prj_project.h>
#include <snk/project_migration/pmg_apply.h>
#include <snk/project_migration/pmg_command.h>
#include <snk/resource/res_pack.h>
#include <boost/json.hpp>
#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
namespace json = boost::json;

namespace
{
	constexpr std::string_view k_staging_mark = "made-by-cook";
	// Bounds a link that leads to a folder above itself.
	constexpr int k_max_folder_depth = 64;

	std::string read_text(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// Removes the staging folder however the cook ends.
	struct staging_folder
	{
		fs::path path;
		~staging_folder()
		{
			std::error_code ec;
			fs::remove_all(path, ec);
			if (ec) egLOG_WARN("project/package", "cannot remove '{}': {}", fs_paths::utf8_of(path), ec.message());
		}
	};

	class copy_cook
	{
	public:
		copy_cook(const gck::cook_request& request, const gck::cook_context& context) : m_request(request), m_context(context)
		{
			m_report.engine = prj::to_string(prj::current_engine_version());
		}

		gck::cook_report run()
		{
			const auto started = std::chrono::steady_clock::now();
			try {
				cook_copy();
			} catch (const std::exception& e) {
				fail(std::format("the cook stopped: {}", e.what()));
			}
			if (m_context.stop.stop_requested() && m_report.status != gck::cook_status::ok) {
				m_report.status = gck::cook_status::cancelled;
			}
			m_report.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
			return std::move(m_report);
		}

	private:
		void fail(std::string message, gck::problem_kind kind = gck::problem_kind::project)
		{
			m_report.status = gck::cook_status::failed;
			m_report.pack_size = 0;
			m_report.problems.push_back({ gck::severity::error, kind, {}, {}, std::move(message), {} });
		}

		bool stopped() const { return m_context.stop.stop_requested(); }

		void cook_copy()
		{
			if (!m_context.run_editor) {
				fail("cooking outdated data needs the editor, and this caller gives no way to run it");
				return;
			}
			const prj::open_result opened = prj::open_project(m_request.project);
			if (!opened.context) {
				fail(opened.error);
				return;
			}
			m_report.project = opened.context->data.name;
			m_report.project_engine = prj::to_string(opened.context->data.engine);
			const fs::path staging = m_request.staging.empty() ? m_request.output.parent_path() / ".staging" : m_request.staging;
			for (const fs::path& written : { m_request.output, staging }) {
				if (std::string why = gck::place_problem(written, opened.context->content_roots, m_request.engine_resources); !why.empty()) {
					fail(std::move(why));
					return;
				}
			}
			if (const auto unfinished = prj::migration::unfinished_migrations(opened.context->root); !unfinished.empty()) {
				fail(std::format("the migration '{}' of the project is not finished: roll it back first", unfinished.front()));
				return;
			}
			if (!prepare(staging)) return;
			const staging_folder cleanup{ staging };
			const fs::path copy = staging / "project";
			copy_project(*opened.context, copy);
			if (m_report.status == gck::cook_status::failed && !m_report.problems.empty()) return;
			if (stopped()) return;
			if (!migrate(copy)) return;
			if (stopped()) return;
			cook_in(copy, staging / "out");
		}

		bool prepare(const fs::path& staging)
		{
			std::error_code ec;
			if (fs::exists(staging, ec) && !fs::is_regular_file(staging / k_staging_mark, ec)
				&& !(fs::is_directory(staging, ec) && fs::is_empty(staging, ec))) {
				fail(std::format("'{}' is not a folder a cook made: it is left as it is", fs_paths::utf8_of(staging)));
				return false;
			}
			fs::remove_all(staging, ec);
			if (!ec) fs::create_directories(staging, ec);
			if (ec) {
				fail(std::format("'{}' cannot be emptied: {}", fs_paths::utf8_of(staging), ec.message()));
				return false;
			}
			std::ofstream mark(staging / k_staging_mark);
			return true;
		}

		// What the editor needs to open the copy: the manifest, the content and the built modules.
		void copy_project(const prj::project_context& project, const fs::path& to)
		{
			std::error_code ec;
			fs::create_directories(to, ec);
			copy_file(project.root, project.manifest_file, to);
			for (const fs::path& content : project.content_roots) copy_tree(project.root, content, to);
			copy_tree(project.root, project.build_dir() / "bin", to);
		}

		void copy_tree(const fs::path& root, const fs::path& folder, const fs::path& to)
		{
			std::error_code ec;
			if (!fs::exists(folder, ec)) return;
			if (!inside(root, folder)) return;
			fs::recursive_directory_iterator it(folder, fs::directory_options::follow_directory_symlink, ec), end;
			for (; !ec && it != end && !stopped(); it.increment(ec)) {
				const fs::path& path = it->path();
				if (it->is_symlink(ec) && !inside(root, path)) {
					if (it->is_directory(ec)) it.disable_recursion_pending();
					continue;
				}
				if (it.depth() > k_max_folder_depth) {
					fail(std::format("'{}': folders are nested too deep, or a link leads back into them", fs_paths::utf8_of(path)));
					return;
				}
				if (it->is_regular_file(ec)) copy_file(root, path, to);
			}
			if (ec) fail(std::format("'{}' cannot be read: {}", fs_paths::utf8_of(folder), ec.message()));
		}

		// A link out of the project would make the copy share a file with it, or take one that is not the project's.
		bool inside(const fs::path& root, const fs::path& path)
		{
			std::error_code ec;
			const fs::path real_root = fs::canonical(root, ec);
			const fs::path real = ec ? fs::path{} : fs::canonical(path, ec);
			if (!ec && (real == real_root || fs_paths::is_inside(real_root, real))) return true;
			fail(std::format("'{}' is a link that leads out of the project: it is not copied", fs_paths::utf8_of(path)));
			return false;
		}

		void copy_file(const fs::path& root, const fs::path& file, const fs::path& to)
		{
			const fs::path target = to / file.lexically_relative(root);
			std::error_code ec;
			fs::create_directories(target.parent_path(), ec);
			if (!ec) fs::copy_file(file, target, fs::copy_options::overwrite_existing, ec);
			if (ec) fail(std::format("'{}' cannot be copied: {}", fs_paths::utf8_of(file), ec.message()));
		}

		bool migrate(const fs::path& copy)
		{
			const int code = m_context.run_editor({ "--project", fs_paths::utf8_of(copy), "--migrate" }, m_context.stop);
			if (stopped()) return false;
			// Partial: the files left as they are are named by the cook of the copy.
			if (code != prj::migration::k_exit_done && code != prj::migration::k_exit_partial) {
				fail(std::format("the copy of the project was not migrated (exit code {}): see the log", code), gck::problem_kind::outdated);
				return false;
			}
			return true;
		}

		// The paths the journals of the copy name: the copy starts without any.
		static std::vector<std::string> migrated_files(const fs::path& copy)
		{
			std::vector<std::string> out;
			for (const auto& migration : prj::migration::migration_folders(copy)) {
				const fs::path journal = copy / ".snk" / "migrations" / fs_paths::path_from_utf8(migration.id) / "report.json";
				boost::system::error_code error;
				const json::value document = json::parse(read_text(journal), error);
				const json::object* root = error ? nullptr : document.if_object();
				prj::migration::journal_paths paths;
				if (root && !prj::migration::parse_journal_paths(*root, paths)) {
					out.insert(out.end(), paths.files.begin(), paths.files.end());
					out.insert(out.end(), paths.created.begin(), paths.created.end());
				}
			}
			return out;
		}

		void cook_in(const fs::path& copy, const fs::path& out)
		{
			const int code = m_context.run_editor({ "--project", fs_paths::utf8_of(copy), "--package", "--cook-only",
				"--output", fs_paths::utf8_of(out) }, m_context.stop);
			if (stopped()) return;
			std::optional<gck::cook_report> report = gck::report_from_json(read_text(out / "report.json"));
			if (!report) {
				fail(std::format("the cook of the migrated copy wrote no report (exit code {}): see the log", code));
				return;
			}
			m_report = std::move(*report);
			m_report.migrated = migrated_files(copy);
			if (m_report.status == gck::cook_status::ok) take_pack(out);
		}

		void take_pack(const fs::path& out)
		{
			std::error_code ec;
			for (fs::directory_iterator it(out, ec), end; !ec && it != end; it.increment(ec)) {
				if (it->path().extension() != fs_paths::path_from_utf8(res::k_pack_extension)) continue;
				fs::rename(it->path(), m_request.output, ec);
				if (ec) fail(std::format("the pack cannot be put at '{}': {}", fs_paths::utf8_of(m_request.output), ec.message()),
					gck::problem_kind::output);
				return;
			}
			fail("the cook of the migrated copy wrote no pack", gck::problem_kind::output);
		}

		const gck::cook_request& m_request;
		const gck::cook_context& m_context;
		gck::cook_report m_report;
	};
}

gck::cook_report gck::cook_migrated_copy(const cook_request& request, const cook_context& context)
{
	return copy_cook{ request, context }.run();
}
