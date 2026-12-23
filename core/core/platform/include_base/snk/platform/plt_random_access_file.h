#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <snk/common/snk_api.h>

// Base only (include_base/, not installed in the SDK).
namespace platform
{
	// A regular file kept open for reading at any offset from any thread: a read carries its own offset and there is no shared
	// position. Windows: held without FILE_SHARE_WRITE and FILE_SHARE_DELETE, so nobody replaces the file meanwhile.
	class SNK_API random_access_file
	{
	public:
		// None, with `error` set, when `path` cannot be opened or is not a regular file.
		static std::optional<random_access_file> open(const std::filesystem::path& path, std::string& error);

		random_access_file(random_access_file&& other) noexcept;
		random_access_file& operator=(random_access_file&& other) noexcept;
		random_access_file(const random_access_file&) = delete;
		random_access_file& operator=(const random_access_file&) = delete;
		~random_access_file();

		// The size when it was opened.
		std::uint64_t size() const { return m_size; }
		// Fills all of `out` from `offset`. Empty on success, else why not: the end of the file is an error.
		std::string read_at(std::uint64_t offset, std::span<std::byte> out) const;

	private:
		random_access_file(std::intptr_t handle, std::uint64_t size) : m_handle(handle), m_size(size) {}
		void close() noexcept;

		std::intptr_t m_handle = -1;
		std::uint64_t m_size = 0;
	};
}
