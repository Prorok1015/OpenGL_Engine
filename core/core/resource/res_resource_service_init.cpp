#include <snk/resource/res_resource_service_init.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_pack.h>
#include <snk/resource/res_shipping_dirs.h>
#include <snk/config/cfg_variables.h>
#include <snk/common/fs_paths.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/project/prj_project.h>
#include <snk/project/prj_link_check.h>
#include <snk/common/logger/engine_log.h>
#include <filesystem>
#include <format>
#include <memory>
#include <system_error>
#include <utility>

// user:// of a read-only project (res/read_only_project) instead of the player's data folder: CI, a portable build.
CFG_VAR_DEF_PATH(cfg_res_user_path, "resource/user_path", "");

namespace {
	using scratch_folder = core::res::run_scratch_folder;

	void create_folder(const prj::project_context& project, const std::filesystem::path& dir)
	{
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		if (ec) {
			throw prj::project_error(std::format("project '{}': cannot create '{}': {}", project.data.name,
				fs_paths::utf8_of(dir), ec.message()));
		}
	}

	// A shipped game (#593): nothing is created or written in the project; user:// and memory:// live outside it.
	// `pack`: res:// and engine:// come from it (EPIC-71) and the project has no folders; null: from the folders.
	void mount_read_only_project(ds::app_data_storage& data, const prj::project_context& project,
		const std::filesystem::path& engine_base, const std::shared_ptr<const ::res::pack_file>& pack)
	{
		std::filesystem::path user_dir = cfg_res_user_path->empty()
			? core::res::player_data_dir(project.data.name)
			: std::filesystem::absolute(*cfg_res_user_path);
		if (user_dir.empty()) {
			throw prj::project_error(std::format("project '{}': no folder for user:// (LOCALAPPDATA, XDG_DATA_HOME and HOME "
				"are not set); set resource/user_path", project.data.name));
		}
		if (const std::size_t stale = core::res::remove_stale_scratch_dirs(project.data.name); stale > 0) {
			egLOG_INFO("resource", "removed {} scratch folder(s) of ended runs", stale);
		}
		create_folder(project, user_dir);
		const core::res::scratch_folder_result scratch_dir = core::res::make_scratch_dir(project.data.name);
		if (scratch_dir.path.empty()) {
			throw prj::project_error(std::format("project '{}': no folder for memory://: {}", project.data.name, scratch_dir.error));
		}
		const std::filesystem::path& scratch = scratch_dir.path;
		data.construct<scratch_folder>(scratch);
		if (pack) {
			::res::mount_table writable{
				::res::mount{ ::res::tag::memory, { scratch }, ::res::mount_access::read_write },
				::res::mount{ ::res::tag::user, { user_dir }, ::res::mount_access::read_write } };
			auto& resources = data.construct<::res::resource_system>(std::ref(data.require<ds::task_system>()), std::move(writable));
			::res::mount_pack(resources, pack);
		} else {
			data.construct<::res::resource_system>(std::ref(data.require<ds::task_system>()),
				::res::resource_system::shipping_mount_table(engine_base, project.content_roots, user_dir, scratch));
		}
		egLOG_INFO("resource", "project '{}' mounted read-only; user:// in {}", project.data.name, fs_paths::utf8_of(user_dir));
	}
}

