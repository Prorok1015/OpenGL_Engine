#pragma once
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/snk_api.h>
#include <snk/platform/plt_beneath.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Saves of the player (#1487, EPIC-66, ADR-12): the bytes of a slot are written under user://saves/ in a way that an
// interrupted write cannot damage, and the answer is a value, never an assert or an exception.
//
// Base only (include_base/, not installed in the SDK): save_result holds a std::string and save_options a std::function,
// which may not cross the DLL boundary of a game module by value. #1489 gives a module its access and the types a form
// that may.
namespace res {
	class folder_keeper;
	class resource_system;

	// Values are only added at the end.
	enum class save_status : std::uint8_t {
		ok,
		// The slot's name is not a name of a save, user:// is not mounted, or what is on disk at the slot is not a file.
		refused,
		io_error,
		too_large,
		// Not given since the calls of a slot run in the order they were made (#1489): kept for the values' sake.
		superseded,
		// Too many bytes are waiting to be written (k_max_queued_bytes): nothing was queued, try again.
		busy,
	};

	struct save_result {
		save_status status = save_status::ok;
		// Why, when the status is not ok; empty otherwise.
		std::string error;
		// What was written (the bytes given), for ok.
		std::uint64_t bytes = 0;
		// The file the slot had was copied to <slot>.sav.bak.
		bool backup_made = false;
		// For ok: the slot is written, but the copy of the file it replaced could not be made (why); empty otherwise. The
		// backup then still holds the generation before.
		std::string backup_error;
	};

	struct save_options {
		// Not set: a file at the slot that is not empty is a good one. Set: is the file at the slot (the bytes about to
		// become the backup) a valid save? A damaged file never replaces the backup: the backup of the last good save
		// stays, and the damaged file is overwritten. A layer that knows the format (a header with a checksum, #1488)
		// sets it. Called on the io thread; an exception is "not valid".
		std::function<bool(std::span<const std::byte>)> is_valid;
		// Not set: any file at the slot may be replaced. Set: a file it answers true for is never replaced, the write is
		// `refused` and nothing changes (a save of a newer build, which an older one must not overwrite). Called on the io
		// thread; an exception is "false".
		std::function<bool(std::span<const std::byte>)> keep_untouched;
		// The same for a file over k_max_bytes, which is not read whole: it gets the first bytes only (the envelope's magic and
		// version). Not set: such a file is replaced.
		std::function<bool(std::span<const std::byte>)> keep_untouched_by_header;
	};

	// Values are only added at the end.
	enum class load_status : std::uint8_t {
		// The slot's file was read and is whole.
		ok,
		// The slot's file is missing or damaged and its backup (<slot>.sav.bak) was read instead: it may be the save
		// before the last one, or older (see used_backup). The damaged file was set aside as .corrupt.
		ok_from_backup,
		// There is no file of the slot, and no backup.
		missing,
		// There is a file (or two), none of them whole: they were set aside as <file>.corrupt, nothing was deleted. The game
		// gets no bytes and decides what to tell the player.
		corrupt,
		// The slot's file was written by a newer build (an envelope of a version this engine does not know): left alone,
		// neither read nor replaced by an older save of its backup.
		unsupported_version,
		// A file of the slot cannot be read (a link, a failing disk, no access) and no whole one was found.
		io_error,
		// The slot's name is not a name of a save, or user:// is not mounted.
		refused,
	};

	struct load_result {
		load_status status = load_status::missing;
		// The game's bytes, for ok and ok_from_backup.
		std::vector<std::byte> bytes;
		// The game's own version of the bytes (the one given to write_enveloped), for ok and ok_from_backup: the game
		// migrates by it.
		std::uint32_t format_version = 0;
		// Why, when the status is not ok or ok_from_backup (and for ok_from_backup: why the slot's file was not used).
		std::string error;
		// The bytes are those of the backup.
		bool used_backup = false;
		// How many damaged files this read set aside as .corrupt.
		std::uint8_t set_aside = 0;
		// The backup (<slot>.sav.bak) holds a whole save, when the slot's file could not be used and the status is not
		// ok_from_backup (a save of a newer build is the one case that blocks the slot): read_backup() gives it, and
		// discard() clears the slot for a new start. Only looked at then.
		bool backup_readable = false;
	};

	// Where a test may stop a write, to leave the disk as a crash at that point would.
	enum class save_stage : int { before_read, before_replace, after_replace, set_aside_parked };

