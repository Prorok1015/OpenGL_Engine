#include <snk/project/prj_project.h>
#include <snk/common/fs_paths.h>
#include <snk/project/prj_code.h>
#include <snk/project/prj_packed_project.h>
#include <snk/project/prj_link_check.h>
#include <snk/platform/plt_link_check.h>
#include <algorithm>
#include <cstdint>
#include <format>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
using fs_paths::is_inside;

prj::open_result prj::open_project(const fs::path& path)
{
	open_result result;

	std::error_code ec;
	const fs::path absolute = fs::absolute(path, ec);
	if (ec) {
		result.error = std::format("cannot resolve project path '{}': {}", fs_paths::utf8_of(path), ec.message());
		return result;
	}
	const fs::path manifest_file = fs::is_directory(absolute, ec) ? absolute / k_manifest_file_name : absolute;

	auto loaded = load_manifest(manifest_file);
	if (!loaded.data) {
		result.error = std::format("cannot open project '{}': {}", fs_paths::utf8_of(manifest_file),
			loaded.error ? to_string(*loaded.error) : std::string{ "unknown error" });
		return result;
	}

	project_context context;
	context.root = fs::canonical(manifest_file.parent_path(), ec);
	if (ec) {
		result.error = std::format("cannot resolve project directory '{}': {}", fs_paths::utf8_of(manifest_file.parent_path()), ec.message());
		return result;
	}
	context.manifest_file = context.root / manifest_file.filename();
	context.data = std::move(*loaded.data);
	context.prefab_limits = loaded.prefab_limits;
	context.default_pipeline = std::move(loaded.default_pipeline);
	context.bloom = loaded.bloom;
	context.first_picture_wait = loaded.first_picture_wait;
	context.game_version = std::move(loaded.game_version);
	context.engine_match = compare_engine_versions(context.data.engine, current_engine_version());

	for (const auto& rel : context.data.content_roots) {
		context.content_roots.push_back((context.root / rel).lexically_normal());
	}
	if (auto problem = verify_project_mounts(context)) {
		result.error = std::format("project '{}': {}", context.data.name, *problem);
		return result;
	}
	for (auto& content_root : context.content_roots) {
		content_root = fs::canonical(content_root, ec);
	}

	result.context = std::move(context);
	return result;
}

prj::open_result prj::open_packed_project(std::string_view manifest_json, const fs::path& pack)
{
	open_result result;
	manifest_result parsed = parse_manifest(manifest_json);
	if (!parsed.data) {
		result.error = std::format("the project in '{}' cannot be read: {}", fs_paths::utf8_of(pack),
			parsed.error ? to_string(*parsed.error) : std::string{ "unknown error" });
		return result;
	}
	project_context context;
	std::error_code ec;
	const fs::path absolute = fs::absolute(pack, ec);
	context.manifest_file = ec ? pack : absolute.lexically_normal();
	context.root = context.manifest_file.parent_path();
	context.data = std::move(*parsed.data);
	context.prefab_limits = parsed.prefab_limits;
	context.default_pipeline = std::move(parsed.default_pipeline);
	context.bloom = parsed.bloom;
	context.first_picture_wait = parsed.first_picture_wait;
	context.game_version = std::move(parsed.game_version);
	context.engine_match = compare_engine_versions(context.data.engine, current_engine_version());
	result.context = std::move(context);
	return result;
}

int prj::exit_code_for(const held_project& project)
{
	switch (project.answer) {
	case held_project::decision::continue_without_project: return 0;
	case held_project::decision::no_project: return k_exit_project_error;
	case held_project::decision::none:
	case held_project::decision::quit: break;
	}
	return k_exit_engine_version;
}

bool prj::refuse_without_asking(version_action action, bool non_interactive)
{
	const bool held = action == version_action::ask_open_or_quit || action == version_action::refuse;
	return held && non_interactive;
}

namespace {

	std::string folded(std::string_view text)
	{
		std::string out{ text };
		for (char& ch : out) {
			if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
		}
		return out;
	}

