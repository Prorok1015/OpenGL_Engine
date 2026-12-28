#include "edt_agent_model_import.h"
#include "edt_decode_codec.h"
#include "edt_file_menu.h"
#include "edt_forge_types.h"
#include "edt_import_support.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_free_name.h>
#include <algorithm>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <cctype>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;

struct edt::agent_import_scans
{
	struct found
	{
		std::string token;
		std::string key;
		std::string session;
		edt::agent_import_plan plan;
		std::chrono::steady_clock::time_point at;
	};

	std::mutex mutex;
	std::vector<found> items;
	std::uint64_t counter = 0;
};

namespace {
	fs::path from_utf8(const std::string& text)
	{
		return fs::path(std::u8string(text.begin(), text.end()));
	}

	// A name from the disk or from the model, as part of one line of the question: a line break in a file's name must
	// not forge a line of the list a person approves (#943).
	std::string shown(std::string_view text)
	{
		return edt::forge::escaped_text(text, 1024);
	}

	using edt::import_support::shown_path;

	// A refusal of our own whose foreign pieces went through shown() where it was built (resolve): shown once.
	std::string shown_message(std::string_view text)
	{
		return edt::forge::escaped_message(text, 1024);
	}

	std::string to_utf8(const fs::path& path)
	{
		const std::u8string text = path.u8string();
		return std::string(text.begin(), text.end());
	}

