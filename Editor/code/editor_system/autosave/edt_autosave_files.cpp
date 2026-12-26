#include "edt_autosave_files.h"
#include <snk/common/ds/ds_type_id.hpp>
#include <snk/common/fs_paths.h>
#include <snk/platform/plt_beneath.h>
#include <snk/project/prj_json_text.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <exception>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <system_error>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstring>
#include <unistd.h>
#endif

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	// File names stay well below the 255 bytes most file systems allow, with room for the meta suffix and a temp name.
	// A payload of format 3 is 17 longer and its temp file 22 more, still below 255.
	constexpr std::size_t k_max_name = 160;
	constexpr std::size_t k_payload_digits = 16;
	constexpr std::size_t k_max_meta_bytes = 64 * 1024;
	constexpr std::size_t k_max_entries = 4096;

	std::string one_file_name(std::string_view path)
	{
		std::string out;
		out.reserve(path.size());
		for (const char c : path) {
			const auto byte = static_cast<unsigned char>(c);
			const bool plain = byte >= 0x20 && byte != 0x7f && std::string_view{ "%/\\:<>|?*\"" }.find(c) == std::string_view::npos;
			if (plain) {
				out.push_back(c);
			} else {
				out += std::format("%{:02X}", static_cast<unsigned>(byte));
			}
		}
		if (out.size() > k_max_name) {
			// The tail names the file best; the hash of the whole path keeps two long names apart.
			std::size_t start = out.size() - (k_max_name - 17);
			const auto inside = [&out](std::size_t at) {
				const bool continuation = (static_cast<unsigned char>(out[at]) & 0xC0) == 0x80;
				const bool escape_digit = out[at - 1] == '%' || (at >= 2 && out[at - 2] == '%');
				return continuation || escape_digit;
			};
			while (start < out.size() && inside(start)) ++start;
			out = std::format("{}~{:016x}", out.substr(start), ds::fnv1a_64(path));
		}
		// A leading dot would hide the file, and "." or ".." is no file name at all.
		if (!out.empty() && out.front() == '.') {
			out = "%2E" + out.substr(1);
		}
		return out;
	}

	std::uint64_t random_number()
	{
		thread_local std::mt19937_64 random{ std::random_device{}() };
		return random();
	}

	std::string temp_leaf_of(const fs::path& leaf)
	{
		return std::format(".{}.{:016x}.tmp", fs_paths::utf8_of(leaf.filename()), random_number());
	}

	std::string write_one(platform::beneath::pinned_root& root, const fs::path& relative, std::span<const std::byte> data)
	{
		platform::beneath::write_request request;
		request.folder = relative.parent_path();
		request.leaf = relative.filename();
		request.tmp_leaf = fs_paths::path_from_utf8(temp_leaf_of(request.leaf));
		request.data = data;
		request.durable = true;
		request.replace = true;
		request.tmp_path = root.path() / request.folder / request.tmp_leaf;
		return platform::beneath::write_beneath(root, request);
	}

	std::string remove_one(platform::beneath::pinned_root& root, const fs::path& relative)
	{
		std::error_code ec;
		if (fs::symlink_status(root.path() / relative, ec).type() == fs::file_type::not_found) {
			return {};
		}
		return platform::beneath::remove_beneath(root, relative.parent_path(), relative.filename(), true);
	}

	struct record_state
	{
		std::mutex mutex;
		// Each write takes a number when it starts and leaves it when it commits (under the mutex), so that a removal put off
		// until later can tell that content asked for after it has come; a write that failed brought none.
		std::atomic<std::uint64_t> started = 0;
		std::uint64_t committed = 0;
	};

	// The state of a record, shared by whoever writes or removes it now; its entry goes with the last of them.
	std::shared_ptr<record_state> record_of(const fs::path& cache_root, std::string_view file)
	{
		static std::mutex guard;
		static std::map<std::string, std::weak_ptr<record_state>, std::less<>> records;
		const std::string key = fs_paths::utf8_of(cache_root) + '|' + std::string(file);
		// Made before the guard and dropped after it: the deleter takes it, also when the block of the pointer cannot be made.
		const std::shared_ptr<record_state> made(new record_state, [key](record_state* state) {
			const std::lock_guard lock(guard);
			const auto found = records.find(key);
			if (found != records.end() && found->second.expired()) records.erase(found);
			delete state;
		});
		const std::lock_guard lock(guard);
		auto& slot = records[key];
		if (std::shared_ptr<record_state> held = slot.lock()) return held;
		slot = made;
		return made;
	}

	// What the meta of `file` on disk tells. Not told: it is there and could not be read or parsed, so any payload of
	// the record may be the one it names.
	struct meta_look
	{
		bool told = false;
		std::string payload;
	};

	meta_look look_at_meta(const fs::path& cache_root, std::string_view file)
	{
		const fs::path meta = fs_paths::path_from_utf8(edt::autosave_meta_of(file));
		platform::beneath::read_request request;
		request.root = cache_root;
		request.folder = meta.parent_path();
		request.leaf = meta.filename();
		request.max_bytes = k_max_meta_bytes;
		std::vector<std::byte> bytes;
		const platform::beneath::read_status status = platform::beneath::read_beneath(request, bytes).status;
		if (status == platform::beneath::read_status::missing) return { true, {} };
		if (status != platform::beneath::read_status::ok) return {};
		const std::optional<edt::autosave_meta> read = edt::parse_autosave_meta(
			std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
		if (!read) return {};
		const std::string_view leaf = edt::autosave_leaf_of(file);
		if (read->payload.empty()) return { true, std::string(leaf) };
		return { true, edt::is_autosave_payload_of(leaf, read->payload) ? read->payload : std::string{} };
	}

	// Every payload of the record but `keep`; the first that cannot be removed is told. A name with a meta of its own is
	// another record's: "a.desc.<16 hex>" can be a document's own name.
	std::string remove_payloads(platform::beneath::pinned_root& root, const fs::path& folder, std::string_view leaf,
		std::string_view keep)
	{
		const platform::beneath::list_result listed = platform::beneath::list_beneath(root, folder, k_max_entries);
		if (!listed.error.empty()) return listed.error;
		if (listed.truncated) return std::format("the folder holds more than {} files", k_max_entries);
		std::vector<std::string> names;
		names.reserve(listed.entries.size());
		for (const platform::beneath::listed_entry& entry : listed.entries) {
			names.push_back(fs_paths::utf8_of(fs::path(entry.name)));
		}
		std::string out;
		for (const std::string& name : names) {
			if (name == keep || !edt::is_autosave_payload_of(leaf, name)) continue;
			if (name != leaf && std::ranges::find(names, edt::autosave_meta_of(name)) != names.end()) continue;
			if (std::string error = remove_one(root, folder / fs_paths::path_from_utf8(name)); out.empty()) out = std::move(error);
		}
		return out;
	}

	// The record is held by the caller.
	std::string remove_record(const fs::path& cache_root, std::string_view file)
	{
		platform::beneath::pinned_root root{ cache_root };
		const meta_look named = look_at_meta(cache_root, file);
		if (std::string error = remove_one(root, fs_paths::path_from_utf8(edt::autosave_meta_of(file))); !error.empty()) {
			return error;
		}
		const fs::path folder = fs_paths::path_from_utf8(file).parent_path();
		const std::string_view leaf = edt::autosave_leaf_of(file);
		std::string out;
		// By name first: a folder that cannot be listed whole must not keep what the meta named.
		if (!named.payload.empty()) {
			std::error_code ec;
			const fs::path own_meta = root.path() / folder / fs_paths::path_from_utf8(edt::autosave_meta_of(named.payload));
			if (named.payload == leaf || !fs::exists(fs::symlink_status(own_meta, ec))) {
				out = remove_one(root, folder / fs_paths::path_from_utf8(named.payload));
			}
		}
		std::string swept = remove_payloads(root, folder, leaf, {});
		return out.empty() ? swept : out;
	}
}