	// `candidate` is `dir` or lies in it: by its parts, with letter case folded below the project `root` only (above it a
	// case-sensitive file system may hold two folders that differ in case), and, where `dir` exists, by fs::equivalent of
	// `dir` and each folder from `candidate` up (another spelling of the same folder: .SNK, a short 8.3 name).
	bool lies_in(const fs::path& dir, const fs::path& candidate, const fs::path& root)
	{
		if (is_inside(root, dir) && is_inside(root, candidate)) {
			const fs::path below = dir.lexically_relative(root);
			if (below == "." || fs_paths::is_inside_any_case(below, candidate.lexically_relative(root))) {
				return true;
			}
		} else if (is_inside(dir, candidate)) {
			return true;
		}
		std::error_code ec;
		if (!fs::exists(dir, ec)) {
			return false;
		}
		for (fs::path at = candidate; !at.empty(); at = at.parent_path()) {
			if (fs::exists(at, ec) && fs::equivalent(dir, at, ec)) {
				return true;
			}
			if (at == at.parent_path()) {
				break;
			}
		}
		return false;
	}

	bool overlap(const fs::path& a, const fs::path& b, const fs::path& root)
	{
		return lies_in(a, b, root) || lies_in(b, a, root);
	}

	// A name read from the disk, fit for a message: control characters are shown as '?'.
	std::string printable(std::string text)
	{
		for (char& ch : text) {
			if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) ch = '?';
		}
		return text;
	}

	// The private dirs as children of the canonical root: project.root may be spelled otherwise.
	std::vector<fs::path> real_private_dirs(const prj::project_context& project, const fs::path& root)
	{
		std::vector<fs::path> out;
		for (const auto& dir : project.private_dirs()) {
			out.push_back(root / dir.filename());
		}
		return out;
	}

	// `path` as the person wrote it, without the \\?\ prefix of platform::beneath::long_path.
	std::string shown(const fs::path& path)
	{
		std::string text = fs_paths::generic_utf8_of(path);
		if (text.starts_with("//?/UNC/")) {
			return "//" + text.substr(8);
		}
		return text.starts_with("//?/") ? text.substr(4) : text;
	}

	// A symlink or a junction: a link whose target std::filesystem can read. Any other link (another name surrogate) has
	// a target only its file system filter knows.
	bool is_symlink_or_junction(const fs::path& path)
	{
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(path, ec);
		if (ec) {
			return false;
		}
#ifdef _MSC_VER
		if (status.type() == fs::file_type::junction) {
			return true;
		}
#endif
		return fs::is_symlink(status);
	}

	enum class entry_check : std::uint8_t { missing, link, other, unreadable };

	// A symlink, a junction or any other entry that redirects its name (#1295: on Windows by its reparse tag, which
	// std::filesystem reports for symlinks and junctions alone). An entry that cannot be inspected is `unreadable`, and
	// every caller refuses it: the check fails closed.
	entry_check check_entry(const fs::path& path, std::error_code& ec)
	{
		const auto entry = platform::beneath::link_entry_at(path, ec);
		if (ec) {
			return entry_check::unreadable;
		}
		if (!entry) {
			return entry_check::missing;
		}
		return *entry == platform::beneath::link_entry::link ? entry_check::link : entry_check::other;
	}

	// A link at code/ (a symlink or a junction) would send every code:// write wherever it leads.
	std::optional<std::string> verify_code_dir(const prj::project_context& project, const fs::path& root,
		const std::vector<fs::path>& content_roots)
	{
		std::error_code ec;
		const fs::path dir = project.code_dir();
		switch (check_entry(dir, ec)) {
		case entry_check::missing:
			return std::nullopt;
		case entry_check::unreadable:
			return std::format("'{}' cannot be checked: {}", fs_paths::generic_utf8_of(dir), ec.message());
		case entry_check::link:
			return std::format("'{}' is a link or an unsupported entry (a symlink, a junction or another reparse "
				"point): replace it with a real folder and open the project again", fs_paths::generic_utf8_of(dir));
		case entry_check::other:
			break;
		}
		const auto status = fs::symlink_status(dir, ec);
		if (ec) {
			return std::format("'{}' cannot be checked: {}", fs_paths::generic_utf8_of(dir), ec.message());
		}
		if (!fs::is_directory(status)) {
			return std::format("'{}' is not a directory", fs_paths::generic_utf8_of(dir));
		}
		const fs::path real = fs::canonical(dir, ec);
		if (ec || !is_inside(root, real)) {
			return std::format("'{}' leads outside the project", fs_paths::generic_utf8_of(dir));
		}
		for (const auto& content_root : content_roots) {
			if (overlap(content_root, real, root)) {
				return std::format("the code folder '{}' overlaps the content root '{}': res:// would serve code or code:// assets",
					fs_paths::generic_utf8_of(dir), fs_paths::generic_utf8_of(content_root));
			}
		}
		for (const auto& private_dir : real_private_dirs(project, root)) {
			if (overlap(private_dir, real, root)) {
				return std::format("the code folder '{}' overlaps the project's private folder '{}'", fs_paths::generic_utf8_of(dir),
					fs_paths::generic_utf8_of(private_dir));
			}
		}
		return std::nullopt;
	}

}

