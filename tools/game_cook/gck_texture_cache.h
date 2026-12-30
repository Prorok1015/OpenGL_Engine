#pragma once
#include <snk/image/img_ktx2.h>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gck
{
	// The compressed textures of earlier cooks, one file each, in a folder of the project that may be deleted at any time
	// (#2103). A file is found by what it was made of; a damaged one is not found.
	class texture_cache
	{
	public:
		explicit texture_cache(std::filesystem::path folder) : m_folder(std::move(folder)) {}

		static std::string key_of(std::string_view picture_sha256, img::block_format wanted);

		std::optional<std::vector<std::byte>> find(const std::string& key);
		// Not being able to write is no error: the next cook compresses again.
		void store(const std::string& key, std::span<const std::byte> texture);
		// Removes the files neither found nor stored since this object was made: their pictures changed or are gone.
		void forget_unused();

	private:
		std::filesystem::path m_folder;
		std::set<std::string> m_used;
	};
}
