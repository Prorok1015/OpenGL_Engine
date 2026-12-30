#pragma once
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace res { class save_service; }

// The saves of the player, as a game module reaches them (#1489, EPIC-66, ADR-12). Everything that crosses the boundary
// of a module is plain data (the three structs below, in the module layout key) and the exported functions of gs::saves:
// no std::string, vector or callback goes through it. The bytes of a save are the game's own (the engine puts its envelope
// around them, with the game's version of them); the module gives them in its memory and takes them back into its memory.
//
// A call returns a ticket at once and the engine does the disk work on its io lane; the module asks again each frame
// (poll_save, poll_load, ...) from the main thread. A ticket is valid until its result is taken (a poll that returns true
// for a write or a discard; take_loaded or drop for a load), and then no longer: a second poll, take or drop of it is false
// or 0. At most k_max_tickets are alive at a time; a call over that gets the ticket 0 and does nothing (no file is
// touched). A load that finds no bytes (missing, corrupt, ...) is not released by itself: its ticket goes with the first
// poll_load that returns true, or with drop. The engine drops every ticket when a Play session starts or ends (drop_all),
// so what a game forgets does not pile up. A ticket kept across it answers its next poll once (#2262): a write or a discard
// that had finished with its result, anything else with io_error; the bytes of a load are gone.
//
// Writes and discards of one slot run one after the other in the order of the calls: the last call wins (a discard then a
// save leaves the save, a save then a discard leaves the slot free). A load sees what is on disk when it runs.
namespace gs {
	inline constexpr std::size_t k_save_text_bytes = 160;

	struct save_ticket {
		std::uint64_t id = 0;
		constexpr bool valid() const noexcept { return id != 0; }
	};

	// Values are only added at the end; they are those of res::save_status.
	enum class save_state : std::uint8_t {
		ok,
		// The name is not a name of a save, user:// is not mounted, or the file at the slot must stay as it is (a save of a
		// newer build, or what is not a file).
		refused,
		io_error,
		too_large,
		// Not given: the calls of a slot run in the order they were made. The value stays.
		superseded,
		// Too many bytes wait to be written: nothing was queued, try again.
		busy,
	};

	// The result of save() and discard(). Fixed size, no padding the engine leaves unset.
	struct save_outcome {
		save_state status = save_state::ok;
		// save(): the file the slot had was copied to the backup.
		std::uint8_t backup_made = 0;
		// save(): the slot was written, the backup of the file it replaced could not be made (`error` says why).
		std::uint8_t backup_failed = 0;
		std::uint8_t reserved[5] = {};
		// save(): the bytes written (with the envelope's header); discard(): the number of files set aside.
		std::uint64_t bytes = 0;
		// Why, when the status is not ok (or the backup failed); UTF-8, zero-terminated, cut when longer.
		char error[k_save_text_bytes] = {};
	};

	// Values are only added at the end; they are those of res::load_status.
	enum class load_state : std::uint8_t {
		// The slot's file was read and is whole.
		ok,
		// The slot's file was missing or damaged and its backup was read: it can be older than the save before the last.
		ok_from_backup,
		// There is no file of the slot, and no backup.
		missing,
		// No whole file: the damaged ones were set aside as .corrupt (nothing is deleted). Tell the player.
		corrupt,
		// The slot's file was written by a newer build: left as it is. See backup_readable, load_backup and discard.
		unsupported_version,
		// A file cannot be read (a link, a failing disk) and no whole one was found.
		io_error,
		// The name is not a name of a save, or user:// is not mounted.
		refused,
	};

	// The result of load() and load_backup(); the game's bytes stay in the engine until take_loaded.
	struct load_outcome {
		load_state status = load_state::missing;
		std::uint8_t used_backup = 0;
		// The backup holds a whole save while the slot's file cannot be used (unsupported_version): offer "load the backup".
		std::uint8_t backup_readable = 0;
		// How many damaged files this read set aside.
		std::uint8_t set_aside = 0;
		// The game's own version of its bytes (the one given to save()); the game migrates by it.
		std::uint32_t format_version = 0;
		// The size of the game's bytes: take_loaded needs a buffer of at least that.
		std::uint64_t size = 0;
		char error[k_save_text_bytes] = {};
	};

	// Built by the engine into the storage of the application (get it from there); main thread only.
	class SNK_API saves {
	public:
		static constexpr std::size_t k_max_tickets = 64;

		explicit saves(res::save_service& service);
		~saves();
		saves(const saves&) = delete;
		saves& operator=(const saves&) = delete;

		// Writes the game's `size` bytes (copied now) as the slot `slot` (a name like "profiles/a/slot1", lowercase letters,
		// digits, space, '_', '-', '.' and '/': the engine adds .sav) with the game's version of them. The ticket 0: a null
		// slot or bytes, or too many tickets.
		save_ticket save(const char* slot, const void* bytes, std::size_t size, std::uint32_t format_version);
		// Reads the slot: its file, and when it is missing or damaged its backup.
		save_ticket load(const char* slot);
		// Reads the backup alone, the slot's file left as it is.
		save_ticket load_backup(const char* slot);
		// Sets the slot's file and its backup aside as <file>.discarded.<stamp>: the slot is free for a new save. The
		// engine keeps the last 3 discarded copies of a slot and deletes the older ones.
		save_ticket discard(const char* slot);

		// false while the result is not there (and for a ticket that is not a save() or discard() ticket, or no longer
		// valid); true once, with the result, and the ticket is gone.
		bool poll_save(save_ticket ticket, save_outcome& out);
		// false while the result is not there (and for a ticket that is not a load ticket); true with the result. The ticket
		// stays valid while the game's bytes wait for take_loaded (size > 0); without bytes it is gone with the answer.
		bool poll_load(save_ticket ticket, load_outcome& out);
		// Copies the game's bytes of a finished load into `destination` (the module's memory, `capacity` bytes) and ends the
		// ticket; returns their number. 0 and the ticket stays when the buffer is smaller than load_outcome::size (or
		// null), or the ticket is not a load ticket with bytes.
		std::size_t take_loaded(save_ticket ticket, void* destination, std::size_t capacity);
		// Forgets a ticket whatever it holds: the result (and the bytes) are dropped, a write that is running still finishes.
		void drop(save_ticket ticket);
		// Ends every ticket: none is alive, and each answers one more poll (above; the 256 newest of them). For the engine,
		// which calls it when a Play session starts or ends: a module never calls it.
		void drop_all();
		// The tickets alive now.
		std::size_t live() const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