std::string edt::autosave_source_text(const res::tag& source)
{
	if (!source.is_valid()) return {};
	return source.protocol() == res::tag::default_protocol() ? std::string(source.relative()) : std::string(source.view());
}

bool edt::is_autosave_kind(std::string_view kind)
{
	return std::ranges::find(k_autosave_kinds, kind) != k_autosave_kinds.end();
}

bool edt::is_autosave_session_name(std::string_view name)
{
	return name.size() == 32 && std::ranges::all_of(name, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string edt::autosave_session_folder(std::string_view session)
{
	return std::format("{}/{}", k_autosave_folder, one_file_name(session));
}

std::string edt::autosave_file_of(std::string_view session, std::string_view kind, const res::tag& source)
{
	const std::string text = autosave_source_text(source);
	return std::format("{}/{}/{}", autosave_session_folder(session), one_file_name(kind),
		text.empty() ? std::string{ "untitled" } : one_file_name(text));
}

std::string_view edt::autosave_leaf_of(std::string_view file)
{
	const std::size_t slash = file.rfind('/');
	return slash == std::string_view::npos ? file : file.substr(slash + 1);
}

std::optional<res::tag> edt::autosave_source_tag(std::string_view text)
{
	if (text.empty() || text.find("://") != std::string_view::npos || text.front() == '/') return std::nullopt;
	for (const char c : text) {
		const auto byte = static_cast<unsigned char>(c);
		if (byte < 0x20 || byte == 0x7f || c == '\\' || c == ':') return std::nullopt;
	}
	std::size_t start = 0;
	while (start <= text.size()) {
		const std::size_t end = (std::min)(text.find('/', start), text.size());
		const std::string_view part = text.substr(start, end - start);
		if (part.empty() || part == "." || part == "..") return std::nullopt;
		start = end + 1;
	}
	res::tag tag = res::tag::make(text);
	if (!tag.is_valid() || autosave_source_text(tag) != text) return std::nullopt;
	return tag;
}

std::string edt::autosave_meta_text(const autosave_meta& meta)
{
	json::object root;
	root["format"] = meta.format;
	root["source"] = meta.source;
	root["kind"] = meta.kind;
	root["generation"] = meta.generation;
	root["saved_at"] = meta.saved_at;
	root["session"] = meta.session;
	root["host"] = meta.host;
	root["payload_size"] = meta.payload_size;
	root["payload_sha256"] = meta.payload_sha256;
	if (!meta.payload.empty()) root["payload"] = meta.payload;
	if (meta.source_size) {
		root["source_size"] = *meta.source_size;
		root["source_sha256"] = meta.source_sha256;
	}
	return prj::to_indented_json(root);
}

std::optional<edt::autosave_meta> edt::parse_autosave_meta(std::string_view text)
{
	boost::system::error_code ec;
	const json::value root = json::parse(text, ec);
	if (ec || !root.is_object()) return std::nullopt;
	const json::object& object = root.as_object();
	const auto string_of = [&object](std::string_view key) -> const json::string* {
		const json::value* found = object.if_contains(key);
		return found && found->is_string() ? &found->as_string() : nullptr;
	};
	const auto number_of = [&object](std::string_view key) -> std::optional<std::uint64_t> {
		const json::value* found = object.if_contains(key);
		if (!found) return std::nullopt;
		if (found->is_uint64()) return found->as_uint64();
		if (found->is_int64() && found->as_int64() >= 0) return static_cast<std::uint64_t>(found->as_int64());
		return std::nullopt;
	};
	const std::optional<std::uint64_t> format = number_of("format");
	const json::string* source = string_of("source");
	const json::string* kind = string_of("kind");
	const std::optional<std::uint64_t> generation = number_of("generation");
	const json::string* saved_at = string_of("saved_at");
	const json::string* session = string_of("session");
	const json::string* host = string_of("host");
	const std::optional<std::uint64_t> payload_size = number_of("payload_size");
	const json::string* payload_sha256 = string_of("payload_sha256");
	const json::string* payload = string_of("payload");
	const bool named = format && *format == static_cast<std::uint64_t>(k_autosave_meta_format);
	if (!format || (!named && *format != static_cast<std::uint64_t>(k_autosave_format)) || (named && !payload) || !source || !kind || !generation || !saved_at || !session || !host
		|| !payload_size || !payload_sha256) {
		return std::nullopt;
	}
	autosave_meta meta;
	meta.format = static_cast<int>(*format);
	if (named) meta.payload = std::string(*payload);
	meta.source = std::string(*source);
	meta.kind = std::string(*kind);
	meta.generation = *generation;
	meta.saved_at = std::string(*saved_at);
	meta.session = std::string(*session);
	meta.host = std::string(*host);
	meta.payload_size = *payload_size;
	meta.payload_sha256 = std::string(*payload_sha256);
	meta.source_size = number_of("source_size");
	if (const json::string* sha = string_of("source_sha256")) meta.source_sha256 = std::string(*sha);
	return meta;
}

const std::string& edt::autosave_session_id()
{
	static const std::string session = autosave_new_session_id();
	return session;
}

std::string edt::autosave_new_session_id()
{
	std::random_device random;
	std::string out;
	for (int part = 0; part < 4; ++part) {
		out += std::format("{:08x}", static_cast<std::uint32_t>(random()));
	}
	return out;
}

std::string edt::this_host_name()
{
	std::string name;
#if defined(_WIN32)
	wchar_t buffer[256]{};
	DWORD size = static_cast<DWORD>(std::size(buffer));
	bool named = ::GetComputerNameExW(ComputerNameDnsHostname, buffer, &size) != FALSE;
	if (!named) {
		size = static_cast<DWORD>(std::size(buffer));
		named = ::GetComputerNameW(buffer, &size) != FALSE;
	}
	if (named && size < std::size(buffer)) {
		name = fs_paths::utf8_of(fs::path(std::wstring(buffer, size)));
	}
#else
	char buffer[256]{};
	if (::gethostname(buffer, sizeof(buffer) - 1) == 0) {
		name = std::string(buffer, ::strnlen(buffer, sizeof(buffer) - 1));
	}
#endif
	if (name.size() > 255) {
		std::size_t end = 255;
		while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;
		name.resize(end);
	}
	return name;
}

std::string edt::autosave_session_text(const autosave_session_info& info)
{
	json::object root;
	root["format"] = info.format;
	root["session"] = info.session;
	root["host"] = info.host;
	root["pid"] = info.pid;
	root["started_at"] = info.started_at;
	root["locked"] = info.locked;
	return prj::to_indented_json(root);
}

std::optional<edt::autosave_session_info> edt::parse_autosave_session(std::string_view text)
{
	boost::system::error_code ec;
	json::parse_options options;
	options.max_depth = 8;
	const json::value root = json::parse(text, ec, {}, options);
	if (ec || !root.is_object()) return std::nullopt;
	const json::object& object = root.as_object();
	const json::value* format = object.if_contains("format");
	const json::value* session = object.if_contains("session");
	const json::value* host = object.if_contains("host");
	const json::value* pid = object.if_contains("pid");
	const json::value* started_at = object.if_contains("started_at");
	const json::value* locked = object.if_contains("locked");
	const bool format_ok = format && ((format->is_int64() && format->as_int64() == k_autosave_format)
		|| (format->is_uint64() && format->as_uint64() == static_cast<std::uint64_t>(k_autosave_format)));
	if (!format_ok || !session || !session->is_string() || !host || !host->is_string() || !locked || !locked->is_bool()) {
		return std::nullopt;
	}
	autosave_session_info info;
	info.session = std::string(session->as_string());
	info.host = std::string(host->as_string());
	if (pid && pid->is_int64()) info.pid = pid->as_int64();
	else if (pid && pid->is_uint64() && pid->as_uint64() <= static_cast<std::uint64_t>(INT64_MAX)) info.pid = static_cast<std::int64_t>(pid->as_uint64());
	if (started_at && started_at->is_string()) info.started_at = std::string(started_at->as_string());
	info.locked = locked->as_bool();
	return info;
}

std::string edt::autosave_time_now()
{
	return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}

bool edt::is_autosave_payload_of(std::string_view leaf, std::string_view name)
{
	if (name == leaf) return true;
	if (name.size() != leaf.size() + 1 + k_payload_digits || !name.starts_with(leaf) || name[leaf.size()] != '.') return false;
	return std::ranges::all_of(name.substr(leaf.size() + 1), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string edt::autosave_payload_of(std::string_view file, const autosave_meta& meta)
{
	if (meta.payload.empty()) return std::string(file);
	return std::string(file.substr(0, file.size() - autosave_leaf_of(file).size())) + meta.payload;
}

std::string edt::write_autosave_files(const fs::path& cache_root, std::string_view file, std::span<const std::byte> data,
	autosave_meta meta, const std::function<std::string(autosave_write_point)>& hook)
{
	const std::shared_ptr<record_state> record = record_of(cache_root, file);
	const std::uint64_t ticket = ++record->started;
	const std::lock_guard held(record->mutex);
	const fs::path relative = fs_paths::path_from_utf8(file);
	platform::beneath::pinned_root root{ cache_root };
	if (std::string error = platform::beneath::make_folders_beneath(root, relative.parent_path()); !error.empty()) {
		return error;
	}
	const std::string_view leaf = autosave_leaf_of(file);
	// What the meta on disk names stays until the new meta is in place.
	if (const meta_look previous = look_at_meta(cache_root, file); previous.told) {
		static_cast<void>(remove_payloads(root, relative.parent_path(), leaf, previous.payload));
	}

	meta.format = k_autosave_meta_format;
	meta.payload = std::format("{}.{:016x}", leaf, random_number());
	const fs::path payload = relative.parent_path() / fs_paths::path_from_utf8(meta.payload);
	if (hook) {
		if (std::string refused = hook(autosave_write_point::before_payload); !refused.empty()) return refused;
	}
	if (std::string error = write_one(root, payload, data); !error.empty()) {
		return error;
	}
	if (hook) {
		if (std::string refused = hook(autosave_write_point::before_meta); !refused.empty()) {
			static_cast<void>(remove_one(root, payload));
			return refused;
		}
	}
	const std::string text = autosave_meta_text(meta);
	const auto* first = reinterpret_cast<const std::byte*>(text.data());
	if (std::string error = write_one(root, fs_paths::path_from_utf8(autosave_meta_of(file)),
			std::span<const std::byte>(first, text.size())); !error.empty()) {
		static_cast<void>(remove_one(root, payload));
		return error;
	}
	record->committed = (std::max)(record->committed, ticket);
	if (hook && !hook(autosave_write_point::before_cleanup).empty()) return {};
	static_cast<void>(remove_payloads(root, relative.parent_path(), leaf, meta.payload));
	return {};
}

std::string edt::write_autosave_file(const fs::path& cache_root, std::string_view file, std::string_view text)
{
	try {
		const fs::path relative = fs_paths::path_from_utf8(file);
		platform::beneath::pinned_root root{ cache_root };
		if (std::string error = platform::beneath::make_folders_beneath(root, relative.parent_path()); !error.empty()) {
			return error;
		}
		const auto* first = reinterpret_cast<const std::byte*>(text.data());
		return write_one(root, relative, std::span<const std::byte>(first, text.size()));
	} catch (const std::exception& error) {
		return error.what();
	} catch (...) {
		return "an unknown error";
	}
}

std::string edt::remove_autosave_file(const fs::path& cache_root, std::string_view file)
{
	try {
		platform::beneath::pinned_root root{ cache_root };
		return remove_one(root, fs_paths::path_from_utf8(file));
	} catch (const std::exception& error) {
		return error.what();
	} catch (...) {
		return "an unknown error";
	}
}

std::string edt::remove_autosave_tree(const fs::path& cache_root, std::string_view name)
{
	try {
		platform::beneath::pinned_root root{ cache_root };
		return platform::beneath::remove_tree_beneath(root, fs_paths::path_from_utf8(k_autosave_folder), fs_paths::path_from_utf8(name));
	} catch (const std::exception& error) {
		return error.what();
	} catch (...) {
		return "an unknown error";
	}
}

std::string edt::remove_autosave_files(const fs::path& cache_root, std::string_view file)
{
	try {
		const std::shared_ptr<record_state> record = record_of(cache_root, file);
		const std::lock_guard held(record->mutex);
		return remove_record(cache_root, file);
	} catch (const std::exception& error) {
		return error.what();
	} catch (...) {
		return "an unknown error";
	}
}

std::optional<std::string> edt::try_remove_autosave_files(const fs::path& cache_root, std::string_view file)
{
	try {
		const std::shared_ptr<record_state> record = record_of(cache_root, file);
		const std::unique_lock held(record->mutex, std::try_to_lock);
		if (!held) return std::nullopt;
		return remove_record(cache_root, file);
	} catch (const std::exception& error) {
		return error.what();
	} catch (...) {
		return "an unknown error";
	}
}

std::function<std::string()> edt::deferred_autosave_removal(const fs::path& cache_root, std::string_view file)
{
	std::shared_ptr<record_state> record = record_of(cache_root, file);
	const std::uint64_t requested = record->started;
	return [cache_root, file = std::string(file), record = std::move(record), requested]() -> std::string {
		try {
			const std::lock_guard held(record->mutex);
			if (record->committed > requested) return {};
			return remove_record(cache_root, file);
		} catch (const std::exception& error) {
			return error.what();
		} catch (...) {
			return "an unknown error";
		}
	};
}