std::optional<std::string> prj::verify_project_mounts(const project_context& project, const fs::path& engine_base)
{
	std::error_code ec;
	const fs::path root = fs::canonical(project.root, ec);
	if (ec) {
		return std::format("project directory '{}' cannot be resolved: {}", fs_paths::utf8_of(project.root), ec.message());
	}

	// The manifest already refused "..", absolute paths, drives and device names; canonical() also catches a
	// symlink that leads out of the project, which a resolver rooted at the content root would then follow.
	std::vector<fs::path> roots;
	for (const auto& dir : project.content_roots) {
		const fs::path content_root = fs::canonical(dir, ec);
		if (ec || !fs::is_directory(content_root, ec)) {
			return std::format("content root '{}' is not a directory", fs_paths::generic_utf8_of(dir));
		}
		if (!is_inside(root, content_root)) {
			return std::format("content root '{}' leads outside the project", fs_paths::generic_utf8_of(dir));
		}
		// The real path, symlinks resolved, by the rule the manifest checks the written one with: a link to .git too.
		const std::string real_relative = printable(fs_paths::generic_utf8_of(content_root.lexically_relative(root)));
		if (const auto problem = content_root_error(real_relative)) {
			const std::string written = printable(fs_paths::generic_utf8_of(dir.lexically_relative(project.root)));
			return written == real_relative ? *problem : std::format("{} (content root '{}' leads there)", *problem, written);
		}
		// One file would be reachable under two tags, and a store through the outer root would land in the inner one. The
		// manifest already refuses roots whose paths overlap (#856); here a link may join two that do not.
		for (const auto& other : roots) {
			if (overlap(other, content_root, root)) {
				return std::format("content roots '{}' and '{}' overlap", fs_paths::generic_utf8_of(other), fs_paths::generic_utf8_of(content_root));
			}
		}
		roots.push_back(content_root);
	}

	// A content root over the engine's resources would make res:// stores write into the engine.
	if (!engine_base.empty()) {
		const fs::path base = fs::weakly_canonical(engine_base, ec);
		if (ec) {
			return std::format("engine resources '{}' cannot be resolved: {}", fs_paths::utf8_of(engine_base), ec.message());
		}
		for (const auto& content_root : roots) {
			if (overlap(base, content_root, root)) {
				return std::format("content root '{}' overlaps the engine resources '{}'", fs_paths::generic_utf8_of(content_root),
					fs_paths::generic_utf8_of(base));
			}
		}
	}

	for (const auto& dir : real_private_dirs(project, root)) {
		for (const auto& content_root : roots) {
			if (overlap(dir, content_root, root)) {
				return std::format("content root '{}' overlaps the project's private folder '{}'", fs_paths::generic_utf8_of(content_root),
					fs_paths::generic_utf8_of(dir));
			}
		}
	}

	// A project that ships .cache (or a folder in it) as a link would send every memory:// write elsewhere; a linked
	// .snk would put the agent token elsewhere.
	auto real_dirs = project.writable_dirs();
	real_dirs.push_back(project.snk_dir());
	for (const auto& dir : real_dirs) {
		switch (check_entry(dir, ec)) {
		case entry_check::missing:
			continue;
		case entry_check::unreadable:
			return std::format("'{}' cannot be checked: {}", fs_paths::generic_utf8_of(dir), ec.message());
		case entry_check::link:
			return std::format("'{}' is a link or an unsupported entry (a symlink, a junction or another reparse "
				"point): remove it and open the project again; the project's own folders must be real folders",
				fs_paths::generic_utf8_of(dir));
		case entry_check::other:
			break;
		}
		const auto status = fs::symlink_status(dir, ec);
		if (ec) {
			return std::format("'{}' cannot be checked: {}", fs_paths::generic_utf8_of(dir), ec.message());
		}
		if (!fs::is_directory(status)) {
			return std::format("'{}' is not a directory", fs_paths::generic_utf8_of(dir));
		}
		const fs::path real = fs::canonical(dir, ec);
		if (ec || !is_inside(root, real)) {
			return std::format("'{}' leads outside the project", fs_paths::generic_utf8_of(dir));
		}
	}

	if (const auto problem = verify_code_dir(project, root, roots)) {
		return problem;
	}
	return std::nullopt;
}