	std::string lowered(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	std::string size_text(std::uintmax_t bytes)
	{
		return std::format("{} bytes ({:.1f} MiB)", bytes, static_cast<double>(bytes) / (1024.0 * 1024.0));
	}

	// The state of a project file in every layer of res://: a link or a folder anywhere is unsafe, a file anywhere is a file.
	edt::level_file_state state_in_layers(const std::vector<fs::path>& layers, const std::string& relative)
	{
		bool found = false;
		for (const fs::path& root : layers) {
			switch (edt::inspect_level_file(root, relative)) {
			case edt::level_file_state::unsafe: return edt::level_file_state::unsafe;
			case edt::level_file_state::file: found = true; break;
			case edt::level_file_state::missing: break;
			}
		}
		return found ? edt::level_file_state::file : edt::level_file_state::missing;
	}

	// Why a target no file holds may still not be written (#1361): a .resource a deleted file left (the new file would
	// take that asset's ID), a geometry desc's .bin, a name differing only in case, or a folder that cannot be read.
	// Empty: free.
	std::string name_held_problem(const std::vector<fs::path>& layers, const std::string& relative)
	{
		const std::optional<res::name_refusal> taken = res::name_taken(layers, relative);
		if (!taken) return {};
		if (!taken->error.empty()) {
			return std::format("'res://{}' cannot be checked: {}", relative,
				edt::without_paths(taken->error, layers, {}));
		}
		const std::string held = fs_paths::utf8_of(taken->existing.filename());
		if (taken->meta_left) {
			return std::format("'res://{}' was the name of a deleted asset: its '{}' is still there and would give "
				"the new file that asset's ID; remove or rename it, or choose another name or folder",
				relative, held);
		}
		return std::format("'res://{}' is held by '{}' in a layer of res://: choose another name or folder", relative,
			held);
	}

	// Empty when `plan.source` still is the file that was shown: a plain file, the same place, size and time. `agent`
	// (an agent's import): no link on the way to it either, looked at before anything follows one.
	std::string identity_problem(const edt::agent_import_plan& plan, const edt::source_volume_ports* agent)
	{
		// An agent's file is judged by the handle a read opens, never by the path.
		if (agent) return edt::agent_file_changed(plan.source, plan.stamp, *agent);
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(plan.source, ec);
		if (ec || status.type() != fs::file_type::regular) return "the file is gone or is no plain file any more";
		const fs::path resolved = fs::canonical(plan.source, ec);
		if (ec || resolved != plan.source) return "the file is reached by another path now";
		if (fs::file_size(plan.source, ec) != plan.size || ec) return "the size of the file changed";
		if (fs::last_write_time(plan.source, ec) != plan.modified || ec) return "the file was modified";
		if (!edt::file_id_of(plan.source).same_as(plan.id)) return "the path reaches another file now";
		return {};
	}

	// The bytes of the model, read once: no more than the size that was shown, and the file must still be that file.
	std::vector<std::byte> read_checked_source(const edt::agent_import_plan& plan, const edt::source_volume_ports* agent)
	{
		if (const std::string why = identity_problem(plan, agent); !why.empty()) throw std::runtime_error(why);
		if (agent) {
			// From the handle that was checked: nothing is opened again by the path once the walk is done (#1412).
			edt::agent_file_read read = edt::read_agent_file(plan.source, plan.size, *agent);
			if (!read.problem.empty()) throw std::runtime_error(read.problem);
			if (!plan.stamp || read.bytes.size() != plan.size || !edt::same_file_stamp(*read.stamp, *plan.stamp)) {
				throw std::runtime_error("the file changed since it was shown: another file, or other content");
			}
			return std::move(read.bytes);
		}
		std::ifstream in(plan.source, std::ios::binary);
		if (!in) throw std::runtime_error("the file cannot be opened");
		std::vector<std::byte> bytes(static_cast<std::size_t>(plan.size));
		in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		if (static_cast<std::uintmax_t>(in.gcount()) != plan.size || in.peek() != std::char_traits<char>::eof()) {
			throw std::runtime_error("the size of the file changed while it was read");
		}
		if (const std::string why = identity_problem(plan, agent); !why.empty()) {
			throw std::runtime_error("the file changed while it was read: " + why);
		}
		return bytes;
	}

	// A side file of an agent's import, from the handle that was checked (#1412).
	std::vector<std::byte> read_side_file(const edt::resolved_reference& file, const edt::source_volume_ports& volumes)
	{
		const std::string name = text_escape::escaped_text(fs_paths::utf8_of(file.path.filename()), 256);
		edt::agent_file_read read = edt::read_agent_file(file.path.lexically_normal(), file.size, volumes);
		if (!read.problem.empty()) throw std::runtime_error(std::format("'{}': {}", name, read.problem));
		if (!file.stamp || read.bytes.size() != file.size || !edt::same_file_stamp(*read.stamp, *file.stamp)) {
			throw std::runtime_error(
				std::format("'{}' changed since it was listed: another file, or other content", name));
		}
		return std::move(read.bytes);
	}

	// The stamp of a side file of an agent's import, from the handle the same walk opens (#1412).
	std::optional<platform::beneath::file_stamp> stamp_side_file(const fs::path& path,
		const edt::source_volume_ports& volumes)
	{
		const edt::agent_file_read stamped = edt::read_agent_file(path.lexically_normal(), UINTMAX_MAX, volumes, true);
		if (stamped.missing) return std::nullopt;
		if (!stamped.problem.empty()) throw std::runtime_error(stamped.problem);
		return stamped.stamp;
	}

	// The stamps the listing took are what the import is compared with: the young ones are taken again after one wait.
	void settle_side_files(const std::vector<edt::referenced_file>& files, std::chrono::nanoseconds left,
		const edt::source_volume_ports& volumes)
	{
		std::vector<const edt::referenced_file*> stamped;
		std::vector<std::int64_t> changed;
		for (const edt::referenced_file& file : files) {
			if (!file.stamp) continue;
			stamped.push_back(&file);
			changed.push_back(file.stamp->change_time_ns);
		}
		for (const std::size_t index : edt::wait_for_young_stamps(changed, left, volumes)) {
			const edt::referenced_file& file = *stamped[index];
			const std::optional<platform::beneath::file_stamp> again = stamp_side_file(file.path, volumes);
			if (!again || !edt::same_file_stamp(*again, *file.stamp)) {
				throw std::runtime_error(std::format("'{}' changed while it was listed",
					text_escape::escaped_text(fs_paths::utf8_of(file.path.filename()), 256)));
			}
		}
	}

	// Takes back the files a failed or cancelled export wrote: only those, only plain files, newest first. A staged binary
	// file (EPIC-79) stays while its desc does: a reader of that desc recovers from it.
	void take_back(const std::vector<res::tag>& written, const fs::path& top)
	{
		constexpr std::string_view staged_suffix = ".bin.new";
		for (auto tag = written.rbegin(); tag != written.rend(); ++tag) {
			const std::string relative(tag->relative());
			const fs::path file = top / from_utf8(relative);
			std::error_code ec;
			if (relative.ends_with(staged_suffix)) {
				const fs::path desc = top / from_utf8(relative.substr(0, relative.size() - staged_suffix.size()) + ".desc");
				if (fs::symlink_status(desc, ec).type() != fs::file_type::not_found) continue;
			}
			if (fs::symlink_status(file, ec).type() == fs::file_type::regular) fs::remove(file, ec);
		}
	}

	struct import_job_inputs
	{
		edt::asset_exporter* exporter = nullptr;
		res::resource_system* resources = nullptr;
		std::function<edt::import_intermediate(const edt::import_source&, ds::task_context*)> import;
		std::function<edt::model_file_scan(const edt::import_source&, ds::task_context*)> scan;
		std::function<std::chrono::steady_clock::time_point()> now;
		std::shared_ptr<edt::agent_import_scans> scans;
		std::string scan_key;
		std::string session;
		std::chrono::seconds time_limit{ edt::k_agent_parse_time_limit };
		// A person is asked a second time, about the files the model refers to, before any of them is read.
		bool ask_about_files = true;
		edt::model_file_limits limits;
		std::vector<fs::path> layers;
		fs::path top;
		edt::paths_of_guid_fn paths_of_guid;
		edt::agent_import_plan plan;
		// An agent's import: the source and every side file pass the source rule again before they are read.
		bool agent = false;
		edt::source_volume_ports volumes;
	};

	// Why a file the model refers to may not be read for an agent; empty when it may (the source rule, text only).
	std::string side_file_problem(const std::vector<edt::referenced_file>& files, const edt::source_volume_ports& ports)
	{
		for (const edt::referenced_file& file : files) {
			if (std::string why = edt::agent_source_path_problem(fs_paths::utf8_of(file.path), ports); !why.empty()) {
				return "the model refers to a file an agent may not read: " + why;
			}
		}
		return {};
	}

	// What the decoder said of its OS sandbox goes back to the agent as it is, never hidden (#1076): the agent that started
	// the editor itself could have turned it off.
	void add_decoder_sandbox(json::object& result, const edt::decoder_sandbox_status& sandbox)
	{
		if (!sandbox.reported) return;
		json::object reported{ { "fs", sandbox.fs ? edt::k_decoder_sandbox_fs_name : std::string_view("none") },
			{ "syscalls", sandbox.syscalls ? edt::k_decoder_sandbox_syscalls_name : std::string_view("none") } };
		if (!sandbox.why.empty()) reported["why"] = sandbox.why;
		if (const std::string warning = edt::decoder_sandbox_warning(sandbox); !warning.empty()) reported["warning"] = warning;
		result["decoder_sandbox"] = std::move(reported);
	}

	// The model refers to other files: nothing is imported. The list waits for the second call, whose question shows it.
	json::value park_files(const import_job_inputs& in, const edt::model_file_scan& found, const edt::content_digest& digest)
	{
		for (const edt::referenced_file& file : found.files) {
			if (!file.hashed) throw std::runtime_error(std::format("'{}' was listed without its bytes being hashed", to_utf8(file.path.filename())));
		}
		edt::agent_import_plan plan = in.plan;
		plan.digest = digest;
		plan.hashed = true;
		plan.files = found.files;
		plan.files_bytes = found.total_bytes;
		plan.scanned = true;
		plan.sandbox = found.sandbox;
		std::string token;
		{
			const std::lock_guard lock(in.scans->mutex);
			const auto at = in.now();
			std::erase_if(in.scans->items, [&](const auto& item) {
				return item.key == in.scan_key || at - item.at > edt::agent_model_import::k_shown_lifetime;
			});
			const auto of_session = [&](const auto& item) { return item.session == in.session; };
			if (static_cast<std::size_t>(std::count_if(in.scans->items.begin(), in.scans->items.end(), of_session)) >= edt::agent_model_import::k_max_shown) {
				in.scans->items.erase(std::find_if(in.scans->items.begin(), in.scans->items.end(), of_session));
			}
			token = std::format("files-{}", ++in.scans->counter);
			in.scans->items.push_back({ token, in.scan_key, in.session, std::move(plan), at });
		}
		json::object parked{
			{ "needs_files_approval", true },
			{ "files_token", token },
			{ "file_count", static_cast<std::int64_t>(found.files.size()) },
			{ "next", "Nothing was imported or written. Call file.import_model again with the same arguments and files_token: a person is then shown the list of files and decides." } };
		add_decoder_sandbox(parked, found.sandbox);
		return parked;
	}

	json::value run_import(const import_job_inputs& in, ds::task_context& ctx)
	{
		ctx.throw_if_stopped();
		if (in.agent) {
			const std::string why = edt::agent_source_path_problem(fs_paths::utf8_of(in.plan.source), in.volumes);
			if (!why.empty()) throw std::runtime_error(why);
			if (std::string side = side_file_problem(in.plan.files, in.volumes); !side.empty()) {
				throw std::runtime_error(side);
			}
		}
		ctx.set_progress(0.f, "Reading the model");
		const edt::source_volume_ports* const agent = in.agent ? &in.volumes : nullptr;
		if (const std::string why = identity_problem(in.plan, agent); !why.empty()) throw std::runtime_error(why);

		const std::vector<std::byte> source_bytes = read_checked_source(in.plan, agent);
		const edt::content_digest digest = edt::digest_of(source_bytes);
		if (in.plan.hashed && digest != in.plan.digest) throw std::runtime_error("the content of the file changed since its files were listed");
		edt::import_source source;
		source.path = in.plan.source;
		source.preloaded = &source_bytes;
		source.limits = in.limits;
		source.settings = in.plan.settings;
		source.deadline = std::chrono::steady_clock::now() + in.time_limit;
		source.time_limit = in.time_limit;
		if (in.agent) {
			// Every side file passes the rule by the name the model gives it, before the disk is asked about it.
			source.may_read = [volumes = in.volumes, folder = in.plan.source.parent_path()](const fs::path& candidate) {
				return edt::agent_side_file_problem(candidate, folder, volumes);
			};
			source.read_file.stamp = [volumes = in.volumes](const fs::path& path) {
				return stamp_side_file(path, volumes);
			};
			source.read_file.read = [volumes = in.volumes](const edt::resolved_reference& file) {
				return read_side_file(file, volumes);
			};
		}
		std::vector<edt::referenced_file> files = in.plan.files;
		if (!in.plan.scanned) {
			const edt::model_file_scan found = in.scan(source, &ctx);
			if (!found.ok()) throw std::runtime_error(found.error);
			if (in.agent) {
				if (std::string side = side_file_problem(found.files, in.volumes); !side.empty()) {
					throw std::runtime_error(side);
				}
				settle_side_files(found.files, in.plan.settle_left, in.volumes);
			}
			if (!found.files.empty() && in.ask_about_files) return park_files(in, found, digest);
			files = found.files;
		}
		source.allowed = &files;
		source.deadline = std::chrono::steady_clock::now() + in.time_limit;
		source.time_limit = in.time_limit;

		edt::import_intermediate imported = in.import(source, &ctx);
		const std::vector<res::tag> memory_copies = imported.created_tags;
		const auto drop_memory_copies = [&] {
			for (const res::tag& tag : memory_copies) in.resources->erase(tag);
		};

		std::vector<res::tag> written;
		std::unordered_map<res::tag, res::tag> remap;
		edt::import_result result;
		try {
			if (!imported.error.empty()) throw std::runtime_error(imported.error);
			if (const std::string why = identity_problem(in.plan, agent); !why.empty()) {
				throw std::runtime_error("the file changed while it was imported: " + why);
			}
			ctx.throw_if_stopped();

			result.root_tag = imported.prefab_tag;
			result.all_tags = imported.all_tags;
			result.source_path = in.plan.source;
			result.settings = in.plan.settings;
			result.source_sha256 = edt::digest_to_hex(digest);
			remap = in.exporter->build_remap(result, in.plan.name, in.plan.folder);
			if (const std::string why = edt::asset_exporter::remap_problem(remap, in.plan.name, in.plan.folder); !why.empty()) {
				throw std::runtime_error("the import cannot be exported: " + why);
			}
			// A geometry desc is written with its binary file and the staged one (EPIC-79): neither may be there either.
			std::vector<res::tag> targets;
			for (const auto& entry : remap) {
				targets.push_back(entry.second);
				if (entry.second.view().ends_with(".geom.desc")) {
					if (const auto binary = res::desc_binary::binary_tag(entry.second)) targets.push_back(*binary);
					if (const auto staged = res::desc_binary::staged_tag(entry.second)) targets.push_back(*staged);
				}
			}
			for (const res::tag& target : targets) {
				const std::string relative(target.relative());
				switch (state_in_layers(in.layers, relative)) {
				case edt::level_file_state::missing:
					if (std::string held = name_held_problem(in.layers, relative); !held.empty()) {
						throw std::runtime_error(held + ": nothing was written");
					}
					break;
				case edt::level_file_state::file:
					throw std::runtime_error(std::format("'{}' exists: nothing was written", target.view()));
				case edt::level_file_state::unsafe:
					throw std::runtime_error(std::format("'{}' is not a plain file: nothing was written", target.view()));
				}
			}

			ctx.set_progress(0.5f, "Writing the assets");
			// Never over a file (#1505): what the check above found missing is created, never replaced; an agent's
			// `.resource` of the prefab is new too.
			const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
			const bool exported = in.exporter->export_to_project(result, remap, nullptr, &ctx, &written, true,
				[&ctx](int done, int total) {
					ctx.set_progress(0.5f + 0.5f * static_cast<float>(done) / static_cast<float>(std::max(total, 1)), "Writing the assets");
				}, in.top, false, nullptr, false, in.layers, in.paths_of_guid, &create_only);
			if (!exported) throw std::runtime_error("the assets could not be written");
		} catch (...) {
			take_back(written, in.top);
			drop_memory_copies();
			throw;
		}
		drop_memory_copies();

		std::vector<std::string> assets;
		assets.reserve(remap.size());
		for (const auto& entry : remap) assets.emplace_back(entry.second.view());
		std::sort(assets.begin(), assets.end());
		json::array listed;
		for (const std::string& asset : assets) listed.emplace_back(json::string(asset));
		const auto prefab = remap.find(result.root_tag);
		json::object done{
			{ "prefab", prefab == remap.end() ? std::string{} : std::string(prefab->second.view()) },
			{ "assets", std::move(listed) } };
		add_decoder_sandbox(done, imported.sandbox);
		return done;
	}

	// An agent's job: its error names the project's folders as res:// and the source by its file name.
	json::value run_import_for(const import_job_inputs& in, ds::task_context& ctx)
	{
		if (!in.agent) return run_import(in, ctx);
		try {
			return run_import(in, ctx);
		} catch (const std::exception& failed) {
			std::vector<fs::path> roots = in.layers;
			roots.push_back(in.top);
			// without_paths replaces the source by its text only: nothing of it is looked up on the disk.
			throw std::runtime_error(edt::without_paths(failed.what(), roots, in.plan.source));
		}
	}

	edt::model_settings_parse settings_asked_for(const edt::agent_import_request& request)
	{
		return edt::parse_model_settings(request.settings, edt::unknown_settings_keys::refuse, edt::k_new_model_settings);
	}
}

bool edt::agent_import_plan::same_file_as(const agent_import_plan& other) const
{
	// An agent's plan holds the stamp of the handle in place of the time and the id a look by the path takes.
	const bool same_file = stamp || other.stamp ? stamp && other.stamp && same_file_stamp(*stamp, *other.stamp)
		: modified == other.modified && id.same_as(other.id);
	return source == other.source && size == other.size && same_file && name == other.name && folder == other.folder;
}

bool edt::agent_import_plan::same_targets(const agent_import_plan& other) const
{
	return name == other.name && folder == other.folder && prefab == other.prefab && settings == other.settings;
}

edt::agent_model_import::agent_model_import(asset_exporter& exporter, job_service& jobs, res::resource_system& resources, agent_import_options options)
	: m_exporter(exporter), m_jobs(jobs), m_resources(resources), m_options(std::move(options)), m_scans(std::make_shared<agent_import_scans>())
{
}

edt::agent_model_import::~agent_model_import() = default;

bool edt::agent_model_import::running() const
{
	return m_job != 0 && m_jobs.is_running(m_job);
}

std::chrono::steady_clock::time_point edt::agent_model_import::now() const
{
	return m_options.now ? m_options.now() : std::chrono::steady_clock::now();
}

edt::source_volume_ports edt::agent_model_import::volumes() const
{
	source_volume_ports ports;
	ports.drive_type = m_options.drive_type;
	ports.mount_table = m_options.mount_table;
	if (m_options.read_below) ports.read_below = m_options.read_below;
	return ports;
}

std::string edt::agent_model_import::scan_key(const agent_import_request& request, const cmd::origin& caller) const
{
	// The settings as they are read, so a list of files is bound to the settings it was made with (#1195).
	const model_settings_parse parsed = settings_asked_for(request);
	const std::string settings = parsed.ok() ? boost::json::serialize(model_settings_json(parsed.settings))
		: boost::json::serialize(request.settings);
	return std::format("{}:{}|{}:{}|{}:{}|{}:{}|{}:{}", caller.session.size(), caller.session, request.path.size(),
		request.path, request.name.size(), request.name, request.folder.size(), request.folder, settings.size(),
		settings);
}

std::string edt::agent_model_import::call_key(const agent_import_request& request, const cmd::origin& caller) const
{
	return scan_key(request, caller) + "|" + request.files_token;
}

void edt::agent_model_import::remember(std::string key, std::string session, std::string ticket,
	agent_import_plan plan)
{
	const auto at = now();
	std::erase_if(m_shown, [&](const shown_plan& shown) { return shown.key == key || at - shown.at > k_shown_lifetime; });
	const auto of_session = [&](const shown_plan& shown) { return shown.session == session; };
	if (static_cast<std::size_t>(std::count_if(m_shown.begin(), m_shown.end(), of_session)) >= k_max_shown) {
		m_shown.erase(std::find_if(m_shown.begin(), m_shown.end(), of_session));
	}
	m_shown.push_back({ std::move(key), session, std::move(ticket), std::move(plan), at });
}

std::optional<edt::agent_import_plan> edt::agent_model_import::take(const std::string& key, std::string_view ticket)
{
	const auto at = now();
	std::erase_if(m_shown, [&](const shown_plan& shown) { return at - shown.at > k_shown_lifetime; });
	const auto found = std::find_if(m_shown.begin(), m_shown.end(), [&](const shown_plan& shown) { return shown.key == key; });
	if (found == m_shown.end()) return std::nullopt;
	const bool same_ticket = found->ticket == ticket;
	agent_import_plan plan = std::move(found->plan);
	m_shown.erase(found);
	if (!same_ticket) return std::nullopt;
	return plan;
}

std::string edt::agent_model_import::unavailable_reason() const
{
	if (!m_options.import || !m_options.scan) {
		return "model import is not available: this editor was built without assimp (SNK_WITH_ASSIMP=OFF)";
	}
	return m_options.unavailable_reason ? m_options.unavailable_reason() : std::string{};
}

edt::agent_import_plan edt::agent_model_import::resolve(const agent_import_request& request, bool person) const
{
	agent_import_plan plan;
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	// A person may pick a file on a share in the dialog; an agent's source stays on a local disk.
	if (!person) {
		if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
			return refuse(cmd::codes::invalid_args, std::move(why));
		}
	}
	if (const std::string why = unavailable_reason(); !why.empty()) {
		return refuse(cmd::codes::disabled, why);
	}
	if (request.path.empty()) return refuse(cmd::codes::invalid_args, "the source path is empty");

