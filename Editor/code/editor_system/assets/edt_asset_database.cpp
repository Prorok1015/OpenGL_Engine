#include "edt_asset_database.h"
#include "edt_asset_layers.h"
#include <snk/editor/edt_job_service.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/platform/plt_beneath.h>
#include <snk/project/prj_json_text.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_system.h>
#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <span>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fs = std::filesystem;

namespace
{
	struct file_stat
	{
		bool ok = false;
		std::int64_t size = 0;
		std::int64_t mtime = 0;

		bool operator==(const file_stat&) const = default;
	};

	// What a batch reports as a change of the file: its stamps, and what its .resource says, which a racy stamp hides
	// (#973: the same size and time, another ID).
	bool same_stamps(const edt::asset_record& a, const edt::asset_record& b)
	{
		return a.layer == b.layer && a.size == b.size && a.mtime == b.mtime && a.meta_layer == b.meta_layer && a.meta_size == b.meta_size
			&& a.meta_mtime == b.meta_mtime && a.content_id == b.content_id && a.meta_id == b.meta_id && a.id == b.id
			&& a.flags == b.flags && a.meta_error == b.meta_error;
	}

	bool carries_id(const edt::asset_record& record)
	{
		return record.id && !record.id->is_nil();
	}

	// What the asset index answers by (asset_index_snapshot): a record's ID and what holds_id_before orders by.
	bool same_for_index(const edt::asset_record& a, const edt::asset_record& b)
	{
		if (!carries_id(a) && !carries_id(b)) {
			return true;
		}
		return a.id == b.id && a.path == b.path && a.layer == b.layer && a.mtime == b.mtime;
	}

	using record_map = std::map<std::string, edt::asset_record>;

	bool same_for_index(const record_map& a, const record_map& b)
	{
		for (const auto& [key, record] : a) {
			if (carries_id(record)) {
				const auto found = b.find(key);
				if (found == b.end() || !same_for_index(record, found->second)) {
					return false;
				}
			}
		}
		return std::ranges::none_of(b, [&a](const auto& entry) {
			return carries_id(entry.second) && !a.contains(entry.first);
		});
	}

	std::int64_t now_ticks()
	{
		return static_cast<std::int64_t>(fs::file_time_type::clock::now().time_since_epoch().count());
	}

	using res::racy_stamp;

	// Whether what `before` read of a .resource holds for the one now at `now`'s path: the same stamp of the same file,
	// one older than its check (racy_stamp). Anything else is read again (a .resource is a few dozen bytes).
	bool same_meta(const edt::asset_record& before, const edt::asset_record& now)
	{
		return before.has_meta && before.meta_layer == now.meta_layer && before.meta_size == now.meta_size
			&& before.meta_mtime == now.meta_mtime && edt::known_file_id(now.meta_id) && before.meta_id == now.meta_id
			&& !racy_stamp(before.meta_mtime, before.meta_checked_at);
	}

	// Whether `before`'s hash holds for the file now at `now`'s path: the same size, time and file. Without a known
	// identity, size and time alone, as before #888 (the caller warns of it).
	bool same_content(const edt::asset_record& before, const edt::asset_record& now)
	{
		if (before.size != now.size || before.mtime != now.mtime) {
			return false;
		}
		return !edt::known_file_id(now.content_id) || before.content_id == now.content_id;
	}

	// A regular file that is not a link.
	file_stat stat_of(const fs::path& path)
	{
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(path, ec);
		if (ec || !fs::is_regular_file(status)) {
			return {};
		}
		file_stat out;
		out.size = static_cast<std::int64_t>(fs::file_size(path, ec));
		if (ec) {
			return {};
		}
		const auto time = fs::last_write_time(path, ec);
		if (ec) {
			return {};
		}
		out.mtime = static_cast<std::int64_t>(time.time_since_epoch().count());
		out.ok = true;
		return out;
	}

	// What the content of `from` says, for a record of the same file (its hash taken over).
	void take_content(edt::asset_record& to, const edt::asset_record& from)
	{
		to.content_hash = from.content_hash;
		to.desc_type = from.desc_type;
		to.references = from.references;
		to.references_skipped = from.references_skipped;
		to.binary_ranges = from.binary_ranges;
		to.binary_header = from.binary_header;
	}

	// For a desc at `physical`: whether its binary file and that file's .resource are regular files beside it.
	void look_beside(edt::asset_record& record, const fs::path& physical)
	{
		record.binary_beside = false;
		record.binary_sidecar_beside = false;
		if (record.type != "desc") {
			return;
		}
		const std::string name = fs_paths::utf8_of(physical.filename());
		const std::string binary = name.substr(0, name.size() - std::string_view{ ".desc" }.size()) + ".bin";
		if (!res::desc_binary_owner_name(binary)) {
			return;
		}
		const auto regular = [&physical](const std::string& leaf) {
			std::error_code ec;
			const fs::file_status status = fs::symlink_status(physical.parent_path() / fs_paths::path_from_utf8(leaf), ec);
			return !ec && fs::is_regular_file(status);
		};
		record.binary_beside = regular(binary);
		record.binary_sidecar_beside = regular(binary + std::string{ res::asset_meta_suffix });
	}

}

bool edt::is_desc_binary_name(std::string_view name)
{
	constexpr std::string_view suffix = ".bin";
	if (name.size() < suffix.size()) {
		return false;
	}
	const std::string_view tail = name.substr(name.size() - suffix.size());
	const bool bin = std::ranges::equal(tail, suffix, [](char a, char b) {
		return std::tolower(static_cast<unsigned char>(a)) == static_cast<unsigned char>(b);
	});
	return bin && res::desc_binary_owner_name(name).has_value();
}

bool edt::is_orphan_binary(const asset_record& record)
{
	if (!record.binary_header) {
		return false;
	}
	const std::string_view path = record.path.view();
	return is_desc_binary_name(path.substr(path.find_last_of('/') + 1));
}

std::string edt::binary_sidecar_path(std::string_view desc_path)
{
	constexpr std::string_view desc_suffix = ".desc";
	return std::string{ desc_path.substr(0, desc_path.size() - desc_suffix.size()) } + ".bin" + std::string{ res::asset_meta_suffix };
}

bool edt::known_file_id(const file_id& id)
{
	return id.valid && (id.index != 0 || id.index_high != 0);
}

// What it orders by is what same_for_index compares: a field added here moves id_revision too.
bool edt::holds_id_before(const asset_record& a, const asset_record& b)
{
	return res::holds_id_before(res::asset_id_claim{ a.layer, a.mtime, a.path.view() }, res::asset_id_claim{ b.layer, b.mtime, b.path.view() });
}

std::string edt::asset_type_of(std::string_view path)
{
	std::string lower{ path };
	std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	const auto has = [&lower](std::string_view suffix) { return lower.ends_with(suffix); };
	if (has(".desc")) {
		return "desc";
	}
	for (const std::string_view suffix : { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".ktx", ".ktx2", ".dds", ".pct", ".raw" }) {
		if (has(suffix)) {
			return "texture";
		}
	}
	for (const std::string_view suffix : { ".glb", ".gltf", ".obj", ".fbx" }) {
		if (has(suffix)) {
			return "model";
		}
	}
	for (const std::string_view suffix : { ".glsl", ".vert", ".frag", ".geom", ".comp", ".tesc", ".tese", ".shader" }) {
		if (has(suffix)) {
			return "shader";
		}
	}
	return "file";
}

edt::asset_scan edt::scan_asset_layers(const std::vector<fs::path>& layers, const std::function<bool()>& stopped,
	const std::map<std::string, asset_record>* known, bool case_insensitive, const file_id_source& id_of)
{
	file_id_reader ids;
	const auto identity = [&id_of, &ids](const fs::path& path) { return id_of ? id_of(path) : ids.id_of(path); };
	const std::vector<res::asset_walk_file> files = res::walk_asset_layers(layers, stopped, case_insensitive);
	const res::asset_walk_pairing pairing = res::pair_asset_metas(files, case_insensitive);
	std::size_t sidecars = 0;
	for (const res::asset_walk_file& file : files) {
		if (res::is_asset_meta_sidecar(fs_paths::generic_utf8_of(file.relative))) ++sidecars;
	}

	asset_scan scan;
	scan.records.reserve(files.size() - sidecars);
	std::vector<std::size_t> orphans = pairing.orphans;
	for (std::size_t index = 0; index < files.size(); ++index) {
		const res::asset_walk_file& file = files[index];
		if (stopped && stopped()) {
			return scan;
		}
		const std::string relative = fs_paths::generic_utf8_of(file.relative);
		if (res::is_asset_meta_sidecar(relative)) {
			continue;
		}
		const std::int64_t checked_at = now_ticks();
		const file_stat stat = stat_of(file.physical);
		if (!stat.ok) {
			// Gone since the walk: its .resource has no file now.
			if (pairing.meta_of[index]) {
				orphans.push_back(*pairing.meta_of[index]);
			}
			continue;
		}
		asset_record record;
		record.content_checked_at = checked_at;
		record.meta_checked_at = checked_at;
		record.path = res::tag::make(relative);
		record.layer = file.layer;
		record.shadowed_layers = file.shadowed;
		record.size = stat.size;
		record.mtime = stat.mtime;
		record.content_id = identity(file.physical);
		if (!known_file_id(record.content_id)) {
			scan.layers_without_ids.insert(file.layer);
		}
		record.type = asset_type_of(relative);
		look_beside(record, file.physical);
		if (const std::optional<std::size_t> meta_index = pairing.meta_of[index]) {
			const res::asset_walk_file& meta = files[*meta_index];
			const file_stat meta_stat = stat_of(meta.physical);
			record.meta_size = meta_stat.size;
			record.meta_mtime = meta_stat.mtime;
			record.meta_layer = meta.layer;
			record.meta_id = identity(meta.physical);
			const asset_record* before = nullptr;
			if (known) {
				if (const auto found = known->find(record.path.string()); found != known->end()) {
					before = &found->second;
				}
			}
			if (before && same_meta(*before, record)) {
				record.has_meta = true;
				record.id = before->id;
				record.flags = before->flags;
				record.meta_error = before->meta_error;
				record.meta_checked_at = std::min(record.meta_checked_at, before->meta_checked_at);
				scan.records.push_back(std::move(record));
				continue;
			}
			++scan.meta_reads;
			const res::asset_meta_file read = res::read_asset_meta_file(layers[meta.layer], meta.relative);
			record.has_meta = read.present;
			if (read.meta) {
				record.id = read.meta->guid;
				record.flags = read.meta->flags;
			} else {
				record.meta_error = read.error;
			}
		}
		scan.records.push_back(std::move(record));
	}

	for (const std::size_t index : orphans) {
		const res::asset_walk_file& file = files[index];
		asset_orphan orphan;
		orphan.meta_path = res::tag::make(fs_paths::generic_utf8_of(file.relative));
		orphan.layer = file.layer;
		++scan.meta_reads;
		const res::asset_meta_file read = res::read_asset_meta_file(layers[file.layer], file.relative);
		if (read.meta) {
			orphan.id = read.meta->guid;
		}
		scan.orphans.push_back(std::move(orphan));
	}
	std::ranges::sort(scan.orphans, {}, [](const asset_orphan& orphan) { return orphan.meta_path.string(); });
	return scan;
}

edt::asset_content edt::read_asset_content(const fs::path& layer_root, const fs::path& relative, bool is_desc,
	std::uint64_t max_desc_bytes)
{
	asset_content out;
	const file_stat before = stat_of(layer_root / relative);
	platform::beneath::read_request request;
	request.root = layer_root;
	request.folder = relative.parent_path();
	request.leaf = relative.filename();
	request.max_bytes = (std::numeric_limits<std::uint64_t>::max)();

	res::content_hasher hash;
	std::string text;
	// The first bytes, for res::desc_binary::magic.
	std::array<char, res::desc_binary::magic.size()> head{};
	std::size_t head_size = 0;
	bool keep_text = is_desc;
	if (keep_text && before.ok && before.size >= 0 && static_cast<std::uint64_t>(before.size) <= max_desc_bytes) {
		text.reserve(static_cast<std::size_t>(before.size));
	}
	const platform::beneath::read_result result = platform::beneath::read_beneath_stream(request,
		[&](std::span<const std::byte> chunk) {
			hash.update(chunk);
			for (std::size_t i = 0; i < chunk.size() && head_size < head.size(); ++i) {
				head[head_size++] = static_cast<char>(chunk[i]);
			}
			if (keep_text) {
				if (text.size() + chunk.size() > max_desc_bytes) {
					keep_text = false;
					text.clear();
				} else {
					text.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
				}
			}
			return true;
		});
	if (result.status != platform::beneath::read_status::ok) {
		out.error = result.error.empty() ? std::string{ "cannot be read" } : result.error;
		return out;
	}
	const file_stat after = stat_of(layer_root / relative);
	out.ok = true;
	out.size = after.size;
	out.mtime = after.mtime;
	out.unchanged = before.ok && before == after;
	out.content_hash = hash.text();
	out.binary_header = head_size == head.size() && head == res::desc_binary::magic;
	out.references_skipped = is_desc && !keep_text;
	if (keep_text) {
		boost::system::error_code ec;
		boost::json::parse_options options;
		// As deep as the desc adapter reads.
		options.max_depth = 128;
		// The tree of a level is a few times its text: one arena, freed whole when the references are taken.
		boost::json::monotonic_resource arena;
		const boost::json::value document = boost::json::parse(text, ec, &arena, options);
		std::string{}.swap(text);
		if (!ec) {
			out.references = std::make_shared<const std::vector<raw_reference>>(collect_raw_references(document));
		}
		if (!ec && document.is_object()) {
			if (const boost::json::value* type = document.as_object().if_contains("__type"); type && type->is_string()) {
				out.desc_type = std::string{ type->get_string() };
			}
			if (const boost::json::value* guid = document.as_object().if_contains("__guid"); guid && guid->is_string()) {
				out.root_guid = std::string{ guid->get_string() };
			}
			for (const std::string_view key : { "vertices", "indices" }) {
				const boost::json::value* field = document.as_object().if_contains(key);
				if (field && field->is_object() && field->as_object().contains("offset")) {
					out.binary_ranges = true;
				}
			}
		}
	}
	return out;
}