	// The service of the player's saves (not a singleton: built over the task system and the resources). The bytes are
	// opaque to it: what a save holds, and any header around it, is the caller's. Writes run on the io lane, one after
	// the other.
	//
	// A slot is a path inside user://saves/ ('/' separated, portable: see slot_problem), without an extension: the service adds .sav. Its files:
	//   <slot>.sav        the save;
	//   <slot>.sav.bak    the save before the last write;
	//   <slot>.sav.corrupt, <slot>.sav.bak.corrupt   a file read() found damaged and set aside;
	//   <slot>.sav.discarded.<stamp>, <slot>.sav.bak.discarded.<stamp>   a file discard() set aside (a file and its backup of one discard share the stamp: 13 lowercase hex digits, always above those of
	//                          the copies there are, whatever the clock says; the last k_kept_discarded copies are kept);
	//   .<slot>.sav.<random>.tmp   the bytes being written, never read as a save; the ones a crash left are removed the first
	//                          time the service writes in their folder (one process writes a profile at a time).
	// The order of a write: (1) the file now at the slot is read, (2) the new bytes go to a unique temp file, flushed,
	// then over the slot by a rename, (3) only then the file that was read is copied to <slot>.sav.bak (also by a temp file
	// and a rename). Whatever stops the write, the slot is the old file or the new one, and <slot>.sav.bak is never a copy
	// of what the slot holds before the new bytes are in place: when the disk is full, the backup keeps the generation
	// before. Nothing is followed through a link.
	class SNK_API save_service
	{
	public:
		static constexpr std::uint64_t k_max_bytes = 64ull * 1024 * 1024;
		// Bytes of the writes queued and not yet done; a write over it is `busy`.
		static constexpr std::uint64_t k_max_queued_bytes = 256ull * 1024 * 1024;
		static constexpr std::size_t k_max_slot_bytes = 200;
		static constexpr std::size_t k_max_name_bytes = 100;
		// The discarded copies of a slot kept (a file and its backup are one copy): the older ones are deleted by the next discard.
		static constexpr std::size_t k_kept_discarded = 3;
		static constexpr std::size_t k_discard_stamp_digits = 13;

		// What the queued bodies share with the service (the tickets of the slots, the queued bytes): internal.
		struct shared_state;

		save_service(ds::task_system& tasks, resource_system& resources);
		~save_service();
		save_service(const save_service&) = delete;
		save_service& operator=(const save_service&) = delete;

		// Why `slot` is not a name of a save, or empty when it is: not portable (res::portable_path_problem), not valid
		// UTF-8, over k_max_slot_bytes, a part over k_max_name_bytes, a character other than a-z, 0-9, space, '_', '-',
		// '.' and '/', a part starting with '.', or ending in .bak, .tmp, .corrupt or .discarded (those are the service's own files).
		// Names are lowercase ASCII only: slots are told apart without regard to case, so no name is "Save" and "save" at
		// once on a file system that ignores the case (NTFS, APFS), nor "\xC3\x89" and "\xC3\xA9" (É and é). Pure.
		[[nodiscard]] static std::string slot_problem(std::string_view slot);

		// Main thread (user:// is looked up here: during Play it is the test profile). The task answers with the result as a
		// value; a task cancelled before it started writes nothing. Two writes of one slot of one user:// folder are ordered
		// by their calls: when the newer one has been written, the older one that comes later is `superseded`.
		[[nodiscard]] ds::task_handle<save_result> write(std::string_view slot, std::vector<std::byte> bytes, save_options options = {});

		// write() of the game's bytes inside the envelope of res_save_envelope.h (a header with the game's own version of
		// its bytes, their size and a SHA-256), the form read() takes. The backup is made only of a file whose envelope is
		// whole. `format_version` is the game's; the game migrates by it when it reads.
		[[nodiscard]] ds::task_handle<save_result> write_enveloped(std::string_view slot, std::span<const std::byte> game_bytes,
			std::uint32_t format_version);

		// Main thread (user:// is looked up here). Reads the slot written by write_enveloped: the slot's file, and when it
		// is missing or not whole the backup. A damaged file is set aside as <file>.corrupt (the one before is replaced),
		// never deleted. The backup is a reserve, not the "previous save": after a stop between the two steps of a write,
		// or a full disk, it can be two saves old, or missing. A read sees what is on disk when it runs: after a write(),
		// wait for its handle or flush() first.
		[[nodiscard]] ds::task_handle<load_result> read(std::string_view slot);