	const fs::path given = from_utf8(request.path);
	if (!given.is_absolute()) return refuse(cmd::codes::invalid_args, "the source must be an absolute path to a model file");
	// Nothing on the way to an agent's source is followed: a link is refused where it is, before any stat goes through.
	if (!person) {
		std::string why;
		const fs::path spelled = agent_source_spelled(given, volumes(), why);
		if (!why.empty()) return refuse(cmd::codes::invalid_args, std::move(why));
		return resolve_for_agent(request, spelled, plan);
	}
	std::error_code ec;
	const fs::file_status status = fs::symlink_status(given, ec);
	if (ec || status.type() == fs::file_type::not_found) {
		// An agent is told the file's name only: no absolute path of this machine in what it reads.
		const std::string named = person ? request.path : to_utf8(given.filename());
		return refuse(cmd::codes::not_found, "no such file: " + shown(named));
	}
	if (status.type() == fs::file_type::symlink) return refuse(cmd::codes::invalid_args, "the source is a link: name the file itself");
	if (status.type() != fs::file_type::regular) return refuse(cmd::codes::invalid_args, "the source is not a regular file");

	const std::string extension = lowered(to_utf8(given.extension()));
	if (std::none_of(std::begin(k_model_extensions), std::end(k_model_extensions), [&](std::string_view known) { return known == extension; })) {
		return refuse(cmd::codes::invalid_args, "the source is not a model file (.glb, .gltf, .obj or .fbx)");
	}