struct edt::asset_cache_writer
{
	// Writes snapshot number `snapshot` unless a newer one was written already; the error, nullopt on success (a skip
	// is a success).
	std::optional<std::string> write(std::uint64_t snapshot, const std::function<std::optional<std::string>()>& write_file)
	{
		const std::scoped_lock hold(mutex);
		if (snapshot <= written) {
			return std::nullopt;
		}
		std::optional<std::string> error = write_file();
		if (!error) {
			written = snapshot;
		}
		return error;
	}

	std::mutex mutex;
	std::uint64_t written = 0;
};

bool edt::asset_record::same_as(const asset_record& other) const
{
	return path == other.path && layer == other.layer && shadowed_layers == other.shadowed_layers && id == other.id
		&& size == other.size && mtime == other.mtime && has_meta == other.has_meta && meta_layer == other.meta_layer
		&& meta_size == other.meta_size
		&& meta_mtime == other.meta_mtime && meta_error == other.meta_error && flags == other.flags && type == other.type
		&& content_hash == other.content_hash && desc_type == other.desc_type && same_references(references, other.references)
		&& references_skipped == other.references_skipped && content_id == other.content_id
		&& meta_id == other.meta_id && binary_ranges == other.binary_ranges && binary_header == other.binary_header
		&& binary_beside == other.binary_beside && binary_sidecar_beside == other.binary_sidecar_beside;
}

edt::asset_database::asset_database(job_service& jobs, editor_events* events, std::vector<fs::path> layers, asset_cache_location cache)
	: m_jobs(jobs)
	, m_cache(std::move(cache))
	, m_writer(std::make_shared<asset_cache_writer>())
{
	m_layers.reserve(layers.size());
	for (fs::path& layer : layers) {
		std::error_code ec;
		fs::path canonical = fs::weakly_canonical(layer, ec);
		// '\' only on Windows: the walk asks FindFirstFileW with the \\?\ prefix, which takes no '/'.
		m_layers.push_back((ec ? std::move(layer) : std::move(canonical)).make_preferred());
	}
	if (!m_cache.root.empty()) {
		std::string error;
		if (std::optional<platform::file_lock> lock = platform::file_lock::try_acquire(m_cache.root, m_cache.relative / ".lock", &error)) {
			m_lock = std::make_shared<platform::file_lock>(std::move(*lock));
		} else if (error.empty()) {
			egLOG_INFO("assets", "{}: the asset database cache is held by another editor; this one keeps its database in memory",
				fs_paths::utf8_of(cache_file()));
		} else {
			egLOG_WARN("assets", "the asset database cache cannot be locked ({}); the database is kept in memory", error);
		}
		load_cache();
	}
	if (events) {
		m_job_finished = events->job_finished.subscribe(
			[this](std::uint64_t id, job_status status, const std::string&, const std::optional<boost::json::value>&) {
				on_job_finished(id, status);
			});
	}
}

edt::asset_database::~asset_database()
{
	if (m_resources) {
		m_resources->unsubscribe_changes(this);
	}
	try {
		// A background write may be cancelled with the database or still running; save() waits for a running one and
		// writes what is newest.
		if (m_save_job != 0) {
			m_dirty = true;
		}
		save();
	} catch (const std::exception& error) {
		egLOG_WARN("assets", "the asset database cache was not written: {}", error.what());
	}
}

void edt::asset_database::rebuild()
{
	// Cleared first: the cancelled walk's end is not taken for this one's.
	if (const std::uint64_t running = std::exchange(m_scan_job, 0); m_scanning && running != 0) {
		m_jobs.cancel(running);
	}
	// This walk sees every folder as it is now.
	m_walk_again = false;
	// A hashing job someone cancelled without the database seeing it (no events): its keys go back into the queue.
	if (m_hash_job != 0 && !m_jobs.is_running(m_hash_job)) {
		requeue_in_flight();
	}
	// A .resource a fix rewrote is read again by the walk too, whatever its stamp.
	if (!m_force_meta.empty()) {
		for (auto& [key, record] : m_records) {
			if (m_force_meta.contains(layer_merge_key(key, m_case_insensitive))) {
				record.meta_size = -1;
			}
		}
	}
	const std::uint64_t number = ++m_scan_number;
	m_scanning = true;
	m_scan_job = m_jobs.start(ds::lane::io, ds::task_desc{ "Scan assets", "assets", true }, m_lifetime,
		[layers = m_layers, known = m_walked_once ? m_records : m_cached, case_insensitive = m_case_insensitive,
			id_of = m_file_id](ds::task_context& ctx) {
			return scan_asset_layers(layers, [&ctx] { return ctx.stop.stop_requested(); }, &known, case_insensitive, id_of);
		},
		[this, number](ds::task_result<asset_scan>& result) {
			if (number != m_scan_number) {
				return;
			}
			m_scanning = false;
			m_scan_job = 0;
			if (!result.ok()) {
				egLOG_WARN("assets", "the walk of the asset tree failed: {}", result.error);
				after_walk(walk_end::failed);
				return;
			}
			apply_scan(std::move(*result.value));
			after_walk(walk_end::applied);
		});
}

void edt::asset_database::after_walk(walk_end end)
{
	if (end == walk_end::applied) {
		m_walk_retried = false;
		++m_walks_applied;
		// Nothing waits behind it: every batch received so far is in what the walk found.
		if (m_deferred.empty()) {
			m_applied_through = m_received_through;
		}
	} else if (end == walk_end::cancelled && !m_walk_retried) {
		// Once: a walk cancelled again (or one that fails) is not restarted in a loop. The deferred changes wait for it.
		m_walk_retried = true;
		rebuild();
		return;
	} else {
		// The next batch or rebuild walks; until then the deferred changes are kept.
		m_walk_again = true;
	}
	// The walk listed a folder before or after these changes: applied again, they hold whatever it saw. Without an
	// applied walk they keep waiting.
	if (m_walked_once && !m_deferred.empty()) {
		const std::vector<res::file_change> pending = std::exchange(m_deferred, {});
		apply_changes(pending);
	}
	if (end == walk_end::applied && std::exchange(m_walk_again, false)) {
		rebuild();
	}
}

void edt::asset_database::on_job_finished(std::uint64_t id, job_status status)
{
	if (status != job_status::cancelled) {
		return;
	}
	if (id != 0 && id == m_scan_job) {
		m_scanning = false;
		m_scan_job = 0;
		after_walk(walk_end::cancelled);
	}
	if (id != 0 && id == m_save_job) {
		m_save_job = 0;
		m_dirty = true;
	}
	if (id != 0 && id == m_hash_job) {
		// Stopped from outside (job.cancel): the files wait for the next rebuild, not for a restart against the cancel.
		requeue_in_flight();
	}
}

void edt::asset_database::requeue_in_flight()
{
	for (std::string& key : m_in_flight) {
		if (const auto found = m_records.find(key); found != m_records.end() && found->second.content_hash.empty()) {
			m_unhashed.push_back(std::move(key));
		}
	}
	m_in_flight.clear();
	std::ranges::move(m_verifying, std::back_inserter(m_reverify));
	m_verifying.clear();
	m_hash_job = 0;
}

void edt::asset_database::apply_scan(asset_scan scan)
{
	// The first walk starts from the cache; later ones from what the last one found.
	const bool first_walk = !m_walked_once;
	m_walked_once = true;
	std::map<std::string, asset_record> previous = first_walk ? std::move(m_cached) : std::move(m_records);
	m_cached.clear();
	m_records.clear();
	m_by_id.clear();
	m_by_folded.clear();
	m_unhashed.clear();
	for (asset_record& record : scan.records) {
		std::string key = record.path.string();
		const auto known = previous.find(key);
		if (known != previous.end()) {
			watch_identity(known->second, record);
		}
		// A file the walk found as it was keeps what the background pass learned of it.
		if (known != previous.end() && !known->second.content_hash.empty() && same_content(known->second, record)) {
			take_content(record, known->second);
			// The hash is as old as that record's check, so a stamp it could not trust stays untrusted. Within a session a
			// record with the same stamp is carried over without the racy check; a restart catches it through this min.
			record.content_checked_at = std::min(record.content_checked_at, known->second.content_checked_at);
		}
		const bool in_flight = std::ranges::find(m_in_flight, key) != m_in_flight.end();
		if (record.content_hash.empty() && !in_flight) {
			m_unhashed.push_back(key);
		}
		note_hash(key, record);
		index_id(record);
		m_records.emplace(std::move(key), std::move(record));
	}
	if (first_walk || !std::ranges::equal(previous, m_records, [](const auto& a, const auto& b) { return a.first == b.first; })) {
		++m_paths_revision;
	}
	const bool same_records = std::ranges::equal(previous, m_records,
		[](const auto& a, const auto& b) { return a.first == b.first && a.second.same_as(b.second); });
	// By merge key, as the walk pairs names: on Windows "A.png.resource" was the .resource of "a.png".
	std::unordered_map<std::string, const asset_record*> previous_by_key;
	std::unordered_map<std::string, const asset_orphan*> orphans_by_key;
	if (!scan.orphans.empty()) {
		for (const auto& [key, record] : previous) {
			previous_by_key.emplace(layer_merge_key(key, m_case_insensitive), &record);
		}
		for (const asset_orphan& known : m_orphans) {
			orphans_by_key.emplace(layer_merge_key(known.meta_path.string(), m_case_insensitive), &known);
		}
	}
	for (asset_orphan& orphan : scan.orphans) {
		const std::string_view meta = orphan.meta_path.relative();
		const std::string owner_key = layer_merge_key(res::tag::make(res::asset_meta_owner(meta)).string(), m_case_insensitive);
		if (const auto owner = previous_by_key.find(owner_key); owner != previous_by_key.end()) {
			orphan.last_hash = owner->second->content_hash;
		}
		if (orphan.last_hash.empty()) {
			const auto known = orphans_by_key.find(layer_merge_key(orphan.meta_path.string(), m_case_insensitive));
			if (known != orphans_by_key.end()) {
				orphan.last_hash = known->second->last_hash;
			}
		}
		if (orphan.last_hash.empty()) {
			orphan.last_hash = take_orphan_hash(orphan.meta_path);
		}
	}
	for (const std::size_t layer : scan.layers_without_ids) {
		warn_without_ids(layer);
	}
	const bool same_orphans = scan.orphans == m_orphans;
	m_orphans = std::move(scan.orphans);
	m_files_read += scan.meta_reads;
	if (!same_records) {
		m_dirty = true;
	}
	if (!same_records || !same_orphans || first_walk) {
		++m_revision;
	}
	if (first_walk || !same_for_index(previous, m_records)) {
		++m_id_revision;
	}
	// What the walk changed is a batch too: a change it saw first is not seen again by the deferred batch replayed after
	// it. Nothing was published before the first walk.
	asset_batch batch;
	batch.from_walk = true;
	if (!first_walk && !same_records) {
		std::vector<std::string> came;
		for (const auto& [key, record] : m_records) {
			const auto old = previous.find(key);
			if (old == previous.end()) {
				came.push_back(key);
			} else if (!same_stamps(old->second, record)) {
				batch.changed.push_back(record.path);
			}
		}
		std::vector<asset_record> gone;
		for (auto& [key, record] : previous) {
			if (!m_records.contains(key)) {
				gone.push_back(std::move(record));
			}
		}
		remember_gone(gone);
		pair_moves(std::move(gone), came, batch);
		// A file that came with a later walk (a new folder) is a new file from outside; a move keeps its .resource.
		for (const res::tag& path : batch.added) {
			queue_new_file(path.string(), false);
		}
	}
	hash_next();
	// After every applied walk, not only when idle: a chain of walks would otherwise never save.
	start_save();
	if (m_on_batch && (!batch.moved.empty() || !batch.added.empty() || !batch.removed.empty() || !batch.changed.empty())) {
		m_on_batch(batch);
	}
}

void edt::asset_database::pair_moves(std::vector<asset_record> gone, const std::vector<std::string>& came, asset_batch& batch)
{
	// A move: what went away and what came with the same guid. The bytes moved too when the size and time did.
	// Paired only within one batch (one poll of the watcher, about 0.5 s) or one walk: a move split over two is a removed
	// and an added, so `moved` is not complete and S57-7 must not rely on it alone.
	for (const std::string& key : came) {
		asset_record& arrived = m_records.at(key);
		const auto match = arrived.id
			? std::ranges::find_if(gone, [&arrived](const asset_record& left) { return left.id == arrived.id; })
			: gone.end();
		if (match == gone.end()) {
			batch.added.push_back(arrived.path);
			continue;
		}
		if (arrived.content_hash.empty() && !match->content_hash.empty() && match->size == arrived.size && match->mtime == arrived.mtime) {
			take_content(arrived, *match);
			arrived.content_checked_at = std::min(arrived.content_checked_at, match->content_checked_at);
			std::erase(m_unhashed, key);
			note_hash(key, arrived);
		}
		batch.moved.emplace_back(match->path, arrived.path);
		gone.erase(match);
	}
	for (const asset_record& left : gone) {
		batch.removed.push_back(left.path);
	}
}

