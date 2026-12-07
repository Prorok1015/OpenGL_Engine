#include "edt_decoded_model_adapter.h"
#include "edt_process_decoder.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/resource/res_pretty_json.h>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {

// The bytes of the model and what decides how they decode. The side files are not in it: a hit reads again only the files
// the scan listed, so a file the model names that was missing at the first load is not looked for until the bytes change.
// What the editor accepts of a decoder's answer, apart from the decoder's own build: 2 = embedded textures named by their
// index (#1206). A cached answer of another format is never reused.
constexpr std::string_view k_answer_format = "answer-2";

// The whole file, when it has exactly `size` bytes.
std::optional<std::vector<std::byte>> read_exactly(const fs::path& path, std::uintmax_t size)
{
	std::error_code ec;
	const std::uintmax_t on_disk = fs::file_size(path, ec);
	if (ec || on_disk != size) return std::nullopt;
	std::ifstream in(path, std::ios::binary);
	if (!in) return std::nullopt;
	std::vector<std::byte> bytes(static_cast<std::size_t>(size));
	if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
	return bytes;
}

// What process_decoder::import asks the decoder for `source`.
edt::decode_request import_request(const edt::import_source& source)
{
	edt::decode_request request;
	request.mode = edt::decode_request::mode_kind::import;
	request.source_path = source.path;
	request.limits = source.limits;
	request.boundary = source.boundary;
	request.memory_folder = source.memory_folder;
	request.on_disk = source.on_disk;
	request.settings = source.settings;
	return request;
}

}

edt::decoded_model_adapter::decoded_model_adapter(desc::desc_system& descs, res::resource_system& resources, decoder_steps decoder)
	: m_descs(descs)
	, m_resources(resources)
	, m_decoder(std::move(decoder))
{
}

std::string edt::decoded_model_adapter::cache_key(const std::string& decoder_version,
	const std::vector<std::byte>& model, const import_source& source)
{
	const std::string settings = boost::json::serialize(model_settings_json(source.settings));
	return std::format("{}|{}|{}|{}/{}/{}|{}|{}|{}|{}", k_answer_format, decoder_version,
		edt::digest_to_hex(edt::digest_of(model)), source.limits.max_total_bytes, source.limits.max_file_bytes,
		source.limits.max_files, source.on_disk ? 1 : 0, settings, fs_paths::generic_utf8_of(source.boundary),
		fs_paths::generic_utf8_of(source.path));
}

edt::decoded_model_adapter::decoder_steps edt::decoded_model_adapter::steps_of(std::shared_ptr<const process_decoder> decoder)
{
	return edt::steps_of(std::move(decoder));
}

std::string edt::decoded_model_adapter::memory_folder_of(const res::tag& tag)
{
	const std::string below = res::sanitize_relative_path(std::string(tag.path()) + std::string(tag.name()));
	return "__models/" + std::string(tag.protocol()) + "/" + below + "/";
}

std::shared_ptr<res::resource_entry> edt::decoded_model_adapter::deserialize(const res::tag& tag, const std::vector<std::byte>& raw_data) const
{
	const auto refuse = [&tag](std::string_view why) {
		return std::runtime_error(std::format("model '{}' is not loaded: {}", tag.view(), why));
	};
	if (const std::string why = m_decoder.unavailable_reason ? m_decoder.unavailable_reason() : std::string{}; !why.empty()) {
		throw refuse(why);
	}
	if (raw_data.size() > k_max_person_source_bytes) {
		throw refuse(std::format("the model file of {} bytes exceeds {} ({})", raw_data.size(), limit_text(k_max_person_source_bytes), k_step_source));
	}

	import_source source;
	source.preloaded = &raw_data;
	source.memory_folder = memory_folder_of(tag);
	// What decides is the file the bytes were read from, never a file of the same name: memory:// holds what was made
	// at runtime (the editor keeps it in the project's cache), so its models go by their bytes too.
	std::optional<res::disk_file> file;
	if (tag.protocol() != res::tag::memory) {
		std::string differs;
		file = m_resources.disk_file_holding(tag, raw_data, differs);
		if (!differs.empty()) {
			egLOG_WARN("edt/decoder", "model '{}' goes to the decoder as its bytes alone, it may name no other file: {}",
				tag.view(), differs);
		}
	}
	if (file) {
		std::error_code ec;
		source.boundary = fs::weakly_canonical(file->root, ec);
		if (ec) source.boundary = file->root.lexically_normal();
		source.path = std::move(file->file);
	} else {
		source.path = fs_paths::path_from_utf8(source.memory_folder) / fs_paths::path_from_utf8(tag.name());
		source.on_disk = false;
	}

	// The decoder's own errors (it failed, was killed, its answer was refused) name the model too.
	const auto step = [&refuse](auto&& call) {
		try {
			return call();
		} catch (const std::runtime_error& e) {
			throw refuse(e.what());
		} catch (const res::non_finite_number& e) {
			throw refuse(e.what());
		}
	};
	const std::string version = m_decoder.version ? m_decoder.version() : std::string{};
	const std::string key = version.empty() ? std::string{} : cache_key(version, raw_data, source);

	// Held through the scan too: a second load of the model waits for the first and finds its import.
	const std::shared_ptr<std::mutex> lock = folder_lock(source.memory_folder);
	const std::lock_guard folder_guard(*lock);
	std::optional<import_intermediate> imported;
	if (!key.empty()) {
		std::string problem;
		imported = cached(key, source, problem);
		if (!problem.empty()) {
			egLOG_WARN("edt/decoder", "the earlier decode of '{}' was refused, it is decoded again: {}", tag.view(), problem);
		}
	}
	if (!imported) {
		const std::vector<res::tag> made_before = forget(source.memory_folder);
		source.deadline = std::chrono::steady_clock::now() + k_deadline;
		source.time_limit = k_deadline;
		const model_file_scan found = step([&] { return m_decoder.scan(source, nullptr); });
		if (!found.ok()) throw refuse(found.error);
		source.allowed = &found.files;

		if (const std::optional<res::tag> left = erase_memory_folder(m_resources, source.memory_folder, &made_before)) {
			throw refuse(std::format("'{}', left in memory:// by an earlier load of the model, cannot be removed", left->view()));
		}
		source.deadline = std::chrono::steady_clock::now() + k_deadline;
		source.time_limit = k_deadline;
		imported = step([&] { return m_decoder.import(source, nullptr); });
		if (!imported->error.empty()) throw refuse(imported->error);
		// Only an import whose every resource has its digest is reused: a hit compares the bytes in memory:// with them.
		if (!key.empty() && imported->created_digests.size() == imported->created_tags.size()) {
			remember(source.memory_folder, cached_decode{ key, found, *imported });
		}
	}

	std::shared_ptr<desc::desc_base> instance = m_descs.create_instance("prefab_desc", imported->prefab_tag);
	if (!instance) throw refuse("the prefab of the model cannot be made");
	instance->deserialize(m_descs, imported->prefab_json);
	m_resources.register_alias(tag, imported->prefab_tag);
	return instance;
}

