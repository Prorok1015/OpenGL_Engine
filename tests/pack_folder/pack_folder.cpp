#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/project/prj_project.h>
#include <snk/project/prj_version.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_pack_writer.h>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// test_pack_folder <project folder> <engine resources> <pack>: every file of both, no dependency walk and no checks.
namespace {

namespace fs = std::filesystem;

constexpr std::string_view k_sidecar = ".resource";

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		throw std::runtime_error(std::format("cannot read '{}'", fs_paths::utf8_of(path)));
	}
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

// Path below the root -> file, sorted, so the pack does not depend on the order of the folder.
std::map<std::string, fs::path> files_below(const fs::path& root)
{
	std::map<std::string, fs::path> files;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_regular_file() && entry.path().extension() != k_sidecar) {
			files.emplace(fs_paths::generic_utf8_of(entry.path().lexically_relative(root)), entry.path());
		}
	}
	return files;
}

std::optional<res::asset_id> id_of(const fs::path& file)
{
	fs::path sidecar = file;
	sidecar += k_sidecar;
	if (!fs::exists(sidecar)) {
		return std::nullopt;
	}
	const res::asset_meta_result read = res::read_asset_meta(read_file(sidecar));
	if (!read) {
		throw std::runtime_error(std::format("'{}': {}", fs_paths::utf8_of(sidecar), read.error.message));
	}
	return read.meta->guid;
}

void require_ok(const std::string& error)
{
	if (!error.empty()) {
		throw std::runtime_error(error);
	}
}

void pack(const fs::path& project_dir, const fs::path& engine_dir, const fs::path& target)
{
	const prj::open_result project = prj::open_project(project_dir);
	require_ok(project.error);

	const std::map<std::string, fs::path> engine = files_below(engine_dir);
	std::map<std::string, fs::path> merged;
	for (const fs::path& root : project.context->content_roots) {
		merged.merge(files_below(root));
	}

	res::pack_writer writer(target);
	const auto add = [&writer](const fs::path& file, std::vector<std::string> paths) {
		res::pack_entry entry;
		entry.id = id_of(file);
		entry.paths = std::move(paths);
		entry.type = "file";
		const std::string content = read_file(file);
		require_ok(writer.add(std::move(entry), std::as_bytes(std::span{ content })));
	};
	for (const auto& [name, file] : merged) {
		add(file, { "res://" + name });
	}
	for (const auto& [name, file] : engine) {
		std::vector<std::string> paths{ "engine://" + name };
		if (!merged.contains(name)) {
			paths.push_back("res://" + name);
		}
		add(file, std::move(paths));
	}
	require_ok(writer.finish(prj::to_string(prj::current_engine_version()), read_file(project.context->manifest_file)));
}

}

int main(int argc, char* argv[])
{
	engine::init_logger(engine::console_target::stderr_);
	if (argc != 4) {
		egLOG_ERROR("pack", "usage: test_pack_folder <project folder> <engine resources> <pack>");
		return 2;
	}
	try {
		pack(argv[1], argv[2], argv[3]);
	} catch (const std::exception& e) {
		egLOG_ERROR("pack", "{}", e.what());
		return 1;
	}
	return 0;
}
