#include <snk/platform/plt_random_access_file.h>
#include <snk/common/fs_paths.h>
#include <snk/platform/plt_link_check.h>
#include <algorithm>
#include <format>
#include <system_error>
#include <utility>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
	// One system call takes at most this much: ReadFile counts in 32 bits, and pread on Linux stops below 2 GiB.
	constexpr std::size_t k_chunk = std::size_t{ 1 } << 30;

	std::string end_of_file_error()
	{
		return "the file ends before the data";
	}

	void close_handle(std::intptr_t& handle) noexcept
	{
		if (handle == -1) {
			return;
		}
#if defined(_WIN32)
		::CloseHandle(reinterpret_cast<HANDLE>(handle));
#else
		::close(static_cast<int>(handle));
#endif
		handle = -1;
	}

	std::string last_error()
	{
#if defined(_WIN32)
		return std::system_category().message(static_cast<int>(::GetLastError()));
#else
		return std::generic_category().message(errno);
#endif
	}
}

std::optional<platform::random_access_file> platform::random_access_file::open(const fs::path& path, std::string& error)
{
	error.clear();
#if defined(_WIN32)
	const auto fail = [&](DWORD code) {
		error = std::format("cannot open '{}': {}", fs_paths::utf8_of(path), std::system_category().message(static_cast<int>(code)));
		return std::nullopt;
	};
	const fs::path long_path = platform::beneath::long_path_if_needed(path);
	const HANDLE handle = ::CreateFileW(long_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return fail(::GetLastError());
	}
	random_access_file file{ reinterpret_cast<std::intptr_t>(handle), 0 };
	if (::GetFileType(handle) != FILE_TYPE_DISK) {
		error = std::format("'{}' is not a regular file", fs_paths::utf8_of(path));
		return std::nullopt;
	}
	LARGE_INTEGER size{};
	if (!::GetFileSizeEx(handle, &size)) {
		return fail(::GetLastError());
	}
	file.m_size = static_cast<std::uint64_t>(size.QuadPart);
#else
	const auto fail = [&](int code) {
		error = std::format("cannot open '{}': {}", fs_paths::utf8_of(path), std::generic_category().message(code));
		return std::nullopt;
	};
	// O_NONBLOCK: a FIFO at the name cannot hold the game; it is refused below as not a regular file.
	const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) {
		return fail(errno);
	}
	random_access_file file{ static_cast<std::intptr_t>(fd), 0 };
	struct stat information{};
	if (::fstat(fd, &information) != 0) {
		return fail(errno);
	}
	if (!S_ISREG(information.st_mode)) {
		error = std::format("'{}' is not a regular file", fs_paths::utf8_of(path));
		return std::nullopt;
	}
	file.m_size = static_cast<std::uint64_t>(information.st_size);
#endif
	return file;
}

std::string platform::random_access_file::read_at(std::uint64_t offset, std::span<std::byte> out) const
{
	if (offset > m_size || out.size() > m_size - offset) {
		return end_of_file_error();
	}
	while (!out.empty()) {
		const std::size_t wanted = std::min(out.size(), k_chunk);
#if defined(_WIN32)
		OVERLAPPED at{};
		at.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
		at.OffsetHigh = static_cast<DWORD>(offset >> 32);
		DWORD read = 0;
		if (!::ReadFile(reinterpret_cast<HANDLE>(m_handle), out.data(), static_cast<DWORD>(wanted), &read, &at)) {
			const DWORD code = ::GetLastError();
			return code == ERROR_HANDLE_EOF ? end_of_file_error() : std::system_category().message(static_cast<int>(code));
		}
#else
		static_assert(sizeof(off_t) >= 8, "a pack may be larger than 2 GiB");
		const ssize_t read = ::pread(static_cast<int>(m_handle), out.data(), wanted, static_cast<off_t>(offset));
		if (read < 0) {
			if (errno == EINTR) {
				continue;
			}
			return std::generic_category().message(errno);
		}
#endif
		if (read == 0) {
			return end_of_file_error();
		}
		out = out.subspan(static_cast<std::size_t>(read));
		offset += static_cast<std::uint64_t>(read);
	}
	return {};
}

platform::random_access_file::random_access_file(random_access_file&& other) noexcept
	: m_handle(std::exchange(other.m_handle, -1)), m_size(std::exchange(other.m_size, 0))
{
}

platform::random_access_file& platform::random_access_file::operator=(random_access_file&& other) noexcept
{
	if (this != &other) {
		close();
		m_handle = std::exchange(other.m_handle, -1);
		m_size = std::exchange(other.m_size, 0);
	}
	return *this;
}

platform::random_access_file::~random_access_file()
{
	close();
}

void platform::random_access_file::close() noexcept
{
	close_handle(m_handle);
}

std::optional<platform::new_file> platform::new_file::create(const fs::path& path, std::string& error)
{
	error.clear();
#if defined(_WIN32)
	const fs::path long_path = platform::beneath::long_path_if_needed(path);
	const HANDLE handle = ::CreateFileW(long_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	const bool made = handle != INVALID_HANDLE_VALUE;
	const auto kept = reinterpret_cast<std::intptr_t>(handle);
#else
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
	const bool made = fd >= 0;
	const auto kept = static_cast<std::intptr_t>(fd);
#endif
	if (!made) {
		error = std::format("cannot create '{}': {}", fs_paths::utf8_of(path), last_error());
		return std::nullopt;
	}
	return new_file{ kept };
}

std::string platform::new_file::write_at(std::uint64_t offset, std::span<const std::byte> bytes)
{
	while (!bytes.empty()) {
		const std::size_t wanted = std::min(bytes.size(), k_chunk);
#if defined(_WIN32)
		OVERLAPPED at{};
		at.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
		at.OffsetHigh = static_cast<DWORD>(offset >> 32);
		DWORD written = 0;
		if (!::WriteFile(reinterpret_cast<HANDLE>(m_handle), bytes.data(), static_cast<DWORD>(wanted), &written, &at)) {
			return last_error();
		}
#else
		const ssize_t written = ::pwrite(static_cast<int>(m_handle), bytes.data(), wanted, static_cast<off_t>(offset));
		if (written < 0) {
			if (errno == EINTR) {
				continue;
			}
			return last_error();
		}
#endif
		if (written == 0) {
			return "nothing was written";
		}
		bytes = bytes.subspan(static_cast<std::size_t>(written));
		offset += static_cast<std::uint64_t>(written);
	}
	return {};
}

std::string platform::new_file::flush()
{
#if defined(_WIN32)
	const bool flushed = ::FlushFileBuffers(reinterpret_cast<HANDLE>(m_handle)) != 0;
#else
	const bool flushed = ::fsync(static_cast<int>(m_handle)) == 0;
#endif
	return flushed ? std::string{} : last_error();
}

platform::new_file::new_file(new_file&& other) noexcept : m_handle(std::exchange(other.m_handle, -1))
{
}

platform::new_file& platform::new_file::operator=(new_file&& other) noexcept
{
	if (this != &other) {
		close_handle(m_handle);
		m_handle = std::exchange(other.m_handle, -1);
	}
	return *this;
}

platform::new_file::~new_file()
{
	close_handle(m_handle);
}