std::optional<edt::import_intermediate> edt::decoded_model_adapter::cached(const std::string& key, const import_source& source, std::string& problem) const
{
	cached_decode decode;
	{
		const std::lock_guard guard(m_cache_mutex);
		const auto found = m_cache.find(source.memory_folder);
		if (found == m_cache.end() || found->second.key != key) return std::nullopt;
		decode = found->second;
	}
	// A side file that changed (or is gone) is a new model to decode, not a refusal.
	for (const referenced_file& file : decode.scan.files) {
		const std::optional<std::vector<std::byte>> bytes = read_exactly(file.path, file.size);
		if (!bytes || !file.hashed || digest_of(*bytes) != file.digest) return std::nullopt;
	}

	// What is in memory:// now is read back as a decoder's answer, and checked as one: anyone may change those files.
	const decode_request request = import_request(source);
	const std::uintmax_t blob_limit = static_cast<std::uintmax_t>(request.limits.max_file_bytes) * k_decoder_answer_factor;
	decode_bundle answer;
	answer.manifest["kind"] = "import";
	answer.manifest["import"] = to_json(decode.imported);
	for (const res::tag& resource : decode.imported.created_tags) {
		// As the resource system serves it now, whichever resolver serves memory:// (#1086).
		std::optional<std::vector<std::byte>> bytes{ std::in_place };
		const platform::beneath::read_result read = m_resources.read_now(resource, blob_limit, *bytes);
		if (read.status == platform::beneath::read_status::too_large) {
			problem = std::format("'{}' exceeds {} per resource ({})", resource.view(), limit_text(blob_limit), k_step_decoder_answer);
			return std::nullopt;
		}
		// Gone (erased, or the folder was swept): decoded again like a model seen for the first time.
		if (read.status != platform::beneath::read_status::ok) return std::nullopt;
		// A resource that still passes the checks of an answer but is not what the decoder made is not taken either.
		const auto stored = std::find_if(decode.imported.created_digests.begin(), decode.imported.created_digests.end(),
			[&resource](const auto& entry) { return entry.first == resource; });
		if (stored == decode.imported.created_digests.end() || stored->second != digest_of(*bytes)) {
			problem = std::format("'{}' is not what the decoder stored", resource.view());
			return std::nullopt;
		}
		answer.blobs.push_back(bundle_blob{ std::string(resource.view()), std::move(*bytes) });
	}
	return accept_import_answer(answer, request, problem);
}

void edt::decoded_model_adapter::remember(const std::string& folder, cached_decode decode) const
{
	const std::lock_guard guard(m_cache_mutex);
	m_cache.insert_or_assign(folder, std::move(decode));
}

std::vector<res::tag> edt::decoded_model_adapter::forget(const std::string& folder) const
{
	const std::lock_guard guard(m_cache_mutex);
	const auto found = m_cache.find(folder);
	if (found == m_cache.end()) return {};
	std::vector<res::tag> made = std::move(found->second.imported.created_tags);
	m_cache.erase(found);
	return made;
}

std::shared_ptr<std::mutex> edt::decoded_model_adapter::folder_lock(const std::string& folder) const
{
	const std::lock_guard guard(m_folder_locks_mutex);
	std::shared_ptr<std::mutex>& lock = m_folder_locks[folder];
	if (!lock) lock = std::make_shared<std::mutex>();
	return lock;
}

std::vector<std::byte> edt::decoded_model_adapter::serialize(const res::tag& tag, const std::shared_ptr<res::resource_entry>&) const
{
	throw std::logic_error(std::format("model '{}' cannot be written: models are read only", tag.view()));
}