void edt::asset_database::index_id(const asset_record& record)
{
	std::string key = record.path.string();
	if (m_case_insensitive) {
		m_by_folded.emplace(layer_merge_key(key, true), key);
	}
	if (record.id) {
		m_by_id.emplace(*record.id, std::move(key));
	}
}

void edt::asset_database::unindex_id(const asset_record& record)
{
	const std::string key = record.path.string();
	const auto erase_one = [&key](auto& index, const auto& by) {
		const auto [first, last] = index.equal_range(by);
		for (auto it = first; it != last; ++it) {
			if (it->second == key) {
				index.erase(it);
				return;
			}
		}
	};
	if (m_case_insensitive) {
		erase_one(m_by_folded, layer_merge_key(key, true));
	}
	if (record.id) {
		erase_one(m_by_id, *record.id);
	}
}

void edt::asset_database::hash_next()
{
	if (m_hash_job != 0 || (m_unhashed.empty() && m_reverify.empty())) {
		return;
	}
	struct item
	{
		std::string key;
		fs::path root;
		fs::path relative;
		bool is_desc = false;
		// The record's stamp when it was queued.
		std::int64_t size = 0;
		std::int64_t mtime = 0;
		file_id content_id;
		// Read again beside the record's hash (m_reverify), checked at this file time.
		bool verify = false;
		std::int64_t checked_at = 0;
	};
	std::vector<item> batch;
	while (!m_unhashed.empty() && batch.size() < hash_batch) {
		std::string key = std::move(m_unhashed.back());
		m_unhashed.pop_back();
		const auto found = m_records.find(key);
		if (found == m_records.end() || !found->second.content_hash.empty()) {
			continue;
		}
		const asset_record& record = found->second;
		std::string_view relative = record.path.view();
		relative.remove_prefix(relative.find("://") + 3);
		m_in_flight.push_back(key);
		batch.push_back(item{ std::move(key), m_layers[record.layer], fs_paths::path_from_utf8(relative), record.type == "desc", record.size,
			record.mtime, record.content_id, false, 0 });
	}
	while (!m_reverify.empty() && batch.size() < hash_batch) {
		auto [key, checked_at] = std::move(m_reverify.back());
		m_reverify.pop_back();
		const auto found = m_records.find(key);
		// Without a hash it is queued the usual way; in flight, its job reads it anyway.
		const auto verifying = [&key](const auto& entry) { return entry.first == key; };
		if (found == m_records.end() || found->second.content_hash.empty()
			|| std::ranges::find(m_in_flight, key) != m_in_flight.end() || std::ranges::any_of(m_verifying, verifying)) {
			continue;
		}
		const asset_record& record = found->second;
		std::string_view relative = record.path.view();
		relative.remove_prefix(relative.find("://") + 3);
		m_verifying.emplace_back(key, checked_at);
		batch.push_back(item{ std::move(key), m_layers[record.layer], fs_paths::path_from_utf8(relative),
			record.type == "desc", record.size, record.mtime, record.content_id, true, checked_at });
	}
	if (batch.empty()) {
		return;
	}
	struct hashed
	{
		std::string key;
		std::int64_t size = 0;
		std::int64_t mtime = 0;
		file_id content_id;
		asset_content content;
		// Which file the path was before the batch was read and after it.
		file_id id_before;
		file_id id_after;
		bool verify = false;
		std::int64_t checked_at = 0;
	};
	using results = std::vector<hashed>;
	m_hash_job = m_jobs.start(ds::lane::io, ds::task_desc{ "Hash assets", "assets", true }, m_lifetime,
		[batch = std::move(batch), id_of = m_file_id](ds::task_context& ctx) {
			// One listing of each folder before the batch is read and one after, not two per file, taken as the walk
			// takes the records' ids.
			const auto identities = [&id_of, &batch] {
				file_id_reader ids;
				std::vector<file_id> out;
				out.reserve(batch.size());
				for (const item& entry : batch) {
					const fs::path path = entry.root / entry.relative;
					out.push_back(id_of ? id_of(path) : ids.id_of(path));
				}
				return out;
			};
			const std::vector<file_id> before = identities();
			results out;
			out.reserve(batch.size());
			for (const item& entry : batch) {
				if (ctx.stop.stop_requested()) {
					break;
				}
				out.push_back(hashed{ entry.key, entry.size, entry.mtime, entry.content_id,
					read_asset_content(entry.root, entry.relative, entry.is_desc, max_desc_bytes), {}, {}, entry.verify,
					entry.checked_at });
			}
			const std::vector<file_id> after = identities();
			for (std::size_t index = 0; index < out.size(); ++index) {
				out[index].id_before = before[index];
				out[index].id_after = after[index];
			}
			return out;
		},
		[this](ds::task_result<results>& result) {
			if (result.ok()) {
				bool changed = false;
				bool checked = false;
				const auto queue_again = [this](const std::string& key) {
					if (std::ranges::find(m_unhashed, key) == m_unhashed.end()) {
						m_unhashed.push_back(key);
					}
				};
				for (auto& [key, queued_size, queued_mtime, queued_id, content, id_before, id_after, verify, checked_at]
					: *result.value) {
					if (verify) {
						std::erase_if(m_verifying, [&key](const auto& entry) { return entry.first == key; });
					} else {
						std::erase(m_in_flight, key);
					}
					++m_files_read;
					const auto found = m_records.find(key);
					if (found == m_records.end()) {
						continue;
					}
					// A batch or a walk gave the record a new stamp while it was read (it skipped the key in flight).
					if (found->second.size != queued_size || found->second.mtime != queued_mtime
						|| found->second.content_id != queued_id) {
						if (found->second.content_hash.empty()) {
							queue_again(key);
						}
						continue;
					}
					if (!content.ok) {
						egLOG_WARN("assets", "{}: {}", key, content.error);
						continue;
					}
					// Changed on the disk since the record: the next walk or batch of changes updates it and queues it
					// again. A file moved over it with the same size and time is another file (#888).
					const bool same_file = !known_file_id(queued_id)
						|| m_warned_unstable_ids.contains(found->second.layer)
						|| (id_before == queued_id && id_after == queued_id);
					if (found->second.size != content.size || found->second.mtime != content.mtime || !same_file) {
						continue;
					}
					// Written while it was read, now as the record says: hashed again with the next batch.
					if (!content.unchanged) {
						if (verify) {
							m_reverify.emplace_back(key, checked_at);
						} else {
							queue_again(key);
						}
						continue;
					}
					if (verify) {
						found->second.content_checked_at = checked_at;
						// The same bytes: nothing a reader of the records sees has changed.
						if (content.content_hash == found->second.content_hash) {
							checked = true;
							continue;
						}
					}
					found->second.content_hash = std::move(content.content_hash);
					found->second.desc_type = std::move(content.desc_type);
					found->second.references = std::move(content.references);
					found->second.references_skipped = content.references_skipped;
					found->second.binary_ranges = content.binary_ranges;
					found->second.binary_header = content.binary_header;
					note_hash(key, found->second);
					if (m_pending_ids.contains(key)) {
						m_root_guids.insert_or_assign(key, std::move(content.root_guid));
					}
					changed = true;
				}
				if (changed) {
					m_dirty = true;
					++m_revision;
				} else if (checked) {
					m_dirty = true;
				}
			} else {
				// Not retried at once (it would fail again in a loop): the files wait for the next rebuild.
				egLOG_WARN("assets", "hashing assets failed: {}", result.error);
				requeue_in_flight();
				return;
			}
			// What the job did not get to (stopped half way) is hashed with the next batch.
			requeue_in_flight();
			hash_next();
			save_when_idle();
			give_pending_ids();
		});
}

std::size_t edt::asset_database::pending_hashes() const
{
	// Not the hashes read again beside their records (m_reverify): those records keep theirs, so a reader of the
	// references has nothing to wait for.
	return m_unhashed.size() + m_in_flight.size();
}

const edt::asset_record* edt::asset_database::find(const res::tag& path) const
{
	const auto found = m_records.find(path.string());
	return found == m_records.end() ? nullptr : &found->second;
}

const edt::asset_record* edt::asset_database::find_any_case(const res::tag& path) const
{
	if (const asset_record* exact = find(path); exact || !m_case_insensitive) {
		return exact;
	}
	const auto folded = m_by_folded.find(layer_merge_key(path.string(), true));
	return folded == m_by_folded.end() ? nullptr : find(res::tag{ folded->second });
}

std::vector<const edt::asset_record*> edt::asset_database::find(const res::asset_id& id) const
{
	std::vector<const asset_record*> out;
	const auto [first, last] = m_by_id.equal_range(id);
	for (auto it = first; it != last; ++it) {
		if (const asset_record* record = find(res::tag{ it->second })) {
			out.push_back(record);
		}
	}
	return out;
}

std::vector<res::asset_id> edt::asset_database::duplicates() const
{
	std::vector<res::asset_id> out;
	for (auto it = m_by_id.begin(); it != m_by_id.end();) {
		const auto next = m_by_id.upper_bound(it->first);
		if (std::distance(it, next) > 1) {
			out.push_back(it->first);
		}
		it = next;
	}
	return out;
}

void edt::asset_database::save_when_idle()
{
	if (m_scanning || m_hash_job != 0 || !m_unhashed.empty()) {
		return;
	}
	start_save();
}

void edt::asset_database::start_save()
{
	if (!m_lock || !m_dirty) {
		return;
	}
	if (m_save_job != 0) {
		m_save_again = true;
		return;
	}
	m_dirty = false;
	// Copied here, serialized and written on the io lane: the main thread never waits for the disk.
	m_save_job = m_jobs.start(ds::lane::io, ds::task_desc{ "Save the asset database", "assets", false }, m_lifetime,
		[cache = m_cache, lock = m_lock, writer = m_writer, snapshot = ++m_snapshots, layers = m_layers, records = m_records](ds::task_context&) {
			(void)lock;
			return writer->write(snapshot, [&] { return write_cache(cache, layers, records); });
		},
		[this](ds::task_result<std::optional<std::string>>& result) {
			m_save_job = 0;
			const std::optional<std::string> error = result.ok() ? *result.value : std::optional<std::string>{ result.error };
			if (error) {
				egLOG_WARN("assets", "the asset database cache was not written: {}", *error);
				m_dirty = true;
				return;
			}
			if (std::exchange(m_save_again, false)) {
				start_save();
			}
		});
}

fs::path edt::asset_database::cache_file() const
{
	return m_cache.root / m_cache.relative / "assets.json";
}

namespace
{
	constexpr std::string_view k_cache_type = "asset_db";
	// Raise it with any change of the hash, of how desc_type is found or of this format: an older cache is then
	// dropped, never read with other meanings.
	constexpr std::int64_t k_cache_version = 6;
	constexpr std::string_view k_hash_prefix = "fnv1a64:";

	boost::json::array layer_texts(const std::vector<fs::path>& layers)
	{
		boost::json::array out;
		for (const fs::path& layer : layers) {
			out.emplace_back(fs_paths::generic_utf8_of(layer));
		}
		return out;
	}

	// {"owners": [[type, pointer], ...], "items": [[pointer, path, guid or "", owner index, place], ...]}: a level has
	// thousands of references and few owners.
	boost::json::object references_to_json(std::span<const edt::raw_reference> references)
	{
		boost::json::array owners;
		std::map<std::pair<std::string_view, std::string_view>, std::size_t> owner_index;
		boost::json::array items;
		items.reserve(references.size());
		for (const edt::raw_reference& reference : references) {
			const auto [owner, added] = owner_index.try_emplace(std::pair<std::string_view, std::string_view>{ reference.owner_type, reference.owner_pointer }, owners.size());
			if (added) {
				owners.push_back(boost::json::array{ reference.owner_type, reference.owner_pointer });
			}
			items.push_back(boost::json::array{ reference.json_pointer, reference.path,
				reference.guid ? res::to_text(*reference.guid) : std::string{}, owner->second, static_cast<int>(reference.place) });
		}
		boost::json::object out;
		out["owners"] = std::move(owners);
		out["items"] = std::move(items);
		return out;
	}