	const fs::path resolved = fs::canonical(given, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the source path cannot be resolved");
	if (!person) {
		if (std::string why = agent_source_path_problem(fs_paths::utf8_of(resolved), volumes()); !why.empty()) {
			return refuse(cmd::codes::invalid_args, "the source resolves to a path an agent may not read: " + why);
		}
	}
	if (fs::symlink_status(resolved, ec).type() != fs::file_type::regular) {
		return refuse(cmd::codes::invalid_args, "the source is not a regular file");
	}
	plan.source = resolved;
	plan.on_disk = true;
	plan.size = fs::file_size(resolved, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the size of the source cannot be read");
	if (plan.size == 0) return refuse(cmd::codes::invalid_args, "the source file is empty");
	if (plan.size > m_options.max_source_bytes) {
		return refuse(cmd::codes::invalid_args, std::format("the model file of {} exceeds {} for an agent's import ({})", size_text(plan.size), limit_text(m_options.max_source_bytes), k_step_source));
	}
	plan.modified = fs::last_write_time(resolved, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the time of the source cannot be read");
	plan.id = file_id_of(resolved);
	if (!plan.id.valid) return refuse(cmd::codes::invalid_args, "the identity of the source on the disk cannot be read");

	// An agent's asset is named after the path the person was shown (text_plan), a person's after the file.
	plan_targets(request, to_utf8((person ? resolved : given).stem()), plan);
	return plan;
}

edt::agent_import_plan edt::agent_model_import::resolve_for_agent(const agent_import_request& request,
	const fs::path& given, agent_import_plan& plan) const
{
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	const std::string extension = lowered(to_utf8(given.extension()));
	const auto known = [&](std::string_view model) { return model == extension; };
	if (std::none_of(std::begin(k_model_extensions), std::end(k_model_extensions), known)) {
		return refuse(cmd::codes::invalid_args, "the source is not a model file (.glb, .gltf, .obj or .fbx)");
	}
	// Judged by the handle the walk opens (#1412): nothing is looked at by the path, which a swap could redirect.
	const fs::path source = given.lexically_normal();
	const agent_file_read stamped = read_agent_stamp_settled(source, volumes(), plan.settle_left);
	if (stamped.missing) return refuse(cmd::codes::not_found, "no such file: " + shown(to_utf8(given.filename())));
	if (!stamped.problem.empty()) return refuse(cmd::codes::invalid_args, stamped.problem);
	plan.source = source;
	plan.on_disk = true;
	plan.size = stamped.stamp->size;
	plan.stamp = stamped.stamp;
	if (plan.size == 0) return refuse(cmd::codes::invalid_args, "the source file is empty");
	if (plan.size > m_options.max_source_bytes) {
		return refuse(cmd::codes::invalid_args, std::format("the model file of {} exceeds {} for an agent's import ({})",
			size_text(plan.size), limit_text(m_options.max_source_bytes), k_step_source));
	}
	plan_targets(request, to_utf8(given.stem()), plan);
	return plan;
}

edt::agent_import_plan edt::agent_model_import::text_plan(const agent_import_request& request) const
{
	agent_import_plan plan;
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
		return refuse(cmd::codes::invalid_args, std::move(why));
	}
	if (const std::string why = unavailable_reason(); !why.empty()) {
		return refuse(cmd::codes::disabled, why);
	}
	const fs::path given = from_utf8(request.path);
	if (!given.is_absolute()) {
		return refuse(cmd::codes::invalid_args, "the source must be an absolute path to a model file");
	}
	const std::string extension = lowered(to_utf8(given.extension()));
	const auto known = [&](std::string_view model) { return model == extension; };
	if (std::none_of(std::begin(k_model_extensions), std::end(k_model_extensions), known)) {
		return refuse(cmd::codes::invalid_args, "the source is not a model file (.glb, .gltf, .obj or .fbx)");
	}
	plan.source = given;
	plan_targets(request, to_utf8(given.stem()), plan);
	return plan;
}

void edt::agent_model_import::plan_targets(const agent_import_request& request, const std::string& stem,
	agent_import_plan& plan) const
{
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
	};
	const std::string wanted_name = request.name.empty() ? stem : request.name;
	const agent_level_path name = check_agent_name(wanted_name);
	if (!name.ok()) return refuse(cmd::codes::invalid_args, "the asset name: " + name.error + (request.name.empty() ? " (give a name)" : ""));
	// A name that is the extension of a model format would let the exporter's naming build a model file out of a resource.
	{
		std::string folded = name.path;
		std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		for (const std::string_view extension : k_model_extensions) {
			if (folded == extension.substr(1)) return refuse(cmd::codes::invalid_args, "the asset name cannot be the extension of a model format ('" + shown(name.path) + "'): give another name");
		}
	}
	plan.name = name.path;
	const model_settings_parse settings = settings_asked_for(request);
	if (!settings.ok()) return refuse(cmd::codes::invalid_args, shown_message(settings.error));
	if (settings.source) {
		return refuse(cmd::codes::invalid_args, "settings.source is written by the import, not asked for");
	}
	plan.settings = settings_of_model(request.path, settings.settings);
	const agent_level_path folder = check_agent_folder(request.folder.empty() ? "assets/" + plan.name : request.folder);
	if (!folder.ok()) return refuse(cmd::codes::invalid_args, "the folder: " + folder.error);
	plan.folder = folder.path;
	plan.prefab = "res://" + plan.folder + "/" + plan.name + ".prefab.desc";

	// The project's own layers: looking at them is no look at the source.
	const std::vector<fs::path> layers = m_options.resource_layers ? m_options.resource_layers() : std::vector<fs::path>{};
	switch (state_in_layers(layers, plan.folder + "/" + plan.name + ".prefab.desc")) {
	case level_file_state::missing:
		if (std::string held = name_held_problem(layers, plan.folder + "/" + plan.name + ".prefab.desc");
			!held.empty()) {
			return refuse("needs_input", std::move(held));
		}
		break;
	case level_file_state::file:
		return refuse("needs_input", std::format("'{}' exists: choose another name or folder, or ask a person to overwrite it in the editor", shown(plan.prefab)));
	case level_file_state::unsafe:
		return refuse(cmd::codes::invalid_args, std::format("'{}' is not a plain file", shown(plan.prefab)));
	}

	if (m_options.blocker) {
		if (std::optional<std::string> why = m_options.blocker()) return refuse(cmd::codes::busy, *why);
	}
	if (running()) return refuse(cmd::codes::busy, "a model import is already running");
}

std::optional<std::string> edt::agent_model_import::describe(const agent_import_request& request,
	const cmd::origin& caller, std::string_view ticket)
{
	const bool person = caller.kind == cmd::origin_kind::ui;
	agent_import_plan plan = person ? resolve(request, true) : text_plan(request);
	if (!plan.ok()) return "This request will be refused: " + shown_message(plan.error);
	const std::string size = plan.on_disk ? size_text(plan.size) : std::string{ "(its size is read once approved)" };
	std::string text = std::format("Import the model\n  {}\n  {}\ninto res://{}/ as '{}'\n  prefab: {}\n"
		"  settings: {}\n"
		"Its geometry, materials and textures are written next to the prefab, and the settings in its .resource.\n",
		shown_path(plan.source), size, shown(plan.folder), shown(plan.name), shown(plan.prefab),
		model_settings_text(plan.settings));
	edt::decoder_sandbox_status sandbox = m_options.sandbox_status ? m_options.sandbox_status() : decoder_sandbox_status{};
	if (request.files_token.empty()) {
		text += "Allowing this reads the model and, to list the files it refers to, reads and hashes every file of "
			"its folder it names: the .bin/.mtl files it needs to be parsed and its textures. Nothing is copied into "
			"the project until you approve that list in a second question (none, when the model is self-contained).";
	} else {
		const std::lock_guard lock(m_scans->mutex);
		const std::string key = scan_key(request, caller);
		const auto found = std::find_if(m_scans->items.begin(), m_scans->items.end(), [&](const auto& item) {
			return item.token == request.files_token && item.key == key && now() - item.at <= k_shown_lifetime;
		});
		if (found == m_scans->items.end()) {
			return "This request will be refused: no list of files belongs to this token (too old, or from another call): import without files_token first";
		}
		// An agent's question compares only what it was told (the list is bound to the same path by its key); the
		// start compares the file on the disk with the one the list was made of.
		const bool same = person ? found->plan.same_file_as(plan) : found->plan.same_targets(plan);
		if (!same) return "This request will be refused: the model changed since its files were listed";
		if (!person) {
			if (const std::string why = side_file_problem(found->plan.files, volumes()); !why.empty()) {
				return "This request will be refused: " + shown_message(why);
			}
		}
		plan.files = found->plan.files;
		plan.files_bytes = found->plan.files_bytes;
		plan.scanned = true;
		plan.sandbox = found->plan.sandbox;
		if (plan.sandbox.reported) sandbox = plan.sandbox;
		text += std::format("The model makes the editor read these {} files from its folder, {} in all, and copy them into the project:", plan.files.size(), size_text(plan.files_bytes));
		for (const referenced_file& file : plan.files) text += std::format("\n  {}  {}", shown_path(file.path), size_text(file.size));
	}
	if (const std::string warning = decoder_sandbox_warning(sandbox); !warning.empty()) text += "\n" + warning;
	remember(call_key(request, caller), caller.session, std::string(ticket), std::move(plan));
	return text;
}

edt::agent_model_import::started edt::agent_model_import::start(const agent_import_request& request,
	const cmd::origin& caller, std::string_view ticket)
{
	// A person's own call (a script of theirs) is the approval. Anyone else needs the plan describe remembered for
	// exactly this call, whatever the call says of a confirmation: the registry invokes an agent's call the policy asks
	// about only after a person approved its ticket, and describes a call the policy allows right before it runs
	// (describe_before_allowed_invoke, cmd_registry.cpp apply_policy). Without that plan nothing is looked at; with
	// it, the source is looked at on the disk here for the first time, after the source rule once more. The registry
	// describes an asked call with its ticket's id and hands the command that id only once a person approved it; an
	// allowed call is described and run without one: either way the two must match.
	const bool person = caller.kind == cmd::origin_kind::ui;
	std::optional<agent_import_plan> shown;
	if (!person) {
		shown = take(call_key(request, caller), ticket);
		if (!shown) {
			return { 0, cmd::codes::denied, "this import was not shown to a person or described before it ran, "
				"its approval was given for another question, or that is too old: ask again" };
		}
		if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
			return { 0, cmd::codes::invalid_args, std::move(why) };
		}
	}
	agent_import_plan plan = resolve(request, person);
	if (!plan.ok()) return { 0, plan.code, plan.error };
	if (shown && !shown->same_targets(plan)) {
		return { 0, cmd::codes::denied, "the files to write are not the ones a person was shown: ask again" };
	}
	if (!request.files_token.empty()) {
		std::optional<agent_import_plan> listed;
		{
			const std::lock_guard lock(m_scans->mutex);
			const std::string key = scan_key(request, caller);
			const auto found = std::find_if(m_scans->items.begin(), m_scans->items.end(), [&](const auto& item) {
				return item.token == request.files_token && item.key == key && now() - item.at <= k_shown_lifetime;
			});
			if (found != m_scans->items.end()) {
				listed = std::move(found->plan);
				m_scans->items.erase(found);
			}
		}
		if (!listed || !listed->same_file_as(plan)) return { 0, cmd::codes::denied, "no list of files belongs to this token, or the model changed since it was made: ask again without files_token" };
		const auto same_list = [](const std::vector<referenced_file>& a, const std::vector<referenced_file>& b) {
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const referenced_file& x, const referenced_file& y) {
				return x.path == y.path && x.size == y.size && x.modified == y.modified && x.id == y.id
					&& x.stamp == y.stamp;
			});
		};
		if (shown && !same_list(shown->files, listed->files)) return { 0, cmd::codes::denied, "the files changed since a person was shown them: ask again" };
		if (!person) {
			if (std::string why = side_file_problem(listed->files, volumes()); !why.empty()) {
				return { 0, cmd::codes::invalid_args, std::move(why) };
			}
		}
		plan.files = std::move(listed->files);
		plan.files_bytes = listed->files_bytes;
		plan.digest = listed->digest;
		plan.hashed = listed->hashed;
		plan.scanned = true;
	}

	import_job_inputs inputs;
	inputs.exporter = &m_exporter;
	inputs.resources = &m_resources;
	inputs.import = m_options.import;
	inputs.scan = m_options.scan;
	inputs.now = [clock = m_options.now] { return clock ? clock() : std::chrono::steady_clock::now(); };
	inputs.scans = m_scans;
	inputs.scan_key = scan_key(request, caller);
	inputs.session = caller.session;
	inputs.time_limit = m_options.parse_time_limit;
	inputs.ask_about_files = !person;
	inputs.limits = m_options.file_limits;
	inputs.layers = m_options.resource_layers ? m_options.resource_layers() : std::vector<fs::path>{};
	inputs.top = m_options.resources_path ? m_options.resources_path() : fs::path{};
	inputs.paths_of_guid = m_options.guid_paths ? m_options.guid_paths() : paths_of_guid_fn{};
	inputs.agent = !person;
	inputs.volumes = volumes();
	inputs.plan = std::move(plan);
	std::string label = "Import " + inputs.plan.name;
	m_job = m_jobs.start_with_result(ds::lane::compute, { std::move(label), "import" }, m_lifetime,
		[inputs = std::move(inputs)](ds::task_context& ctx) -> json::value { return run_import_for(inputs, ctx); });
	return { m_job, {}, {} };
}
