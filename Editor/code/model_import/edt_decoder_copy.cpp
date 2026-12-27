#include "edt_decoder_copy.h"
#include "edt_decode_codec.h"
#include "edt_file_identity.h"
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

std::string utf8_name(const fs::path& path)
{
	const std::u8string text = path.u8string();
	return std::string(text.begin(), text.end());
}

std::optional<std::vector<std::byte>> read_all(const fs::path& file)
{
	std::ifstream in(file, std::ios::binary);
	if (!in) return std::nullopt;
	std::vector<char> chars{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	if (in.bad()) return std::nullopt;
	std::vector<std::byte> bytes(chars.size());
	std::transform(chars.begin(), chars.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
	return bytes;
}

bool write_all(const fs::path& file, const std::vector<std::byte>& bytes)
{
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	if (!out) return false;
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	out.close();
	return static_cast<bool>(out);
}

// A plain file name: nothing that leaves the decoder's folder.
bool plain_name(std::string_view name)
{
	return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string_view::npos;
}

bool runtime_dll(std::string name)
{
	std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (!name.ends_with(".dll")) return false;
	for (const std::string_view prefix : { "vcruntime", "msvcp", "concrt", "ucrtbase", "clang_rt" }) {
		if (name.starts_with(prefix)) return true;
	}
	return false;
}

struct listed_file
{
	std::string name;
	std::vector<std::byte> bytes;
	std::string digest;
};

// Editors of one build at a time that can hold one copy; one more runs from it without holding it.
constexpr int k_holders = 32;

fs::path holder_file(const std::string& folder_name, int holder)
{
	return std::format("{}.{}.lock", folder_name, holder);
}

std::optional<platform::file_lock> hold(const fs::path& copies, const std::string& folder_name)
{
	for (int i = 0; i < k_holders; ++i) {
		platform::lock_attempt attempt = platform::file_lock::acquire(copies, holder_file(folder_name, i));
		if (attempt.lock) return std::move(attempt.lock);
		if (attempt.outcome == platform::lock_outcome::held) continue;
		egLOG_WARN("edt/decoder", "the copy of the decoder is not held against other editors: {}", attempt.error);
		return std::nullopt;
	}
	return std::nullopt;
}

// Also when the system does not say.
bool held_by_an_editor(const fs::path& copies, const std::string& folder_name)
{
	for (int i = 0; i < k_holders; ++i) {
		const platform::lock_outcome outcome = platform::file_lock::acquire(copies, holder_file(folder_name, i),
			platform::lock_open::existing_only).outcome;
		if (outcome != platform::lock_outcome::acquired && outcome != platform::lock_outcome::missing) return true;
	}
	return false;
}

// One editor at a time makes and removes copies. Without it nothing is removed.
std::optional<platform::file_lock> lock_copies(const fs::path& copies, const edt::copy_wait& wait)
{
	const auto started = std::chrono::steady_clock::now();
	for (;;) {
		platform::lock_attempt attempt = platform::file_lock::acquire(copies, ".lock");
		if (attempt.lock) return std::move(attempt.lock);
		if (attempt.outcome != platform::lock_outcome::held || std::chrono::steady_clock::now() - started >= std::chrono::seconds(10)) {
			egLOG_WARN("edt/decoder", "old copies of the decoder are not removed, their lock cannot be taken: {}",
				attempt.error.empty() ? std::string("another editor holds it") : attempt.error);
			return std::nullopt;
		}
		if (wait.is_over()) return std::nullopt;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
}

// Shorter than the name of a copy: a path that fits for the copy fits for this too.
std::string unique_name(std::string_view what)
{
	std::random_device random;
	return std::format("{}.{:08x}{:08x}", what, random(), random());
}

// Renamed first, so nobody starts from a folder half removed; false when a file in it is in use.
bool move_aside_and_remove(const fs::path& folder)
{
	std::error_code ec;
	const fs::path aside = folder.parent_path() / unique_name("gone");
	fs::rename(folder, aside, ec);
	if (ec) return false;
	fs::remove_all(aside, ec);
	return true;
}

bool named_by_us(const std::string& folder_name)
{
	if (folder_name.starts_with("new.") || folder_name.starts_with("gone.")) return true;
	return folder_name.size() == 64 && folder_name.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void remove_copies_nobody_holds(const fs::path& copies, const std::string& but)
{
	std::error_code ec;
	std::vector<std::string> folders;
	std::set<std::string> held_names;
	for (const fs::directory_entry& entry : fs::directory_iterator(copies, ec)) {
		std::error_code ignored;
		std::string name = utf8_name(entry.path().filename());
		if (entry.is_directory(ignored)) {
			if (named_by_us(name) && name != but) folders.push_back(std::move(name));
		} else if (name.ends_with(".lock")) {
			name.resize(name.size() - std::string_view(".lock").size());
			name.resize(std::min(name.size(), name.rfind('.')));
			if (named_by_us(name) && name != but) held_names.insert(std::move(name));
		}
	}
	for (const std::string& name : folders) {
		if (!held_by_an_editor(copies, name)) move_aside_and_remove(copies / name);
	}
	for (const std::string& name : held_names) {
		if (fs::exists(copies / name, ec) || held_by_an_editor(copies, name)) continue;
		for (int i = 0; i < k_holders; ++i) fs::remove(copies / holder_file(name, i), ec);
	}
}

// The folder a copy is written in, held like a copy and gone with this object unless it was renamed.
struct part_folder
{
	explicit part_folder(const fs::path& copies)
		: name(unique_name("new"))
		, folder(copies / name)
		, lock_file(copies / holder_file(name, 0))
		, held(hold(copies, name))
	{
	}
	~part_folder()
	{
		std::error_code ec;
		fs::remove_all(folder, ec);
		held.reset();
		fs::remove(lock_file, ec);
	}
	part_folder(const part_folder&) = delete;
	part_folder& operator=(const part_folder&) = delete;

	std::string name;
	fs::path folder;
	fs::path lock_file;
	std::optional<platform::file_lock> held;
};

} // namespace

bool edt::decoder_copy::is_there() const
{
	return std::all_of(files.begin(), files.end(), [](const copied_file& file) {
		std::error_code ec;
		return fs::file_size(file.path, ec) == file.size && !ec;
	});
}

std::optional<edt::decoder_copy> edt::make_decoder_copy(const fs::path& decoder, const fs::path& base, std::string& error,
	copy_failure* failure, const copy_wait& wait)
{
	if (failure) *failure = copy_failure::system;
	// #1158: how long hashing takes in a Debug build, measured before anything is optimized.
	const auto started = std::chrono::steady_clock::now();
	std::chrono::steady_clock::duration hashing{};
	std::uint64_t hashed_bytes = 0;
	const auto timed_digest = [&](std::span<const std::byte> bytes) {
		const auto begin = std::chrono::steady_clock::now();
		std::string digest = digest_to_hex(digest_of(bytes));
		hashing += std::chrono::steady_clock::now() - begin;
		hashed_bytes += bytes.size();
		return digest;
	};
	if (base.empty()) {
		error = "there is no folder for a copy of the decoder";
		return std::nullopt;
	}
	const fs::path source = decoder.parent_path();
	std::vector<std::string> names{ utf8_name(decoder.filename()) };
	const fs::path deps = source / (utf8_name(decoder.stem()) + ".deps");
	const std::optional<std::vector<std::byte>> listed = read_all(deps);
	if (!listed) {
		error = std::format("'{}' cannot be read", utf8_name(deps));
		return std::nullopt;
	}
	std::string line;
	for (std::size_t i = 0; i <= listed->size(); ++i) {
		const char c = i < listed->size() ? static_cast<char>((*listed)[i]) : '\n';
		if (c != '\n' && c != '\r') {
			line.push_back(c);
			continue;
		}
		if (line.empty()) continue;
		if (!plain_name(line)) {
			error = std::format("'{}' names '{}', which is no file beside the decoder", utf8_name(deps), line);
			return std::nullopt;
		}
		names.push_back(std::move(line));
		line.clear();
	}
	std::error_code ec;
	for (const fs::directory_entry& entry : fs::directory_iterator(source, ec)) {
		const std::string name = utf8_name(entry.path().filename());
		if (runtime_dll(name) && entry.is_regular_file(ec)) names.push_back(name);
	}
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());

	std::vector<listed_file> files;
	files.reserve(names.size());
	std::string manifest;
	const auto refuse = [&](copy_failure why, std::string text) {
		if (failure) *failure = why;
		error = std::move(text);
		return std::nullopt;
	};
	const auto stopped = [&] { return refuse(copy_failure::stopped, "the import ended while the decoder was copied"); };
	for (const std::string& name : names) {
		if (wait.is_over()) return stopped();
		std::optional<std::vector<std::byte>> bytes = read_all(source / fs::path(std::u8string(name.begin(), name.end())));
		if (!bytes) {
			error = std::format("'{}' beside the decoder cannot be read", name);
			return std::nullopt;
		}
		std::string digest = timed_digest(*bytes);
		manifest += name + " " + digest + "\n";
		files.push_back({ name, std::move(*bytes), std::move(digest) });
	}
	std::vector<std::byte> manifest_bytes(manifest.size());
	std::transform(manifest.begin(), manifest.end(), manifest_bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
	const std::string key = digest_to_hex(digest_of(manifest_bytes));
	// One folder of copies per decoder: the shipped one and the test build do not remove each other's.
	const fs::path copies = base / decoder.stem();
	const fs::path folder = copies / key;
	const auto file_in_copy = [&folder](const std::string& name) { return folder / fs::path(std::u8string(name.begin(), name.end())); };

	const auto copy_is_whole = [&] {
		for (const listed_file& file : files) {
			const std::optional<std::vector<std::byte>> copied = read_all(file_in_copy(file.name));
			if (!copied || timed_digest(*copied) != file.digest) return false;
		}
		return true;
	};
	const auto copy_has_every_file = [&] {
		return std::all_of(files.begin(), files.end(), [&](const listed_file& file) {
			std::error_code ignored;
			return fs::file_size(file_in_copy(file.name), ignored) == file.bytes.size() && !ignored;
		});
	};
	const auto gone = [&] { return refuse(copy_failure::taken_away, std::format("the copy in '{}' was removed while it was made", utf8_name(folder))); };
	const std::optional<platform::file_lock> only_one = lock_copies(copies, wait);
	if (wait.is_over()) return stopped();
	std::optional<platform::file_lock> held = hold(copies, key);
	if (!copy_is_whole()) {
		const part_folder part(copies);
		fs::create_directories(part.folder, ec);
		if (ec) {
			error = std::format("cannot make the folder '{}': {}", utf8_name(part.folder), ec.message());
			return std::nullopt;
		}
		for (const listed_file& file : files) {
			if (wait.is_over()) return stopped();
			const fs::path target = part.folder / fs::path(std::u8string(file.name.begin(), file.name.end()));
			if (write_all(target, file.bytes)) continue;
			if (!fs::exists(part.folder, ec)) return gone();
			error = std::format("cannot write '{}'", utf8_name(target));
			return std::nullopt;
		}
		// Windows renames no folder while a file in it is open: a decoder that runs from the old copy, a virus scanner that
		// reads the new one for a moment.
		constexpr int k_attempts = 20;
		for (int attempt = 1;; ++attempt) {
			if (copy_has_every_file() && copy_is_whole()) break;
			std::error_code ignored;
			ec.clear();
			const bool free = !fs::exists(folder, ignored) || move_aside_and_remove(folder);
			if (free) {
				fs::rename(part.folder, folder, ec);
				if (!ec) break;
				if (!fs::exists(part.folder, ignored)) return gone();
			}
			if (attempt == k_attempts) {
				return refuse(copy_failure::in_use, free ? std::format("the new copy cannot be put in '{}' now: {}", utf8_name(folder), ec.message())
					: std::format("the copy in '{}' is damaged and in use by another process", utf8_name(folder)));
			}
			if (wait.is_over()) return stopped();
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		if (!copy_is_whole()) {
			if (!copy_has_every_file()) return gone();
			return refuse(copy_failure::in_use, std::format("the copy in '{}' cannot be read now", utf8_name(folder)));
		}
	}
	if (only_one) remove_copies_nobody_holds(copies, key);

	decoder_copy copy{ file_in_copy(utf8_name(decoder.filename())), folder, {}, nullptr };
	copy.files.reserve(files.size());
	for (const listed_file& file : files) copy.files.push_back({ file_in_copy(file.name), file.bytes.size() });
	if (held) copy.in_use = std::make_shared<const platform::file_lock>(std::move(*held));
	const auto ms = [](std::chrono::steady_clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
	egLOG_INFO("edt/decoder", "copy of the decoder: {} files, {} bytes hashed in {} ms, {} ms in all", files.size(), hashed_bytes,
		ms(hashing), ms(std::chrono::steady_clock::now() - started));
	return copy;
}

fs::path edt::decoder_copy_base()
{
#if defined(_WIN32)
	const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
	if (size == 0) return {};
	std::wstring value(size, L'\0');
	value.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size));
	if (value.empty()) return {};
	return fs::path(value) / "snk" / "decoder";
#else
	return {};
#endif
}

bool edt::is_loader_failure(int exit_code)
{
	switch (static_cast<std::uint32_t>(exit_code)) {
	case 0xC0000135u:	// STATUS_DLL_NOT_FOUND
	case 0xC0000022u:	// STATUS_ACCESS_DENIED
	case 0xC0000142u:	// STATUS_DLL_INIT_FAILED
	case 0xC000007Bu:	// STATUS_INVALID_IMAGE_FORMAT
	case 0xC0000139u:	// STATUS_ENTRYPOINT_NOT_FOUND
		return true;
	default:
		return false;
	}
}