	// The form references_to_json writes, nothing else: a cache that holds another is dropped whole.
	std::optional<std::vector<edt::raw_reference>> cached_references(const boost::json::value& value)
	{
		const boost::json::object* object = value.if_object();
		const boost::json::value* owners_value = object ? object->if_contains("owners") : nullptr;
		const boost::json::value* items_value = object ? object->if_contains("items") : nullptr;
		if (!owners_value || !owners_value->is_array() || !items_value || !items_value->is_array()) {
			return std::nullopt;
		}
		std::vector<std::pair<std::string, std::string>> owners;
		for (const boost::json::value& owner : owners_value->get_array()) {
			const boost::json::array* pair = owner.if_array();
			if (!pair || pair->size() != 2 || !(*pair)[0].is_string() || !(*pair)[1].is_string()) {
				return std::nullopt;
			}
			owners.emplace_back(std::string{ (*pair)[0].get_string() }, std::string{ (*pair)[1].get_string() });
		}
		std::vector<edt::raw_reference> out;
		out.reserve(items_value->get_array().size());
		for (const boost::json::value& item : items_value->get_array()) {
			const boost::json::array* fields = item.if_array();
			if (!fields || fields->size() != 5 || !(*fields)[0].is_string() || !(*fields)[1].is_string() || !(*fields)[2].is_string()
				|| !(*fields)[3].is_int64() || !(*fields)[4].is_int64()) {
				return std::nullopt;
			}
			const std::int64_t owner = (*fields)[3].get_int64();
			const std::int64_t place = (*fields)[4].get_int64();
			if (owner < 0 || static_cast<std::size_t>(owner) >= owners.size() || place < 0
				|| place > static_cast<std::int64_t>(edt::reference_place::component)) {
				return std::nullopt;
			}
			edt::raw_reference reference;
			reference.json_pointer = std::string{ (*fields)[0].get_string() };
			reference.path = std::string{ (*fields)[1].get_string() };
			if (const std::string_view guid{ (*fields)[2].get_string() }; !guid.empty()) {
				reference.guid = res::asset_id_from_text(guid);
				if (!reference.guid) {
					return std::nullopt;
				}
			}
			reference.owner_type = owners[static_cast<std::size_t>(owner)].first;
			reference.owner_pointer = owners[static_cast<std::size_t>(owner)].second;
			reference.place = static_cast<edt::reference_place>(place);
			if (!reference.owner_pointer.empty() && !reference.json_pointer.starts_with(reference.owner_pointer)) {
				return std::nullopt;
			}
			out.push_back(std::move(reference));
		}
		return out;
	}

	boost::json::value to_json(const edt::asset_record& record)
	{
		boost::json::object out;
		out["path"] = record.path.view();
		out["layer"] = record.layer;
		boost::json::array shadowed;
		for (const std::size_t layer : record.shadowed_layers) {
			shadowed.emplace_back(layer);
		}
		out["shadowed"] = std::move(shadowed);
		if (record.id) {
			out["id"] = res::to_text(*record.id);
		}
		out["size"] = record.size;
		out["mtime"] = record.mtime;
		out["has_meta"] = record.has_meta;
		out["meta_layer"] = record.meta_layer;
		out["meta_size"] = record.meta_size;
		out["meta_mtime"] = record.meta_mtime;
		const auto write_id = [&out](std::string_view name, const edt::file_id& id) {
			if (edt::known_file_id(id)) {
				out[name] = boost::json::array{ id.volume, id.index, id.index_high };
			}
		};
		write_id("file_id", record.content_id);
		write_id("meta_file_id", record.meta_id);
		if (!record.meta_error.empty()) {
			out["meta_error"] = record.meta_error;
		}
		boost::json::array flags;
		for (const std::string& flag : record.flags) {
			flags.emplace_back(flag);
		}
		out["flags"] = std::move(flags);
		out["type"] = record.type;
		out["hash"] = record.content_hash;
		if (record.desc_type) {
			out["desc_type"] = *record.desc_type;
		}
		if (!edt::references_in(record.references).empty()) {
			out["references"] = references_to_json(edt::references_in(record.references));
		}
		if (record.references_skipped) {
			out["references_skipped"] = true;
		}
		const auto flag = [&out](std::string_view name, bool set) {
			if (set) {
				out[name] = true;
			}
		};
		flag("binary_ranges", record.binary_ranges);
		flag("binary_header", record.binary_header);
		flag("binary_beside", record.binary_beside);
		flag("binary_sidecar_beside", record.binary_sidecar_beside);
		out["content_checked_at"] = record.content_checked_at;
		out["meta_checked_at"] = record.meta_checked_at;
		return out;
	}

	// A res:// path as the walk makes them: plain names joined by '/', none empty, "." or "..", no '\' or ':'.
	bool is_walk_path(std::string_view text)
	{
		constexpr std::string_view protocol = "res://";
		if (!text.starts_with(protocol)) {
			return false;
		}
		text.remove_prefix(protocol.size());
		if (text.empty()) {
			return false;
		}
		while (true) {
			const std::size_t slash = text.find('/');
			const std::string_view name = text.substr(0, slash);
			if (name.empty() || name == "." || name == ".." || name.find_first_of("\\:") != std::string_view::npos) {
				return false;
			}
			if (slash == std::string_view::npos) {
				return true;
			}
			text.remove_prefix(slash + 1);
		}
	}

	bool is_hash_text(std::string_view text)
	{
		if (text.empty()) {
			return true;
		}
		if (!text.starts_with(k_hash_prefix) || text.size() != k_hash_prefix.size() + 16) {
			return false;
		}
		return std::ranges::all_of(text.substr(k_hash_prefix.size()), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	}

	// A record as save() wrote it, every field checked; none when anything is off (the whole cache is dropped then).
	std::optional<edt::asset_record> record_of(const boost::json::value& value, std::size_t layer_count)
	{
		const boost::json::object* object = value.if_object();
		if (!object) {
			return std::nullopt;
		}
		const auto text = [object](std::string_view key) -> std::optional<std::string> {
			const boost::json::value* field = object->if_contains(key);
			if (!field || !field->is_string()) {
				return std::nullopt;
			}
			return std::string{ field->get_string() };
		};
		const auto integer = [object](std::string_view key) -> std::optional<std::int64_t> {
			const boost::json::value* field = object->if_contains(key);
			if (!field) {
				return std::nullopt;
			}
			if (field->is_int64()) {
				return field->get_int64();
			}
			if (field->is_uint64() && field->get_uint64() <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
				return static_cast<std::int64_t>(field->get_uint64());
			}
			return std::nullopt;
		};
		const auto path = text("path");
		const auto layer = integer("layer");
		const auto size = integer("size");
		const auto mtime = integer("mtime");
		const auto meta_layer = integer("meta_layer");
		const auto meta_size = integer("meta_size");
		const auto meta_mtime = integer("meta_mtime");
		const auto content_checked_at = integer("content_checked_at");
		const auto meta_checked_at = integer("meta_checked_at");
		const auto type = text("type");
		const auto hash = text("hash");
		const boost::json::value* has_meta = object->if_contains("has_meta");
		const boost::json::value* shadowed = object->if_contains("shadowed");
		const boost::json::value* flags = object->if_contains("flags");
		if (!path || !is_walk_path(*path) || !layer || *layer < 0 || static_cast<std::size_t>(*layer) >= layer_count || !size || *size < 0
			|| !mtime || !meta_layer || *meta_layer < 0 || static_cast<std::size_t>(*meta_layer) >= layer_count || !meta_size
			|| !meta_mtime || !content_checked_at || !meta_checked_at || !type || !hash || !is_hash_text(*hash) || !has_meta
			|| !has_meta->is_bool() || !shadowed || !shadowed->is_array() || !flags || !flags->is_array()) {
			return std::nullopt;
		}
		const std::string_view relative = std::string_view(*path).substr(std::string_view("res://").size());
		if (*type != edt::asset_type_of(relative)) {
			return std::nullopt;
		}
		edt::asset_record record;
		record.path = res::tag{ *path };
		record.layer = static_cast<std::size_t>(*layer);
		record.size = *size;
		record.mtime = *mtime;
		record.has_meta = has_meta->get_bool();
		record.meta_layer = static_cast<std::size_t>(*meta_layer);
		record.meta_size = *meta_size;
		record.meta_mtime = *meta_mtime;
		record.content_checked_at = *content_checked_at;
		record.meta_checked_at = *meta_checked_at;
		record.type = *type;
		record.content_hash = *hash;
		// Lower layers only, ascending, each once: as the walk lists them.
		for (const boost::json::value& item : shadowed->get_array()) {
			if (!item.is_int64() || item.get_int64() < 0 || static_cast<std::size_t>(item.get_int64()) >= record.layer
				|| (!record.shadowed_layers.empty() && static_cast<std::size_t>(item.get_int64()) <= record.shadowed_layers.back())) {
				return std::nullopt;
			}
			record.shadowed_layers.push_back(static_cast<std::size_t>(item.get_int64()));
		}
		if (const boost::json::value* id = object->if_contains("id")) {
			if (!id->is_string()) {
				return std::nullopt;
			}
			record.id = res::asset_id_from_text(std::string_view{ id->get_string() });
			if (!record.id) {
				return std::nullopt;
			}
		}
		if (const boost::json::value* error = object->if_contains("meta_error")) {
			if (!error->is_string()) {
				return std::nullopt;
			}
			record.meta_error = std::string{ error->get_string() };
		}
		for (const boost::json::value& flag : flags->get_array()) {
			if (!flag.is_string()) {
				return std::nullopt;
			}
			record.flags.emplace_back(flag.get_string());
		}
		// A cache written before #888 has no identities: the first walk reads the .resource files and hashes again.
		const auto read_id = [object](std::string_view name, edt::file_id& id) {
			const boost::json::value* field = object->if_contains(name);
			if (!field) {
				return true;
			}
			const boost::json::array* parts = field->if_array();
			if (!parts || parts->size() != 3) {
				return false;
			}
			std::uint64_t values[3]{};
			for (std::size_t i = 0; i < 3; ++i) {
				const boost::json::value& part = (*parts)[i];
				if (part.is_uint64()) {
					values[i] = part.get_uint64();
				} else if (part.is_int64() && part.get_int64() >= 0) {
					values[i] = static_cast<std::uint64_t>(part.get_int64());
				} else {
					return false;
				}
			}
			id = edt::file_id{ values[0], values[1], values[2], true };
			return true;
		};
		if (!read_id("file_id", record.content_id) || !read_id("meta_file_id", record.meta_id)) {
			return std::nullopt;
		}
		if (const boost::json::value* desc_type = object->if_contains("desc_type")) {
			if (!desc_type->is_string() || record.type != "desc" || record.content_hash.empty()) {
				return std::nullopt;
			}
			record.desc_type = std::string{ desc_type->get_string() };
		}
		if (const boost::json::value* references = object->if_contains("references")) {
			if (record.type != "desc" || record.content_hash.empty()) {
				return std::nullopt;
			}
			std::optional<std::vector<edt::raw_reference>> read = cached_references(*references);
			if (!read) {
				return std::nullopt;
			}
			record.references = std::make_shared<const std::vector<edt::raw_reference>>(std::move(*read));
		}
		if (const boost::json::value* skipped = object->if_contains("references_skipped")) {
			if (!skipped->is_bool() || record.type != "desc" || record.content_hash.empty()) {
				return std::nullopt;
			}
			record.references_skipped = skipped->get_bool();
		}
		// What the content says needs the hash; what lies beside a desc, a desc.
		const auto flag = [object](std::string_view name, bool allowed, bool& to) {
			const boost::json::value* field = object->if_contains(name);
			if (!field) {
				return true;
			}
			if (!field->is_bool() || !allowed) {
				return false;
			}
			to = field->get_bool();
			return true;
		};
		const bool desc = record.type == "desc";
		const bool hashed = !record.content_hash.empty();
		if (!flag("binary_ranges", desc && hashed, record.binary_ranges) || !flag("binary_header", hashed, record.binary_header)
			|| !flag("binary_beside", desc, record.binary_beside)
			|| !flag("binary_sidecar_beside", desc, record.binary_sidecar_beside)) {
			return std::nullopt;
		}
		return record;
	}

	// What the cache learned from a racy stamp is read again.
	void distrust_racy_stamps(edt::asset_record& record)
	{
		if (racy_stamp(record.mtime, record.content_checked_at)) {
			record.content_hash.clear();
			record.desc_type.reset();
			record.references.reset();
			record.references_skipped = false;
			record.binary_ranges = false;
			record.binary_header = false;
		}
		if (record.has_meta && racy_stamp(record.meta_mtime, record.meta_checked_at)) {
			// No stamp of a real file: the walk reads the .resource again.
			record.meta_size = -1;
		}
	}
}

std::optional<std::string> edt::write_cache(const asset_cache_location& cache, const std::vector<fs::path>& layers,
	const std::map<std::string, asset_record>& records)
{
	boost::json::object document;
	document["__type"] = k_cache_type;
	document["__version"] = k_cache_version;
	document["layers"] = layer_texts(layers);
	boost::json::array items;
	items.reserve(records.size());
	for (const auto& [key, record] : records) {
		items.push_back(to_json(record));
	}
	document["records"] = std::move(items);
	return prj::write_project_file(cache.root, cache.relative / "assets.json", boost::json::serialize(document));
}

void edt::asset_database::load_cache()
{
	const std::string file = fs_paths::utf8_of(cache_file());
	const auto rejected = [&file](std::string_view why) {
		egLOG_WARN("assets", "{}: {}, the asset database is built from the files", file, why);
	};
	const prj::project_file_text read = prj::read_project_file(m_cache.root, m_cache.relative / "assets.json", max_cache_bytes);
	if (!read.error.empty()) {
		rejected(read.error);
		return;
	}
	if (!read.exists) {
		return;
	}
	boost::system::error_code ec;
	const boost::json::value document = boost::json::parse(read.text, ec);
	const boost::json::object* root = ec ? nullptr : document.if_object();
	if (!root) {
		rejected("not a JSON object");
		return;
	}
	const boost::json::value* type = root->if_contains("__type");
	const boost::json::value* version = root->if_contains("__version");
	if (!type || !type->is_string() || type->get_string() != k_cache_type || !version || !version->is_int64()
		|| version->get_int64() != k_cache_version) {
		rejected("another format");
		return;
	}
	// The layers are part of what a record means (its layer index): a cache of other layers is of no use.
	const boost::json::value* layers = root->if_contains("layers");
	if (!layers || *layers != boost::json::value(layer_texts(m_layers))) {
		return;
	}
	const boost::json::value* records = root->if_contains("records");
	if (!records || !records->is_array()) {
		rejected("no records");
		return;
	}
	std::map<std::string, asset_record> loaded;
	for (const boost::json::value& item : records->get_array()) {
		std::optional<asset_record> record = record_of(item, m_layers.size());
		if (!record) {
			rejected("a record is malformed");
			return;
		}
		distrust_racy_stamps(*record);
		std::string key = record->path.string();
		if (!loaded.emplace(std::move(key), std::move(*record)).second) {
			rejected("a path is listed twice");
			return;
		}
	}
	m_cached = std::move(loaded);
	m_loaded_from_cache = true;
}

void edt::asset_database::save()
{
	if (!m_lock || !m_dirty) {
		return;
	}
	if (const std::optional<std::string> error = m_writer->write(++m_snapshots, [this] { return write_cache(m_cache, m_layers, m_records); })) {
		egLOG_WARN("assets", "the asset database cache was not written: {}", *error);
		return;
	}
	m_dirty = false;
}

namespace
{
	// The res:// path text of a tag without its protocol; none for a tag of another protocol or a path the walk never
	// makes (an empty name, "." or "..").
	std::optional<std::string> relative_of(const res::tag& tag)
	{
		if (tag.protocol() != res::tag::default_protocol()) {
			return std::nullopt;
		}
		std::string_view text = tag.view();
		text.remove_prefix(text.find("://") + 3);
		if (text.empty()) {
			return std::nullopt;
		}
		for (std::string_view rest = text;;) {
			const std::size_t slash = rest.find('/');
			const std::string_view name = rest.substr(0, slash);
			if (name.empty() || name == "." || name == "..") {
				return std::nullopt;
			}
			if (slash == std::string_view::npos) {
				break;
			}
			rest.remove_prefix(slash + 1);
		}
		return std::string{ text };
	}

