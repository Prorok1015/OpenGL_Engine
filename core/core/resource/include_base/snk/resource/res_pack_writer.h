#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <snk/common/snk_api.h>
#include <snk/platform/plt_random_access_file.h>
#include <snk/resource/res_pack.h>

namespace res
{
	// Writes a pack (res_pack.h) under a name of its own next to its target and moves it into place only when it is on the
	// disk, opens and every entry matches its hash, so a failed cook leaves the pack that was there. The same entries in the same order give the same bytes: neither a time nor a path
	// of this machine goes in.
	class SNK_API pack_writer
	{
	public:
		explicit pack_writer(std::filesystem::path target);
		// Removes what was written unless finish() succeeded.
		~pack_writer();
		pack_writer(const pack_writer&) = delete;
		pack_writer& operator=(const pack_writer&) = delete;

		// `entry` without offset, sizes, codec and sha256, which are filled in; its dependencies may name entries added later.
		// Compressed when that makes it clearly smaller.
		// Empty on success, else why not; nothing more can be added then.
		std::string add(pack_entry entry, std::span<const std::byte> bytes);
		// `project`: the text of the project's manifest, a JSON object. Empty on success, else why not.
		std::string finish(const std::string& engine, const std::string& project);

		std::uint64_t bytes_written() const { return m_position; }
		// As they were written, in the order of add().
		const std::vector<pack_entry>& entries() const { return m_manifest.entries; }

	private:
		std::string write(std::span<const std::byte> bytes);
		std::string fail(std::string why);
		void discard() noexcept;

		std::filesystem::path m_target;
		std::filesystem::path m_staged;
		std::optional<platform::new_file> m_out;
		std::uint64_t m_position = 0;
		pack_manifest m_manifest;
		std::string m_error;
		bool m_finished = false;
	};
}