std::optional<std::string> prj::link_below(const fs::path& dir, std::size_t max_entries)
{
	link_walk_options options;
	options.max_entries = max_entries;
	return link_below(dir, options);
}

std::optional<std::string> prj::link_below(const fs::path& dir, const link_walk_options& options)
{
	std::error_code ec;
	const auto unreadable = [&dir](const std::error_code& error) {
		return std::format("'{}' cannot be checked for links: {}; the project is not opened",
			fs_paths::generic_utf8_of(dir), error.message());
	};
	switch (check_entry(dir, ec)) {
	case entry_check::missing:
		return std::nullopt;
	case entry_check::unreadable:
		return unreadable(ec);
	case entry_check::link:
		return std::format("'{}' is a link or an unsupported entry (a symlink, a junction or another reparse point): "
			"remove it and open the project again", fs_paths::generic_utf8_of(dir));
	case entry_check::other:
		break;
	}
	// directory_options::none: a link is reported, never entered. Walked in its long form, so an entry past MAX_PATH is
	// reached and checked like any other.
	const fs::path walked = platform::beneath::long_path(dir);
	fs::recursive_directory_iterator it(walked, fs::directory_options::none, ec);
	if (ec) {
		return unreadable(ec);
	}
	std::size_t entries = 0;
	for (const fs::recursive_directory_iterator end{}; it != end; it.increment(ec)) {
		if (ec) {
			return unreadable(ec);
		}
		if (++entries > options.max_entries) {
			return std::format("'{}' holds more than {} entries, so it was not checked for links to the end; the "
				"project is not opened: empty that folder (it is {}) and open the project again",
				fs_paths::generic_utf8_of(dir), options.max_entries, options.what);
		}
		const entry_check entry = check_entry(it->path(), ec);
		if (entry == entry_check::unreadable) {
			return unreadable(ec);
		}
		if (entry == entry_check::missing) {
			// The walk listed it: an entry the check cannot reach again is not taken for a plain one.
			return std::format("'{}' in {} cannot be reached to be checked for links; the project is not opened: remove "
				"it and open the project again", shown(it->path()), options.what);
		}
		if (entry == entry_check::link) {
			// Whatever the caller does next, a link is never walked into.
			it.disable_recursion_pending();
			return std::format("'{}' is a link or an unsupported entry (a symlink, a junction or another reparse point) "
				"in {}: remove it and open the project again", shown(it->path()), options.what);
		}
		if (options.skip_folder && it->is_directory(ec) && !ec
			&& options.skip_folder(fs_paths::generic_utf8_of(it->path().lexically_relative(walked)))) {
			it.disable_recursion_pending();
		}
	}
	if (ec) {
		return unreadable(ec);
	}
	return std::nullopt;
}