	// What the walk skips: below a folder it skips (a folder on the way, or the folder itself), or a file it does not
	// list (res::is_skipped_asset_name).
	bool under_hidden_folder(std::string_view relative, bool is_directory)
	{
		while (true) {
			const std::size_t slash = relative.find('/');
			const bool last = slash == std::string_view::npos;
			if (res::is_skipped_asset_name(relative.substr(0, slash), !last || is_directory)) {
				return true;
			}
			if (last) {
				return false;
			}
			relative.remove_prefix(slash + 1);
		}
	}

	std::string joined(const std::string& folder, const std::string& name)
	{
		return folder.empty() ? name : folder + "/" + name;
	}

	// (folder, name) of a path text.
	std::pair<std::string, std::string> split_last(const std::string& relative)
	{
		const std::size_t slash = relative.find_last_of('/');
		if (slash == std::string::npos) {
			return { std::string{}, relative };
		}
		return { relative.substr(0, slash), relative.substr(slash + 1) };
	}
}

// The layers as walk() merges them, for one batch of changes: each folder of a layer is listed at most once.
class edt::asset_layer_lookup
{
public:
	// A folder of the merged tree: its path as the walk names it, and the layers (ascending) where it is a real folder,
	// with its path in each.
	struct folder
	{
		std::string relative;
		std::vector<std::pair<std::size_t, std::string>> layers;
	};

	// One name of a merged folder, as walk() merges the entries of the layers into a slot.
	struct slot
	{
		bool found = false;
		bool is_dir = false;
		std::size_t layer = 0;
		// The name in the winning layer, and the path there.
		std::string name;
		std::string in_layer;
		std::vector<std::size_t> shadowed;
		std::vector<std::pair<std::size_t, std::string>> dir_layers;
	};

	asset_layer_lookup(const std::vector<fs::path>& layers, bool case_insensitive)
		: m_layers(layers)
		, m_case_insensitive(case_insensitive)
	{
		m_project_folder.reserve(layers.size());
		for (const fs::path& layer : layers) m_project_folder.push_back(res::is_project_folder_layer(layer));
	}

	std::string key_of(const std::string& text) const { return edt::layer_merge_key(text, m_case_insensitive); }

	// The merged folder `relative` ("" for the root); none when the walk does not enter it.
	const std::optional<folder>& folder_at(const std::string& relative)
	{
		const std::string key = key_of(relative);
		if (const auto known = m_folders.find(key); known != m_folders.end()) {
			return known->second;
		}
		std::optional<folder> made = resolve_folder(relative);
		return m_folders.insert_or_assign(key, std::move(made)).first->second;
	}

	// The slot `name` (any letter case when case insensitive) of `in`: walk() skips what redirects and hidden folders,
	// an upper entry wins, and only the layers where all of them are folders are entered below.
	slot merge(const folder& in, const std::string& name)
	{
		slot out;
		for (const auto& [layer, path] : in.layers) {
			const std::optional<fs::directory_entry> entry = entry_of(layer, path, name);
			if (!entry || res::asset_entry_redirects(*entry)) {
				continue;
			}
			std::error_code ec;
			const bool is_dir = entry->is_directory(ec);
			if (ec) {
				continue;
			}
			std::string on_disk = fs_paths::utf8_of(entry->path().filename());
			if (res::is_skipped_asset_entry(on_disk, is_dir, path.empty() && m_project_folder[layer])
				|| res::is_desc_binary_entry(entry->path().parent_path(), on_disk, is_dir)) {
				continue;
			}
			std::string child = joined(path, on_disk);
			if (out.found) {
				out.shadowed.push_back(out.layer);
			}
			if (is_dir && out.found && out.is_dir) {
				out.dir_layers.emplace_back(layer, child);
			} else if (is_dir) {
				out.dir_layers = { { layer, child } };
			} else {
				out.dir_layers.clear();
			}
			out.found = true;
			out.is_dir = is_dir;
			out.layer = layer;
			out.name = std::move(on_disk);
			out.in_layer = std::move(child);
		}
		return out;
	}

	// The .resource the walk pairs with the file `name` of `in`, in any letter case of the suffix: of the sidecar slots
	// that are files, the first by merge key (scan_asset_layers keeps the first it meets).
	slot sidecar(const folder& in, const std::string& name)
	{
		const std::string owner = key_of(name);
		std::map<std::string, std::string> names;
		for (const auto& [layer, path] : in.layers) {
			for (const listed& item : list(layer, path)) {
				if (res::is_asset_meta_sidecar(item.name) && key_of(std::string{ res::asset_meta_owner(item.name) }) == owner) {
					names.emplace(item.key, item.name);
				}
			}
		}
		for (const auto& [key, sidecar_name] : names) {
			slot found = merge(in, sidecar_name);
			if (found.found && !found.is_dir) {
				return found;
			}
		}
		return {};
	}

private:
	struct listed
	{
		std::string name;
		std::string key;
		fs::directory_entry entry;
	};

	const std::vector<listed>& list(std::size_t layer, const std::string& path)
	{
		const auto [found, added] = m_listings.try_emplace(std::pair<std::size_t, std::string>{ layer, path });
		if (!added) {
			return found->second;
		}
		std::error_code ec;
		fs::directory_iterator it(m_layers[layer] / fs_paths::path_from_utf8(path), fs::directory_options::skip_permission_denied, ec);
		for (; !ec && it != fs::directory_iterator{}; it.increment(ec)) {
			std::string name = fs_paths::utf8_of(it->path().filename());
			std::string key = key_of(name);
			found->second.push_back(listed{ std::move(name), std::move(key), *it });
		}
		return found->second;
	}

	// The entry of `name` in the folder `path` of `layer`; case insensitive: the one the folder lists under that key
	// (the last, as the walk's slot keeps the last).
	std::optional<fs::directory_entry> entry_of(std::size_t layer, const std::string& path, const std::string& name)
	{
		if (m_case_insensitive) {
			const std::string key = key_of(name);
			const fs::directory_entry* match = nullptr;
			for (const listed& item : list(layer, path)) {
				if (item.key == key) {
					match = &item.entry;
				}
			}
			if (!match) {
				return std::nullopt;
			}
			return *match;
		}
		std::error_code ec;
		fs::directory_entry entry(m_layers[layer] / fs_paths::path_from_utf8(joined(path, name)), ec);
		if (ec || !entry.exists(ec) || ec) {
			return std::nullopt;
		}
		return entry;
	}

	std::optional<folder> resolve_folder(const std::string& relative)
	{
		if (relative.empty()) {
			folder root;
			for (std::size_t layer = 0; layer < m_layers.size(); ++layer) {
				root.layers.emplace_back(layer, std::string{});
			}
			return root;
		}
		// walk() lists nothing in a folder of max_depth names or more.
		if (std::ranges::count(relative, '/') + 1 >= edt::asset_database::max_depth) {
			return std::nullopt;
		}
		const auto [parent, name] = split_last(relative);
		const std::optional<folder>& above = folder_at(parent);
		if (!above) {
			return std::nullopt;
		}
		slot found = merge(*above, name);
		if (!found.found || !found.is_dir) {
			return std::nullopt;
		}
		return folder{ joined(above->relative, found.name), std::move(found.dir_layers) };
	}