		// read() of the backup (<slot>.sav.bak) alone, the slot's file left as it is: the way out of a slot that read() says is
		// unsupported_version (a newer build's save the player does not want to lose, or a damaged version byte). The status is
		// ok_from_backup with used_backup, or why the backup could not be read.
		[[nodiscard]] ds::task_handle<load_result> read_backup(std::string_view slot);

		// Sets the slot's file and its backup aside as <file>.discarded.<stamp> (every discard its own files; the last
		// k_kept_discarded copies are kept, older ones are deleted by the next discard): the slot is free for a new save. The
		// calls on one slot (writes and discards) run one after the other, in the order they were made, so the last one wins. The
		// answer is a save_result: ok with `bytes` the number of files set aside (0 when there was none), or io_error. A read called before it may still be queued: wait for its handle or flush() first.
		[[nodiscard]] ds::task_handle<save_result> discard(std::string_view slot);

		// Main thread: returns once every write queued so far has finished (cancel them first to make it short). Called
		// before user:// is served from other folders (Play's profile is emptied and swapped), so no write of before lands
		// in the new one.
		void flush();

		// Where a written file is not kept yet (res_folder_keeper.h): gs::saves then answers "saved" only after the keeper.
		// Set before the first save; null (a desktop): a written file is a kept one.
		void set_keeper(std::shared_ptr<folder_keeper> keeper) { m_keeper = std::move(keeper); }
		[[nodiscard]] const std::shared_ptr<folder_keeper>& keeper() const { return m_keeper; }

		// Tests only. Called on the io thread at each stage of a write; an exception stops that write there (the disk stays
		// as it was at that point) and the result is io_error.
		void set_stage_hook_for_tests(std::function<void(save_stage)> hook);
		// Tests only: the bytes that may wait to be written (k_max_queued_bytes by default).
		void set_queue_limit_for_tests(std::uint64_t bytes);
		// Tests only: called at the start of a write or a discard task ("write", "discard") before it waits for its turn on the slot;
		// set while no call is in flight.
		void set_task_start_hook_for_tests(std::function<void(std::string_view)> hook);
		// Tests only. Handed to every file the service writes (the slot, then its backup): called with the temp file written
		// and flushed, just before its rename; an exception stops that write there.
		void set_write_hook_for_tests(platform::beneath::write_hook hook);

	private:
		ds::task_handle<save_result> enqueue_write(std::string_view slot, std::vector<std::byte> bytes, std::optional<std::uint32_t> seal_with,
			save_options options);
		save_result write_now(const std::filesystem::path& root, const std::string& slot,
			std::span<const std::byte> bytes, const save_options& options);
		ds::task_handle<load_result> enqueue_read(std::string_view slot, bool backup_only);
		load_result read_now(const std::filesystem::path& root, const std::string& slot, bool backup_only);
		save_result discard_now(const std::filesystem::path& root, const std::string& slot);
		std::map<std::string, std::vector<std::filesystem::path>> discarded_copies(platform::beneath::pinned_root& pinned,
			const std::filesystem::path& folder, const std::filesystem::path& leaf, const std::filesystem::path& backup_leaf,
			std::string& error);
		std::string next_discard_stamp(platform::beneath::pinned_root& pinned, const std::filesystem::path& folder, const std::filesystem::path& leaf,
			const std::filesystem::path& backup_leaf, std::string& error);
		void run_task_start_hook(std::string_view what);
		void trim_discarded(platform::beneath::pinned_root& pinned, const std::filesystem::path& folder, const std::filesystem::path& leaf,
			const std::filesystem::path& backup_leaf, const std::string& just_made);
		void ensure_swept(platform::beneath::pinned_root& pinned, const std::filesystem::path& root, const std::filesystem::path& folder);
		void sweep_stale_temp_files(platform::beneath::pinned_root& pinned, const std::filesystem::path& folder);

		ds::task_system& m_tasks;
		resource_system& m_resources;
		std::shared_ptr<folder_keeper> m_keeper;
		// Shared with the queued bodies, which outlive a service whose tasks were cancelled: the tickets and the queued bytes.
		std::shared_ptr<shared_state> m_state;
		// Held from the ticket of a call to its submit, so the order of the tickets of a slot is that of the queue.
		std::mutex m_enqueue_mutex;
		// Held for the disk work of one write: the writes of the service run one after the other. Guards the members below.
		std::mutex m_io_mutex;
		std::set<std::string> m_swept;
		std::function<void(save_stage)> m_stage_hook;
		std::function<void(std::string_view)> m_task_start_hook;
		platform::beneath::write_hook m_write_hook;
		// After every member the bodies touch: destroyed first.
		ds::lifetime m_life;
	};
}