void core::res::resource_init(ds::app_data_storage& data)
{
	auto& tasks = data.require<ds::task_system>();
	if (!::res::resource_system::watches_files()) {
		egLOG_INFO("resource", "file watching is off (res/watch_files)");
	}
	if (data.has_value<prj::project_context>()) {
		const auto& project = data.require<prj::project_context>();
		if (data.has_value<::res::mounted_pack>()) {
			mount_read_only_project(data, project, {}, data.require<::res::mounted_pack>().file);
			data.construct<::res::save_service>(std::ref(tasks), std::ref(data.require<::res::resource_system>()));
			return;
		}
		const auto engine_base = ::res::resource_system::configured_engine_base();
		std::error_code ec;
		if (!engine_base.empty() && !std::filesystem::is_directory(engine_base, ec)) {
			throw prj::project_error(std::format("project '{}': the engine resources '{}' (resource/base_path) are not a directory",
				project.data.name, engine_base.string()));
		}
		if (engine_base.empty()) {
			egLOG_WARN("resource", "resource/base_path is not set: res:// has no engine layer and engine:// is not mounted, so the UI font and the shaders of the render passes are read from the project's res://");
		}

		// The directories may have changed since the project was opened: nothing outside it gets mounted. Checked
		// before the writable folders are created (a symlinked .cache must not get folders made through it) and after.
		const auto verify = [&project, &engine_base] {
			if (auto problem = prj::verify_project_mounts(project, engine_base)) {
				throw prj::project_error(std::format("project '{}': {}", project.data.name, *problem));
			}
		};
		// The asset journal, the module copies and the rest write below .cache with plain file calls: one link anywhere
		// in it, shipped with the project, would take those writes along (#1241). Walked once, after the last check of
		// the folders above; a link made there during the session is not seen (#1294).
		const auto refuse_cache_links = [&project] {
			if (auto problem = prj::link_below(project.cache_dir())) {
				throw prj::project_error(std::format("project '{}': {}", project.data.name, *problem));
			}
		};
		// .snk holds the agent token, the connection file, the policy and the migration journals: a link anywhere in it, shipped
		// with the project, would take those writes along (#1300). Everything but the copies in `migrations/<id>/backup` is walked
		// (they are the project's own files, many, and no path of .snk reads through them); the walk is bounded like .cache's.
		const auto refuse_snk_links = [&project] {
			prj::link_walk_options options;
			options.what = "the project's .snk folder";
			options.skip_folder = prj::is_migration_backup_folder;
			if (auto problem = prj::link_below(project.snk_dir(), options)) {
				throw prj::project_error(std::format("project '{}': {}", project.data.name, *problem));
			}
		};
		verify();
		if (::res::resource_system::read_only_project()) {
			refuse_cache_links();
			refuse_snk_links();
			mount_read_only_project(data, project, engine_base, nullptr);
			data.construct<::res::save_service>(std::ref(tasks), std::ref(data.require<::res::resource_system>()));
			return;
		}
		for (const auto& dir : project.writable_dirs()) {
			std::filesystem::create_directories(dir, ec);
			if (ec) {
				throw prj::project_error(std::format("project '{}': cannot create '{}': {}", project.data.name, dir.string(), ec.message()));
			}
		}
		verify();
		refuse_cache_links();
		refuse_snk_links();

		std::filesystem::path code_dir = project.code_dir();
		if (!std::filesystem::is_directory(code_dir, ec)) {
			code_dir.clear();
		}
		data.construct<::res::resource_system>(std::ref(tasks),
			::res::resource_system::project_mount_table(engine_base, project.content_roots, project.cache_dir(),
				project.user_profile_dir(), code_dir));
		data.construct<::res::save_service>(std::ref(tasks), std::ref(data.require<::res::resource_system>()));
		return;
	}
	data.construct<::res::resource_system>(std::ref(tasks));
	data.construct<::res::save_service>(std::ref(tasks), std::ref(data.require<::res::resource_system>()));
}

void core::res::remove_left_scratch_folders(ds::app_data_storage& data)
{
	if (!data.has_value<left_scratch_folders>()) return;
	for (const std::filesystem::path& folder : data.require<left_scratch_folders>().paths) {
		if (const std::string problem = remove_scratch_dir(folder); !problem.empty()) {
			egLOG_WARN("resource", "cannot remove the scratch folder '{}': {}", fs_paths::utf8_of(folder), problem);
		}
	}
	data.destruct<left_scratch_folders>();
}

void core::res::resource_term(ds::app_data_storage& data)
{
	// Waits for the writes still queued: before the resources it reads user:// from.
	if (data.has_value<::res::save_service>()) {
		data.destruct<::res::save_service>();
	}
	data.destruct<::res::resource_system>();
	remove_left_scratch_folders(data);
	if (data.has_value<scratch_folder>()) {
		if (const std::string problem = remove_scratch_dir(data.require<scratch_folder>().path); !problem.empty()) {
			egLOG_WARN("resource", "cannot remove the scratch folder '{}': {}", fs_paths::utf8_of(data.require<scratch_folder>().path),
				problem);
		}
		data.destruct<scratch_folder>();
	}
}