	const std::vector<fs::path>& m_layers;
	std::vector<bool> m_project_folder;
	bool m_case_insensitive = false;
	// By merge key of the folder's path; std::map: folder_at hands out references while it adds.
	std::map<std::string, std::optional<folder>> m_folders;
	std::map<std::pair<std::size_t, std::string>, std::vector<listed>> m_listings;
};

void edt::asset_database::attach(res::resource_system& resources)
{
	if (m_resources) {
		m_resources->unsubscribe_changes(this);
	}
	m_resources = &resources;
	resources.subscribe_changes(res::tag::default_protocol(), this, [this, &resources](std::span<const res::file_change> changes) {
		m_received_through = resources.delivering_batch();
		apply_changes(changes);
	});
}

edt::file_id edt::asset_database::id_of(const fs::path& path)
{
	return m_file_id ? m_file_id(path) : m_ids.id_of(path);
}

void edt::asset_database::watch_identity(const asset_record& before, const asset_record& now)
{
	const auto flipped = [](const file_id& was, const file_id& is) {
		return known_file_id(was) && known_file_id(is) && was != is;
	};
	const bool content_flipped = before.layer == now.layer && before.size == now.size && before.mtime == now.mtime
		&& flipped(before.content_id, now.content_id);
	const bool meta_flipped = before.has_meta && before.meta_layer == now.meta_layer && before.meta_size == now.meta_size
		&& before.meta_mtime == now.meta_mtime && flipped(before.meta_id, now.meta_id);
	const std::string key = now.path.string();
	if (!content_flipped && !meta_flipped) {
		m_id_flips.erase(key);
		return;
	}
	// Once is a file moved over another of the same size and time; twice in a row is the file system.
	const std::size_t layer = content_flipped ? now.layer : now.meta_layer;
	if (++m_id_flips[key] >= 2 && layer < m_layers.size() && m_warned_unstable_ids.insert(layer).second) {
		egLOG_WARN("assets", "the file system of '{}' tells another identity for an unchanged file ({}): its files "
			"may be read again at every look", fs_paths::generic_utf8_of(m_layers[layer]), key);
	}
}

void edt::asset_database::warn_without_ids(std::size_t layer)
{
	if (layer < m_layers.size() && m_warned_without_ids.insert(layer).second) {
		egLOG_WARN("assets", "the file system of '{}' tells no file identity: a file moved over another of the same size "
			"and time keeps the other's hash until it is written again", fs_paths::generic_utf8_of(m_layers[layer]));
	}
}

std::optional<edt::asset_record> edt::asset_database::look_up(const std::string& relative, asset_layer_lookup& lookup,
	const std::function<const asset_record*(const std::string&)>& before_of)
{
	// The walk makes no record of a .resource, even of one named as another .resource's file.
	if (res::is_asset_meta_sidecar(relative)) {
		return std::nullopt;
	}
	const auto [parent, name] = split_last(relative);
	const std::optional<asset_layer_lookup::folder>& folder = lookup.folder_at(parent);
	if (!folder) {
		return std::nullopt;
	}
	const asset_layer_lookup::slot file = lookup.merge(*folder, name);
	if (!file.found || file.is_dir) {
		return std::nullopt;
	}
	const std::string canonical = joined(folder->relative, file.name);
	const std::int64_t checked_at = now_ticks();
	const file_stat stat = stat_of(m_layers[file.layer] / fs_paths::path_from_utf8(file.in_layer));
	if (!stat.ok) {
		return std::nullopt;
	}
	asset_record record;
	record.content_checked_at = checked_at;
	record.meta_checked_at = checked_at;
	record.path = res::tag::make(canonical);
	record.layer = file.layer;
	record.shadowed_layers = file.shadowed;
	record.size = stat.size;
	record.mtime = stat.mtime;
	record.content_id = id_of(m_layers[file.layer] / fs_paths::path_from_utf8(file.in_layer));
	if (!known_file_id(record.content_id)) {
		warn_without_ids(file.layer);
	}
	record.type = asset_type_of(canonical);
	const asset_record* before = before_of ? before_of(record.path.string()) : nullptr;
	look_beside(record, m_layers[file.layer] / fs_paths::path_from_utf8(file.in_layer));
	if (before && !before->content_hash.empty() && same_content(*before, record)) {
		take_content(record, *before);
		record.content_checked_at = std::min(record.content_checked_at, before->content_checked_at);
	}

	const asset_layer_lookup::slot meta = lookup.sidecar(*folder, file.name);
	if (!meta.found) {
		if (before) {
			watch_identity(*before, record);
		}
		return record;
	}
	const fs::path meta_relative = fs_paths::path_from_utf8(meta.in_layer);
	const file_stat meta_stat = stat_of(m_layers[meta.layer] / meta_relative);
	record.meta_size = meta_stat.size;
	record.meta_mtime = meta_stat.mtime;
	record.meta_layer = meta.layer;
	record.meta_id = id_of(m_layers[meta.layer] / meta_relative);
	if (before) {
		watch_identity(*before, record);
	}
	if (before && same_meta(*before, record)) {
		record.has_meta = true;
		record.id = before->id;
		record.flags = before->flags;
		record.meta_error = before->meta_error;
		record.meta_checked_at = std::min(record.meta_checked_at, before->meta_checked_at);
		return record;
	}
	++m_files_read;
	const res::asset_meta_file read = res::read_asset_meta_file(m_layers[meta.layer], meta_relative);
	record.has_meta = read.present;
	if (read.meta) {
		record.id = read.meta->guid;
		record.flags = read.meta->flags;
	} else {
		record.meta_error = read.error;
	}
	return record;
}

edt::asset_batch edt::asset_database::apply_changes(std::span<const res::file_change> changes)
{
	// The walk's result would replace what this batch finds (or, before the first walk, take it for what the cache
	// knows): the batch waits for the result.
	const bool defer = m_scanning || !m_walked_once;
	const auto visible = [](const res::tag& tag, bool is_directory) -> std::optional<std::string> {
		std::optional<std::string> relative = relative_of(tag);
		if (!relative || under_hidden_folder(*relative, is_directory)) {
			return std::nullopt;
		}
		return relative;
	};
	bool walk_again = false;
	std::vector<std::string> touched;
	touched.reserve(changes.size());
	// Files (by merge key) reported as created: true when the editor wrote one of them itself.
	std::map<std::string, bool> created;
	for (const res::file_change& change : changes) {
		std::optional<std::string> now = visible(change.tag, change.is_directory);
		std::optional<std::string> was = change.kind == res::change_kind::renamed ? visible(change.old_tag, change.is_directory) : std::nullopt;
		if (!now && !was) {
			continue;
		}
		if (change.is_directory) {
			walk_again = true;
			continue;
		}
		if (defer) {
			if (m_deferred.size() < m_max_deferred) {
				res::file_change waiting = change;
				// The first walk finds the file anyway: what it finds is left to migration and gets no ID here.
				if (!m_walked_once && waiting.kind == res::change_kind::created) {
					waiting.kind = res::change_kind::modified;
				}
				m_deferred.push_back(std::move(waiting));
			} else {
				m_deferred.clear();
				m_walk_again = true;
				++m_changes_dropped;
			}
			continue;
		}
		if (now) {
			if (change.kind == res::change_kind::created && !res::is_asset_meta_sidecar(*now)) {
				bool& own = created[layer_merge_key(*now, m_case_insensitive)];
				own = own || change.self;
			}
			touched.push_back(std::move(*now));
		}
		if (was) {
			touched.push_back(std::move(*was));
		}
	}
	if (defer) {
		if (walk_again) {
			m_walk_again = true;
		}
		// A walk that failed or was cancelled for good left the database behind: this batch walks again.
		if (!m_scanning && m_walk_again && m_scan_number > 0) {
			rebuild();
		}
		return {};
	}

	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	m_ids = {};
	// By merge key: on Windows "A.png" and "a.png" are one file.
	std::map<std::string, std::string> files;
	for (std::string& relative : touched) {
		if (res::is_asset_meta_sidecar(relative)) {
			relative.resize(res::asset_meta_owner(relative).size());
		}
		// A binary file or its .resource that came or went changes what the desc beside it says of its pair: look at it again.
		if (const auto [parent, name] = split_last(relative); is_desc_binary_name(name)) {
			if (const std::optional<std::string> owner = res::desc_binary_owner_name(name)) {
				std::string desc = joined(parent, *owner);
				std::string desc_key = lookup.key_of(desc);
				files.emplace(std::move(desc_key), std::move(desc));
			}
		}
		// A desc that came or went decides whether its binary files are assets (res::is_desc_binary_entry): look at them again.
		if (relative.ends_with(".desc")) {
			const std::string stem = relative.substr(0, relative.size() - std::string_view{ ".desc" }.size());
			for (const char* suffix : { ".bin", ".bin.new" }) {
				std::string binary = stem + suffix;
				if (res::desc_binary_owner_name(binary.substr(binary.find_last_of('/') + 1))) {
					std::string binary_key = lookup.key_of(binary);
					files.emplace(std::move(binary_key), std::move(binary));
				}
			}
		}
		std::string key = lookup.key_of(relative);
		files.emplace(std::move(key), std::move(relative));
	}

	asset_batch batch;
	std::vector<asset_record> gone;
	std::vector<std::string> came;
	std::vector<std::pair<std::string, bool>> new_files;
	const std::vector<asset_orphan> orphans_before = m_orphans;
	bool records_changed = false;
	bool ids_changed = false;
	for (const auto& file : files) {
		const std::string& owner_key = file.first;
		const std::string& relative = file.second;
		const std::string event_key = res::tag::make(relative).string();
		std::vector<std::string> existing;
		std::string gone_hash;
		if (m_case_insensitive) {
			const auto [first, last] = m_by_folded.equal_range(lookup.key_of(event_key));
			for (auto it = first; it != last; ++it) {
				if (m_records.contains(it->second)) {
					existing.push_back(it->second);
				}
			}
		} else if (m_records.contains(event_key)) {
			existing.push_back(event_key);
		}
		for (const std::string& key : existing) {
			if (m_force_meta.erase(lookup.key_of(key)) > 0) {
				m_records.at(key).meta_size = -1;
			}
		}
		m_force_meta.erase(lookup.key_of(event_key));
		std::optional<asset_record> now = look_up(relative, lookup, [this, &existing](const std::string& key) -> const asset_record* {
			if (const auto found = m_records.find(key); found != m_records.end()) {
				return &found->second;
			}
			// The same file under another letter case: its stamps decide what is carried over.
			return existing.empty() ? nullptr : &m_records.at(existing.front());
		});
		// A record of the file under another letter case than the one on the disk now is gone.
		for (const std::string& key : existing) {
			if (now && key == now->path.string()) {
				continue;
			}
			const auto old = m_records.find(key);
			unindex_id(old->second);
			if (gone_hash.empty()) {
				gone_hash = old->second.content_hash;
			}
			ids_changed = ids_changed || carries_id(old->second);
			gone.push_back(std::move(old->second));
			m_records.erase(old);
			++m_paths_revision;
			records_changed = true;
		}
		// What the file's content was, for linking an orphan back (S57-4): the record that went, else the orphan's own.
		std::string last_hash = gone_hash;
		std::erase_if(m_orphans, [&lookup, &owner_key, &last_hash](const asset_orphan& orphan) {
			const std::optional<std::string> meta = relative_of(orphan.meta_path);
			const bool owned = meta && res::is_asset_meta_sidecar(*meta) && lookup.key_of(std::string{ res::asset_meta_owner(*meta) }) == owner_key;
			if (owned && last_hash.empty()) {
				last_hash = orphan.last_hash;
			}
			return owned;
		});
		if (!now) {
			// No file the walk would list; a .resource left behind is an orphan.
			const auto [parent, name] = split_last(relative);
			const std::optional<asset_layer_lookup::folder>& folder = lookup.folder_at(parent);
			if (!folder) {
				continue;
			}
			const asset_layer_lookup::slot meta = lookup.sidecar(*folder, name);
			if (!meta.found) {
				continue;
			}
			asset_orphan orphan;
			orphan.meta_path = res::tag::make(joined(folder->relative, meta.name));
			orphan.layer = meta.layer;
			orphan.last_hash = last_hash.empty() ? take_orphan_hash(orphan.meta_path) : last_hash;
			++m_files_read;
			const res::asset_meta_file read = res::read_asset_meta_file(m_layers[meta.layer], fs_paths::path_from_utf8(meta.in_layer));
			if (read.meta) {
				orphan.id = read.meta->guid;
			}
			m_orphans.push_back(std::move(orphan));
			continue;
		}
		const std::string key = now->path.string();
		if (const auto made = created.find(owner_key); made != created.end()) {
			new_files.emplace_back(key, made->second);
		}
		const auto known = m_records.find(key);
		const asset_record* before = known == m_records.end() ? nullptr : &known->second;
		const bool same = before && same_stamps(*before, *now);
		if (!before) {
			came.push_back(key);
		} else if (!same) {
			batch.changed.push_back(now->path);
		}
		// A key in flight is queued again when its job ends, as the record's stamp moved (hash_next).
		if (now->content_hash.empty() && std::ranges::find(m_in_flight, key) == m_in_flight.end()
			&& std::ranges::find(m_unhashed, key) == m_unhashed.end()) {
			m_unhashed.push_back(key);
		}
		if (!before) {
			++m_paths_revision;
		}
		if (!before || !before->same_as(*now)) {
			records_changed = true;
		}
		ids_changed = ids_changed || (before ? !same_for_index(*before, *now) : carries_id(*now));
		if (before) {
			unindex_id(*before);
		}
		index_id(*now);
		note_hash(key, *now);
		m_records.insert_or_assign(key, std::move(*now));
	}

	remember_gone(gone);
	for (const auto& [key, own] : new_files) {
		queue_new_file(key, own);
	}
	pair_moves(std::move(gone), came, batch);
	std::ranges::sort(m_orphans, {}, [](const asset_orphan& orphan) { return orphan.meta_path.string(); });
	if (records_changed) {
		m_dirty = true;
	}
	if (records_changed || m_orphans != orphans_before) {
		++m_revision;
	}
	if (ids_changed) {
		++m_id_revision;
	}
	// Also a walk left owing by one that failed or was cancelled for good.
	if (walk_again || m_walk_again) {
		rebuild();
	}
	// The listings of a large folder are not kept until the next batch.
	m_ids = {};
	hash_next();
	save_when_idle();
	// Applied, not waiting behind a walk: every batch received so far is in the records (an earlier one that waited was
	// applied after the walk, before this one).
	m_applied_through = m_received_through;
	if (m_on_batch) {
		m_on_batch(batch);
	}
	if (!m_giving_ids) {
		give_pending_ids();
	}
	return batch;
}

namespace
{
	edt::asset_fix_result fix_refused(std::string why)
	{
		return edt::asset_fix_result{ false, std::move(why) };
	}

	// Reading, renaming or writing failed: an undo that hits it stays in the history to be tried again.
	edt::asset_fix_result fix_io_error(std::string why)
	{
		return edt::asset_fix_result{ false, std::move(why), true };
	}

	edt::asset_fix_result fix_done()
	{
		return edt::asset_fix_result{ true, {} };
	}

	fs::path temp_leaf_for(const fs::path& leaf)
	{
		std::random_device random;
		fs::path out{ "." };
		out += leaf;
		out += std::format(".{:08x}.tmp", random());
		return out;
	}

	// The slot of `relative` in the merged tree; not found where the walk would not list it.
	edt::asset_layer_lookup::slot slot_of(edt::asset_layer_lookup& lookup, const std::string& relative)
	{
		const auto [parent, name] = split_last(relative);
		const std::optional<edt::asset_layer_lookup::folder>& folder = lookup.folder_at(parent);
		if (!folder) {
			return {};
		}
		return lookup.merge(*folder, name);
	}

	// The .resource the walk pairs with the file `relative`, from any layer.
	edt::asset_layer_lookup::slot sidecar_of(edt::asset_layer_lookup& lookup, const std::string& relative)
	{
		const auto [parent, name] = split_last(relative);
		const std::optional<edt::asset_layer_lookup::folder>& folder = lookup.folder_at(parent);
		if (!folder) {
			return {};
		}
		return lookup.sidecar(*folder, name);
	}

	// A new file below `root`: an entry already at the name is an error and stays.
	std::string write_new_file(const fs::path& root, const std::string& relative, std::string_view text)
	{
		const fs::path path = fs_paths::path_from_utf8(relative);
		platform::beneath::pinned_root pinned{ root };
		platform::beneath::write_request request;
		request.folder = path.parent_path();
		request.leaf = path.filename();
		request.tmp_leaf = temp_leaf_for(request.leaf);
		request.data = std::as_bytes(std::span<const char>(text.data(), text.size()));
		request.replace = false;
		request.tmp_path = root / request.folder / request.tmp_leaf;
		return platform::beneath::write_beneath(pinned, request);
	}

	// Never replaces: an existing target is an error.
	std::string rename_file(const fs::path& root, const std::string& from, const std::string& to)
	{
		const fs::path source = fs_paths::path_from_utf8(from);
		const fs::path target = fs_paths::path_from_utf8(to);
		platform::beneath::pinned_root pinned{ root };
		platform::beneath::rename_request request;
		request.from_folder = source.parent_path();
		request.from_leaf = source.filename();
		request.to_folder = target.parent_path();
		request.to_leaf = target.filename();
		return platform::beneath::rename_beneath(pinned, request);
	}

