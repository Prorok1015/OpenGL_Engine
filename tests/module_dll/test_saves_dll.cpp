#include <snk/game/gs_saves.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

// A module as its own shared library, linked as a game.dll is (US-66-C): it builds and reads the plain types of gs::saves
// and calls its exports, so a change of a signature or of the plain types shows up as a library that does not load or reads
// wrong. It does not check the module layout key (the app_module tests do). gs_saves_dll_tests.cpp loads it.

#if defined(_WIN32)
#define SNK_TEST_SAVES_EXPORT extern "C" __declspec(dllexport)
#else
#define SNK_TEST_SAVES_EXPORT extern "C" __attribute__((visibility("default")))
#endif

SNK_TEST_SAVES_EXPORT std::uint64_t snk_test_save(gs::saves* saves, const char* slot, const char* text, std::uint32_t version)
{
	return saves->save(slot, text, std::strlen(text), version).id;
}

SNK_TEST_SAVES_EXPORT std::uint64_t snk_test_load(gs::saves* saves, const char* slot, int backup_only)
{
	return (backup_only ? saves->load_backup(slot) : saves->load(slot)).id;
}

SNK_TEST_SAVES_EXPORT std::uint64_t snk_test_discard(gs::saves* saves, const char* slot)
{
	return saves->discard(slot).id;
}

// The status of a finished save or discard, -1 while it runs (or for a ticket that is not one).
SNK_TEST_SAVES_EXPORT int snk_test_poll_save(gs::saves* saves, std::uint64_t ticket, std::uint64_t* bytes)
{
	gs::save_outcome outcome;
	if (!saves->poll_save(gs::save_ticket{ ticket }, outcome)) return -1;
	*bytes = outcome.bytes;
	return static_cast<int>(outcome.status);
}

// The status of a finished load, -1 while it runs; the size and the game's version of what it holds.
SNK_TEST_SAVES_EXPORT int snk_test_poll_load(gs::saves* saves, std::uint64_t ticket, std::uint64_t* size, std::uint32_t* version, int* backup_readable)
{
	gs::load_outcome outcome;
	if (!saves->poll_load(gs::save_ticket{ ticket }, outcome)) return -1;
	*size = outcome.size;
	*version = outcome.format_version;
	*backup_readable = outcome.backup_readable;
	return static_cast<int>(outcome.status);
}

SNK_TEST_SAVES_EXPORT std::uint64_t snk_test_take(gs::saves* saves, std::uint64_t ticket, char* into, std::uint64_t capacity)
{
	return saves->take_loaded(gs::save_ticket{ ticket }, into, static_cast<std::size_t>(capacity));
}

SNK_TEST_SAVES_EXPORT std::uint64_t snk_test_live(gs::saves* saves)
{
	return saves->live();
}