prj::leaving_links prj::links_leaving_project(const fs::path& dir, const fs::path& root, std::size_t max_entries,
	const std::vector<fs::path>& private_dirs)
{
	leaving_links out;
	std::error_code ec;
	const auto own = fs::symlink_status(dir, ec);
	if (own.type() == fs::file_type::not_found) {
		return out;
	}
	const fs::path real_root = fs::weakly_canonical(root, ec);
	if (ec) {
		out.complete = false;
		return out;
	}
	std::vector<fs::path> real_private;
	real_private.reserve(private_dirs.size());
	for (const fs::path& private_dir : private_dirs) {
		std::error_code private_error;
		fs::path real = fs::weakly_canonical(private_dir, private_error);
		if (!private_error) real_private.push_back(std::move(real));
	}
	// Walked in its long form, so an entry past MAX_PATH is reached; what is reported is spelled as `dir` was.
	const fs::path walked = platform::beneath::long_path(dir);
	fs::recursive_directory_iterator it(walked, fs::directory_options::none, ec);
	if (ec) {
		out.complete = false;
		return out;
	}
	std::size_t entries = 0;
	for (const fs::recursive_directory_iterator end{}; it != end; it.increment(ec)) {
		if (ec || ++entries > max_entries) {
			out.complete = false;
			return out;
		}
		const entry_check entry = check_entry(it->path(), ec);
		if (entry == entry_check::unreadable || entry == entry_check::missing) {
			out.complete = false;
			return out;
		}
		if (entry != entry_check::link) {
			continue;
		}
		it.disable_recursion_pending();
		const fs::path link = dir / it->path().lexically_relative(walked);
		if (!is_symlink_or_junction(it->path())) {
			out.found.push_back({ link, fs::path{} });
			continue;
		}
		std::error_code resolve_error;
		// A link whose target is gone is judged by where it points: weakly_canonical would stop at the link and answer
		// with the link's own (inside) place. It is resolved by its plain name, as the root and the private folders are:
		// one past MAX_PATH fails and is reported with no target.
		fs::path target;
		if (fs::exists(link, resolve_error)) {
			target = fs::weakly_canonical(link, resolve_error);
		} else {
			const fs::path written = fs::read_symlink(link, resolve_error);
			if (!resolve_error) {
				const fs::path pointed = written.is_absolute() ? written : link.parent_path() / written;
				target = fs::weakly_canonical(pointed, resolve_error);
			}
		}
		const bool into_private = !resolve_error
			&& std::ranges::any_of(real_private, [&target](const fs::path& private_dir) { return is_inside(private_dir, target); });
		if (resolve_error || !is_inside(real_root, target) || into_private) {
			out.found.push_back({ link, resolve_error ? fs::path{} : target });
		}
	}
	if (ec) {
		out.complete = false;
	}
	return out;
}

std::optional<std::string> prj::content_root_error(std::string_view relative)
{
	bool first = true;
	for (std::size_t pos = 0; pos < relative.size();) {
		std::size_t end = relative.find('/', pos);
		if (end == std::string_view::npos) {
			end = relative.size();
		}
		const std::string_view part = relative.substr(pos, end - pos);
		pos = end + 1;
		if (part.empty()) {
			continue;
		}
		if (part.front() == '.') {
			return std::format("content root '{}': '{}' is a hidden folder (its name starts with '.'), and a content root may "
				"not be or lie in one", relative, part);
		}
		if (first) {
			const std::string name = folded(part);
			if (std::ranges::any_of(own_top_dir_names(), [&name](std::string_view own) { return folded(own) == name; })) {
				return std::format("content root '{}': '{}' is the project's own folder (code, .snk, .cache, build), and a "
					"content root may not be or lie in one", relative, part);
			}
			if (is_code_ignored_dir(part)) {
				return std::format("content root '{}': '{}' is a build or dependency folder, and a content root may not be or "
					"lie in one", relative, part);
			}
			first = false;
		}
	}
	return std::nullopt;
}