	// None when `relative` below `root` still holds exactly `expected`; else why the undo cannot go on.
	std::optional<edt::asset_fix_result> unchanged_since(const fs::path& root, const std::string& relative, const std::string& expected)
	{
		const prj::project_file_text now = prj::read_project_file(root, fs_paths::path_from_utf8(relative), res::asset_meta_max_bytes);
		const std::string shown = res::tag::make(relative).string();
		if (!now.error.empty()) {
			return fix_io_error(now.error);
		}
		if (!now.exists) {
			return fix_refused(std::format("{} is gone", shown));
		}
		if (now.text != expected) {
			return fix_refused(std::format("{} changed since; it is left as it is", shown));
		}
		return std::nullopt;
	}
}

std::optional<std::string> edt::asset_database::next_undo_label() const
{
	if (m_history.empty()) {
		return std::nullopt;
	}
	return m_history.back().label;
}

void edt::asset_database::push_history(std::string label, std::function<asset_fix_result()> undo)
{
	if (m_history.size() >= max_history) {
		m_history.erase(m_history.begin());
	}
	m_history.push_back(history_entry{ std::move(label), std::move(undo), next_history_serial() });
	++m_revision;
}

edt::asset_fix_result edt::asset_database::undo_last()
{
	if (m_history.empty()) {
		return fix_refused("there is nothing to undo");
	}
	history_entry entry = std::move(m_history.back());
	m_history.pop_back();
	++m_revision;
	asset_fix_result result = entry.undo();
	if (!result.ok) {
		result.error = std::format("'{}' was not undone: {}", entry.label, result.error);
		if (result.keep) {
			m_history.push_back(std::move(entry));
		}
	}
	return result;
}

std::optional<std::uint64_t> edt::asset_database::next_undo_serial() const
{
	if (m_history.empty()) {
		return std::nullopt;
	}
	return m_history.back().serial;
}

edt::asset_batch edt::asset_database::report_self_change(std::span<const res::file_change> changes)
{
	std::vector<res::file_change> own(changes.begin(), changes.end());
	for (res::file_change& change : own) {
		change.self = true;
	}
	return apply_changes(own);
}

void edt::asset_database::refresh(const std::vector<std::string>& relatives)
{
	std::vector<res::file_change> changes;
	changes.reserve(relatives.size());
	for (const std::string& relative : relatives) {
		const std::string owner = res::is_asset_meta_sidecar(relative) ? std::string{ res::asset_meta_owner(relative) } : relative;
		// A .resource rewritten within one tick of a coarse clock keeps its size and time: it is read again anyway, also
		// by a batch deferred behind a walk or by the next walk.
		m_force_meta.insert(layer_merge_key(res::tag::make(owner).string(), m_case_insensitive));
		res::file_change change;
		change.tag = res::tag::make(relative);
		change.kind = res::change_kind::modified;
		change.self = true;
		changes.push_back(std::move(change));
	}
	// During a walk the batch waits for it and is replayed after its result, so the walk cannot bring back what it saw
	// before the fix.
	apply_changes(changes);
}

std::string edt::asset_database::take_orphan_hash(const res::tag& meta_path)
{
	const auto found = m_orphan_hashes.find(layer_merge_key(meta_path.string(), m_case_insensitive));
	if (found == m_orphan_hashes.end()) {
		return {};
	}
	std::string hash = std::move(found->second);
	m_orphan_hashes.erase(found);
	return hash;
}

edt::asset_fix_result edt::asset_database::create_meta(const res::tag& file)
{
	const std::optional<std::string> relative = relative_of(file);
	const asset_record* record = find(file);
	if (!relative || !record || m_layers.empty()) {
		return fix_refused(std::format("{} is not a file the asset database knows", file.view()));
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	const asset_layer_lookup::slot here = slot_of(lookup, *relative);
	if (record->layer != top_layer() || !here.found || here.is_dir || here.layer != top_layer()) {
		return fix_refused(std::format("{} is not a file of the project's own folder", file.view()));
	}
	if (sidecar_of(lookup, *relative).found) {
		return fix_refused(std::format("{} has a .resource already", file.view()));
	}
	res::asset_meta meta;
	meta.guid = res::generate_asset_id();
	const std::string text = res::write_asset_meta(meta);
	const fs::path root = m_layers[top_layer()];
	const std::string meta_relative = here.in_layer + std::string{ res::asset_meta_suffix };
	if (const std::string error = write_new_file(root, meta_relative, text); !error.empty()) {
		return fix_refused(std::format("the .resource of {} was not written: {}", file.view(), error));
	}
	push_history(std::format("Create .resource for {}", file.view()), [this, root, meta_relative, text]() -> asset_fix_result {
		if (std::optional<asset_fix_result> stop = unchanged_since(root, meta_relative, text)) {
			return std::move(*stop);
		}
		const fs::path path = fs_paths::path_from_utf8(meta_relative);
		platform::beneath::pinned_root pinned{ root };
		if (const std::string error = platform::beneath::remove_beneath(pinned, path.parent_path(), path.filename(), true); !error.empty()) {
			return fix_io_error(error);
		}
		refresh({ meta_relative });
		return fix_done();
	});
	refresh({ meta_relative });
	return fix_done();
}

edt::asset_fix_result edt::asset_database::link_orphan(const res::tag& meta, const res::tag& file)
{
	const std::optional<std::string> meta_relative = relative_of(meta);
	const std::optional<std::string> relative = relative_of(file);
	const auto orphan = std::ranges::find(m_orphans, meta, &asset_orphan::meta_path);
	if (!meta_relative || !relative || orphan == m_orphans.end() || m_layers.empty()) {
		return fix_refused(std::format("{} is not a .resource without its file", meta.view()));
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	const asset_layer_lookup::slot from = slot_of(lookup, *meta_relative);
	if (orphan->layer != top_layer() || !from.found || from.is_dir || from.layer != top_layer()) {
		return fix_refused(std::format("{} is not in the project's own folder", meta.view()));
	}
	const asset_record* record = find(file);
	const asset_layer_lookup::slot here = slot_of(lookup, *relative);
	if (!record || record->layer != top_layer() || !here.found || here.is_dir || here.layer != top_layer()) {
		return fix_refused(std::format("{} is not a file of the project's own folder", file.view()));
	}
	if (sidecar_of(lookup, *relative).found) {
		return fix_refused(std::format("{} has a .resource already", file.view()));
	}
	// The ID goes back only to the one file with the content the orphan's file had, as the row offered it.
	const std::string last_hash = orphan->last_hash;
	if (last_hash.empty() || record->content_hash != last_hash) {
		return fix_refused(std::format("{} does not hold what the file of {} held", file.view(), meta.view()));
	}
	const std::size_t top = top_layer();
	const auto same_content = std::ranges::count_if(m_records, [&last_hash, top](const auto& item) {
		return item.second.layer == top && !item.second.has_meta && item.second.content_hash == last_hash;
	});
	if (same_content != 1) {
		return fix_refused(std::format("more than one file of the project holds what the file of {} held", meta.view()));
	}
	const std::string target = here.in_layer + std::string{ res::asset_meta_suffix };
	const fs::path root = m_layers[top_layer()];
	if (const std::string error = rename_file(root, from.in_layer, target); !error.empty()) {
		return fix_refused(std::format("{} was not moved to {}: {}", meta.view(), file.view(), error));
	}
	// The bytes as moved: the undo moves back only what the link moved.
	const prj::project_file_text moved = prj::read_project_file(root, fs_paths::path_from_utf8(target), res::asset_meta_max_bytes);
	std::optional<std::string> bytes;
	if (moved.exists && moved.error.empty()) {
		bytes = moved.text;
	}
	push_history(std::format("Link {} to {}", meta.view(), file.view()),
		[this, root, from = from.in_layer, target, bytes, last_hash, meta]() -> asset_fix_result {
			if (!bytes) {
				return fix_refused(std::format("{} could not be read after the link", res::tag::make(target).view()));
			}
			if (std::optional<asset_fix_result> stop = unchanged_since(root, target, *bytes)) {
				return std::move(*stop);
			}
			asset_layer_lookup now(m_layers, m_case_insensitive);
			if (const asset_layer_lookup::slot taken = slot_of(now, from); taken.found && taken.layer == top_layer()) {
				return fix_refused(std::format("{} is taken again", meta.view()));
			}
			if (const std::string error = rename_file(root, target, from); !error.empty()) {
				return fix_io_error(error);
			}
			// Its file is still gone: the orphan gets back the hash it was linked by, now or when a deferred batch makes it.
			if (!last_hash.empty()) {
				m_orphan_hashes.insert_or_assign(layer_merge_key(meta.string(), m_case_insensitive), last_hash);
			}
			refresh({ target, from });
			return fix_done();
		});
	refresh({ from.in_layer, target });
	return fix_done();
}

edt::asset_fix_result edt::asset_database::new_id_for_copy(const res::tag& file)
{
	const std::optional<std::string> relative = relative_of(file);
	const asset_record* record = find(file);
	if (!relative || !record || m_layers.empty()) {
		return fix_refused(std::format("{} is not a file the asset database knows", file.view()));
	}
	if (record->layer != top_layer()) {
		return fix_refused(std::format("{} is not a file of the project's own folder", file.view()));
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	const asset_layer_lookup::slot sidecar = sidecar_of(lookup, *relative);
	if (!sidecar.found || sidecar.layer != top_layer()) {
		return fix_refused(std::format("the .resource of {} is not in the project's own folder", file.view()));
	}
	const fs::path root = m_layers[top_layer()];
	const prj::project_file_text before = prj::read_project_file(root, fs_paths::path_from_utf8(sidecar.in_layer), res::asset_meta_max_bytes);
	if (!before.error.empty()) {
		return fix_refused(before.error);
	}
	if (!before.exists) {
		return fix_refused(std::format("the .resource of {} is gone", file.view()));
	}
	res::asset_meta_result read = res::read_asset_meta(before.text);
	if (!read) {
		return fix_refused(std::format("the .resource of {} cannot be read: {}", file.view(), read.error.message));
	}
	read.meta->guid = res::generate_asset_id();
	const std::string text = res::write_asset_meta(*read.meta);
	if (const std::optional<std::string> error = prj::write_project_file(root, fs_paths::path_from_utf8(sidecar.in_layer), text)) {
		return fix_refused(*error);
	}
	push_history(std::format("New ID for {}", file.view()),
		[this, root, meta_relative = sidecar.in_layer, text, old = before.text]() -> asset_fix_result {
			if (std::optional<asset_fix_result> stop = unchanged_since(root, meta_relative, text)) {
				return std::move(*stop);
			}
			if (const std::optional<std::string> error = prj::write_project_file(root, fs_paths::path_from_utf8(meta_relative), old)) {
				return fix_io_error(*error);
			}
			refresh({ meta_relative });
			return fix_done();
		});
	refresh({ sidecar.in_layer });
	return fix_done();
}

namespace
{
	// Removes the file `relative` below `root`; the error, empty once removed.
	std::string remove_file(const fs::path& root, const std::string& relative)
	{
		const fs::path path = fs_paths::path_from_utf8(relative);
		platform::beneath::pinned_root pinned{ root };
		return platform::beneath::remove_beneath(pinned, path.parent_path(), path.filename(), true);
	}

	// The undo of a removal: `bytes` at `relative` again, never over a file that took the name meanwhile.
	edt::asset_fix_result put_back(const fs::path& root, const std::string& relative, const std::string& bytes)
	{
		const prj::project_file_text now = prj::read_project_file(root, fs_paths::path_from_utf8(relative), 0);
		if (now.exists) {
			return fix_refused(std::format("{} is taken again", res::tag::make(relative).view()));
		}
		if (const std::string error = write_new_file(root, relative, bytes); !error.empty()) {
			return fix_io_error(error);
		}
		return fix_done();
	}
}

edt::asset_fix_result edt::asset_database::delete_orphan_binary(const res::tag& file)
{
	const std::optional<std::string> relative = relative_of(file);
	const asset_record* record = find(file);
	if (!relative || !record || m_layers.empty() || !is_orphan_binary(*record)) {
		return fix_refused(std::format("{} is not a binary file without its desc", file.view()));
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	// Not found when its desc is beside it again.
	const asset_layer_lookup::slot here = slot_of(lookup, *relative);
	if (record->layer != top_layer() || !here.found || here.is_dir || here.layer != top_layer()) {
		return fix_refused(std::format("{} is not a binary file without its desc in the project's own folder", file.view()));
	}
	const fs::path root = m_layers[top_layer()];
	const auto [parent, name] = split_last(*relative);
	const std::optional<std::string> owner = res::desc_binary_owner_name(name);
	if (!owner) {
		return fix_refused(std::format("{} is not named as a desc's binary file", file.view()));
	}
	// A save of the pair writes a new binary file and its desc under this lock: while it is held, what is read below is
	// what is removed, and the undo keeps the right bytes.
	const res::desc_binary::save_lock lock(res::tag::make(joined(parent, *owner)));
	const fs::path bin_path = fs_paths::path_from_utf8(here.in_layer);
	platform::beneath::read_request request;
	request.root = root;
	request.folder = bin_path.parent_path();
	request.leaf = bin_path.filename();
	request.max_bytes = max_deleted_binary_bytes;
	std::vector<std::byte> bytes;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, bytes);
	if (read.status == platform::beneath::read_status::too_large) {
		return fix_refused(std::format("{} is not deleted: it is kept for the undo, up to {} bytes", file.view(), max_deleted_binary_bytes));
	}
	if (read.status != platform::beneath::read_status::ok || !read.stamp) {
		return fix_refused(std::format("{} is not deleted: {}", file.view(), read.error.empty() ? std::string{ "it cannot be read" } : read.error));
	}
	const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	if (!std::string_view{ text }.starts_with(std::string_view{ res::desc_binary::magic.data(), res::desc_binary::magic.size() })) {
		return fix_refused(std::format("{} changed since: it is not a desc's binary file", file.view()));
	}
	if (m_before_remove) {
		m_before_remove();
	}
	// Looked at again right before the removal: a writer outside this process does not take the lock.
	std::error_code ec;
	const fs::path desc_path = root / bin_path.parent_path() / fs_paths::path_from_utf8(*owner);
	if (fs::exists(fs::symlink_status(desc_path, ec))) {
		return fix_refused(std::format("{} is not deleted: its desc is beside it now", file.view()));
	}
	request.stamp_only = true;
	std::vector<std::byte> unused;
	const platform::beneath::read_result again = platform::beneath::read_beneath(request, unused);
	if (again.status != platform::beneath::read_status::ok || again.stamp != read.stamp) {
		return fix_refused(std::format("{} is not deleted: it changed since it was read", file.view()));
	}
	if (const std::string error = remove_file(root, here.in_layer); !error.empty()) {
		return fix_refused(std::format("{} was not deleted: {}", file.view(), error));
	}
	push_history(std::format("Delete {}", file.view()), [this, root, in_layer = here.in_layer, text]() -> asset_fix_result {
		asset_fix_result back = put_back(root, in_layer, text);
		if (back.ok) {
			refresh({ in_layer });
		}
		return back;
	});
	refresh({ here.in_layer });
	return fix_done();
}

edt::asset_fix_result edt::asset_database::remove_binary_sidecar(const res::tag& desc)
{
	const std::optional<std::string> relative = relative_of(desc);
	const asset_record* record = find(desc);
	if (!relative || !record || m_layers.empty() || record->type != "desc" || !record->binary_sidecar_beside) {
		return fix_refused(std::format("{} has no .resource of its binary file beside it", desc.view()));
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	const asset_layer_lookup::slot here = slot_of(lookup, *relative);
	if (record->layer != top_layer() || !here.found || here.is_dir || here.layer != top_layer()) {
		return fix_refused(std::format("{} is not a desc of the project's own folder", desc.view()));
	}
	const fs::path root = m_layers[top_layer()];
	const std::string sidecar = binary_sidecar_path(here.in_layer);
	const res::tag shown = res::tag::make(sidecar);
	const prj::project_file_text before = prj::read_project_file(root, fs_paths::path_from_utf8(sidecar), res::asset_meta_max_bytes);
	if (!before.exists || !before.error.empty()) {
		return fix_refused(before.error.empty() ? std::format("{} is gone", shown.view()) : before.error);
	}
	if (const std::string error = remove_file(root, sidecar); !error.empty()) {
		return fix_refused(std::format("{} was not removed: {}", shown.view(), error));
	}
	push_history(std::format("Remove {}", shown.view()), [this, root, sidecar, desc_relative = here.in_layer, text = before.text]() -> asset_fix_result {
		asset_fix_result back = put_back(root, sidecar, text);
		if (back.ok) {
			refresh({ desc_relative });
		}
		return back;
	});
	refresh({ here.in_layer });
	return fix_done();
}

void edt::asset_database::remember_gone(const std::vector<asset_record>& gone)
{
	const auto now = steady_now();
	for (const asset_record& record : gone) {
		if (!record.id && record.size > 0) {
			m_gone_without_id.push_back(gone_file{ record.size, record.mtime, record.content_hash, now });
		}
	}
}

bool edt::asset_database::matches_gone(const asset_record& record)
{
	const auto now = steady_now();
	std::erase_if(m_gone_without_id, [now](const gone_file& gone) { return now - gone.at > move_window; });
	// An empty file says nothing of where it came from.
	if (record.size == 0) {
		return false;
	}
	return std::ranges::any_of(m_gone_without_id, [&record](const gone_file& gone) {
		return gone.size == record.size && gone.mtime == record.mtime
			&& (gone.content_hash.empty() || record.content_hash.empty() || gone.content_hash == record.content_hash);
	});
}

void edt::asset_database::queue_new_file(const std::string& key, bool own)
{
	if (!m_walked_once) {
		return;
	}
	const auto found = m_records.find(key);
	if (found == m_records.end()) {
		return;
	}
	const asset_record& record = found->second;
	const std::string_view name = record.path.view().substr(record.path.view().find_last_of('/') + 1);
	if (record.layer != top_layer() || record.has_meta || res::is_ignored_asset_name(name) || matches_gone(record)
		|| is_orphan_binary(record)) {
		return;
	}
	// A desc's binary file whose desc came after it gets no ID: the batch over the desc drops its record.
	if (const std::optional<std::string> relative = relative_of(record.path);
		relative && res::is_desc_binary_entry((m_layers[record.layer] / fs_paths::path_from_utf8(*relative)).parent_path(), name, false)) {
		return;
	}
	const auto [entry, added] = m_pending_ids.try_emplace(key, pending_id{ steady_now(), own });
	if (!added) {
		entry->second.own = entry->second.own || own;
	}
}

namespace
{
	// The first file time at which a stamp is no longer racy.
	std::int64_t aged_at(std::int64_t mtime)
	{
		return mtime + std::chrono::duration_cast<fs::file_time_type::duration>(res::k_stamp_granularity).count() + 1;
	}
}

void edt::asset_database::note_hash(const std::string& key, const asset_record& record)
{
	if (record.content_hash.empty() || !racy_stamp(record.mtime, record.content_checked_at)) {
		return;
	}
	m_aging.insert_or_assign(key, aging_hash{ record.size, record.mtime });
	m_next_aging = std::min(m_next_aging, aged_at(record.mtime));
}

void edt::asset_database::rehash_aged()
{
	if (m_aging.empty()) {
		return;
	}
	const std::int64_t now = m_file_clock ? m_file_clock() : now_ticks();
	if (now < m_next_aging) {
		return;
	}
	const std::int64_t wait_tick = std::chrono::duration_cast<fs::file_time_type::duration>(poll_interval).count();
	std::int64_t next = (std::numeric_limits<std::int64_t>::max)();
	bool queued = false;
	for (auto it = m_aging.begin(); it != m_aging.end();) {
		const auto& [key, aging] = *it;
		const auto found = m_records.find(key);
		// Gone, waiting for a hash anyway, or given a new stamp: the usual way hashes it.
		if (found == m_records.end() || found->second.content_hash.empty() || found->second.size != aging.size
			|| found->second.mtime != aging.mtime) {
			it = m_aging.erase(it);
			continue;
		}
		if (racy_stamp(aging.mtime, now)) {
			next = std::min(next, aged_at(aging.mtime));
			++it;
			continue;
		}
		// A file waiting for its ID keeps its hash until it has one: that wait reads the hash.
		if (m_pending_ids.contains(key)) {
			next = std::min(next, now + wait_tick);
			++it;
			continue;
		}
		// A rewrite in the stamp's own tick has happened by now: what is read this time holds.
		if (std::ranges::find(m_reverify, key, &std::pair<std::string, std::int64_t>::first) == m_reverify.end()) {
			m_reverify.emplace_back(key, now);
		}
		queued = true;
		it = m_aging.erase(it);
	}
	m_next_aging = next;
	if (queued) {
		hash_next();
	}
}

void edt::asset_database::poll(bool force)
{
	if (!m_pending_ids.empty()) {
		const auto now = steady_now();
		if (force || now - m_last_poll >= poll_interval) {
			m_last_poll = now;
			give_pending_ids();
		}
	}
	rehash_aged();
}

void edt::asset_database::give_pending_ids()
{
	if (m_pending_ids.empty()) {
		m_ids_held_by_git = false;
	}
	if (m_pending_ids.empty() || m_giving_ids || m_scanning || !m_walked_once) {
		return;
	}
	const auto now = steady_now();
	std::optional<bool> busy;
	std::vector<std::string> ready;
	bool rehash = false;
	for (auto it = m_pending_ids.begin(); it != m_pending_ids.end();) {
		const std::string& key = it->first;
		const auto found = m_records.find(key);
		if (found == m_records.end() || found->second.layer != top_layer() || found->second.has_meta || matches_gone(found->second)) {
			m_root_guids.erase(key);
			it = m_pending_ids.erase(it);
			continue;
		}
		asset_record& record = found->second;
		const bool own = it->second.own;
		const bool is_desc = record.type == "desc";
		// A binary file is known to be a desc's (no ID) only once hashed.
		const bool binary_name = is_desc_binary_name(record.path.view().substr(record.path.view().find_last_of('/') + 1));
		if ((!own || is_desc || binary_name) && record.content_hash.empty()) {
			// A file that is never hashed (unreadable) stops waiting.
			if (now - it->second.since > pending_timeout) {
				m_root_guids.erase(key);
				it = m_pending_ids.erase(it);
			} else {
				++it;
			}
			continue;
		}
		if (is_orphan_binary(record)) {
			m_root_guids.erase(key);
			it = m_pending_ids.erase(it);
			continue;
		}
		if (is_desc && !m_root_guids.contains(key)) {
			// Hashed before it waited: hashed again for its root's "__guid", read off the main thread.
			record.content_hash.clear();
			record.desc_type.reset();
			record.references.reset();
			record.references_skipped = false;
			record.binary_ranges = false;
			record.binary_header = false;
			if (std::ranges::find(m_in_flight, key) == m_in_flight.end() && std::ranges::find(m_unhashed, key) == m_unhashed.end()) {
				m_unhashed.push_back(key);
			}
			rehash = true;
			++it;
			continue;
		}
		if (!own) {
			const std::string& hash = record.content_hash;
			// The content of a file whose .resource stayed behind: a move, linked back by the person ("Link").
			if (record.size > 0 && std::ranges::any_of(m_orphans, [&hash](const asset_orphan& orphan) {
					return !orphan.last_hash.empty() && orphan.last_hash == hash;
				})) {
				m_root_guids.erase(key);
				it = m_pending_ids.erase(it);
				continue;
			}
			const auto written = fs::file_time_type{ fs::file_time_type::duration{ record.mtime } };
			const auto age = fs::file_time_type::clock::now() - written;
			if (age < new_file_quiet_time && age > -new_file_quiet_time) {
				++it;
				continue;
			}
			if (!busy) {
				busy = git_busy();
			}
			if (*busy) {
				++it;
				continue;
			}
		}
		ready.push_back(key);
		it = m_pending_ids.erase(it);
	}
	m_ids_held_by_git = busy.value_or(false) && !m_pending_ids.empty();
	for (const std::string& key : ready) {
		give_id(key);
		m_root_guids.erase(key);
	}
	if (rehash) {
		hash_next();
	}
}

bool edt::asset_database::git_busy()
{
	if (m_vcs_busy && m_vcs_busy()) {
		return true;
	}
	const std::optional<fs::path> git = m_git_dir ? m_git_dir() : std::nullopt;
	if (!git || git->empty()) {
		return false;
	}
	std::error_code ec;
	if (fs::exists(*git / "index.lock", ec)) {
		return true;
	}
	const auto now = fs::file_time_type::clock::now();
	for (const char* name : { "index", "HEAD" }) {
		std::error_code time_ec;
		const auto written = fs::last_write_time(*git / name, time_ec);
		if (time_ec) {
			continue;
		}
		const auto age = now - written;
		if (age < git_quiet_time && age > -git_quiet_time) {
			return true;
		}
	}
	return false;
}

void edt::asset_database::give_id(const std::string& key)
{
	const auto found = m_records.find(key);
	if (found == m_records.end() || m_layers.empty() || found->second.layer != top_layer() || is_orphan_binary(found->second)) {
		return;
	}
	const std::optional<std::string> relative = relative_of(found->second.path);
	if (!relative) {
		return;
	}
	asset_layer_lookup lookup(m_layers, m_case_insensitive);
	const asset_layer_lookup::slot here = slot_of(lookup, *relative);
	if (!here.found || here.is_dir || here.layer != top_layer()) {
		return;
	}
	const fs::path root = m_layers[top_layer()];
	const std::string meta_relative = here.in_layer + std::string{ res::asset_meta_suffix };
	const bool giving = std::exchange(m_giving_ids, true);
	if (const asset_layer_lookup::slot sidecar = sidecar_of(lookup, *relative); sidecar.found) {
		// One came meanwhile, unreported: shown, never replaced.
		refresh({ sidecar.in_layer });
		m_giving_ids = giving;
		return;
	}
	res::asset_meta meta;
	meta.guid = res::generate_asset_id();
	// A desc keeps the "__guid" of its root (EPIC-57 section 8), unless a copy of it took that ID already.
	if (const auto guid = m_root_guids.find(key); found->second.type == "desc" && guid != m_root_guids.end() && guid->second) {
		const std::optional<res::asset_id> id = res::asset_id_from_text(*guid->second);
		if (id && !id->is_nil() && !m_by_id.contains(*id)) {
			meta.guid = *id;
		}
	}
	if (const std::string error = write_new_file(root, meta_relative, res::write_asset_meta(meta)); !error.empty()) {
		// One written meanwhile (by a person, another editor or git) is the file's ID: nothing to do.
		asset_layer_lookup again(m_layers, m_case_insensitive);
		if (!sidecar_of(again, *relative).found) {
			egLOG_WARN("assets", "the .resource of {} was not written: {}", key, error);
			m_giving_ids = giving;
			return;
		}
	}
	refresh({ meta_relative });
	m_giving_ids = giving;
}
