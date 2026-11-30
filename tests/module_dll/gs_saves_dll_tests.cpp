#include <boost/test/unit_test.hpp>
#include "../test_scene_env.hpp"
#include "../test_temp_dir.hpp"
#include <snk/game/gs_saves.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/res_save_envelope.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// The player's saves across the module boundary (US-66-C): a module of test_saves_dll.cpp builds the plain results and
// calls the exports of gs::saves with its own buffers.

namespace {

constexpr int OK = static_cast<int>(gs::save_state::ok);
constexpr int LOAD_OK = static_cast<int>(gs::load_state::ok);
constexpr int LOAD_MISSING = static_cast<int>(gs::load_state::missing);
constexpr int LOAD_FROM_BACKUP = static_cast<int>(gs::load_state::ok_from_backup);
constexpr int LOAD_CORRUPT = static_cast<int>(gs::load_state::corrupt);
constexpr int LOAD_UNSUPPORTED = static_cast<int>(gs::load_state::unsupported_version);

struct saves_module
{
	using save_fn = std::uint64_t (*)(gs::saves*, const char*, const char*, std::uint32_t);
	using load_fn = std::uint64_t (*)(gs::saves*, const char*, int);
	using discard_fn = std::uint64_t (*)(gs::saves*, const char*);
	using poll_save_fn = int (*)(gs::saves*, std::uint64_t, std::uint64_t*);
	using poll_load_fn = int (*)(gs::saves*, std::uint64_t, std::uint64_t*, std::uint32_t*, int*);
	using take_fn = std::uint64_t (*)(gs::saves*, std::uint64_t, char*, std::uint64_t);
	using live_fn = std::uint64_t (*)(gs::saves*);

	saves_module()
	{
#if defined(_WIN32)
		handle = ::LoadLibraryW(std::filesystem::path(SNK_TEST_SAVES_DLL_PATH).c_str());
		BOOST_REQUIRE(handle != nullptr);
		const auto symbol = [this](const char* name) { return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle), name)); };
#else
		handle = ::dlopen(SNK_TEST_SAVES_DLL_PATH, RTLD_NOW | RTLD_LOCAL);
		BOOST_REQUIRE_MESSAGE(handle != nullptr, ::dlerror());
		const auto symbol = [this](const char* name) { return ::dlsym(handle, name); };
#endif
		save = reinterpret_cast<save_fn>(symbol("snk_test_save"));
		load = reinterpret_cast<load_fn>(symbol("snk_test_load"));
		discard = reinterpret_cast<discard_fn>(symbol("snk_test_discard"));
		poll_save = reinterpret_cast<poll_save_fn>(symbol("snk_test_poll_save"));
		poll_load = reinterpret_cast<poll_load_fn>(symbol("snk_test_poll_load"));
		take = reinterpret_cast<take_fn>(symbol("snk_test_take"));
		live = reinterpret_cast<live_fn>(symbol("snk_test_live"));
		BOOST_REQUIRE(save && load && discard && poll_save && poll_load && take && live);
	}

	~saves_module()
	{
		if (!handle) return;
#if defined(_WIN32)
		::FreeLibrary(static_cast<HMODULE>(handle));
#else
		::dlclose(handle);
#endif
	}

	void* handle = nullptr;
	save_fn save = nullptr;
	load_fn load = nullptr;
	discard_fn discard = nullptr;
	poll_save_fn poll_save = nullptr;
	poll_load_fn poll_load = nullptr;
	take_fn take = nullptr;
	live_fn live = nullptr;
};

struct saves_dll_fixture : test_util::ram_res_env
{
	saves_dll_fixture()
	{
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	}

	int finished_save(std::uint64_t ticket, std::uint64_t* bytes = nullptr)
	{
		pump();
		std::uint64_t written = 0;
		const int status = module.poll_save(&api, ticket, &written);
		if (bytes) *bytes = written;
		return status;
	}

	struct loaded {
		int status = -1;
		std::uint64_t size = 0;
		std::uint32_t version = 0;
		int backup_readable = 0;
		std::string bytes;
	};

	loaded load_bytes(const char* slot, bool backup_only = false)
	{
		const std::uint64_t ticket = module.load(&api, slot, backup_only ? 1 : 0);
		pump();
		loaded result;
		result.status = module.poll_load(&api, ticket, &result.size, &result.version, &result.backup_readable);
		if (result.size > 0) {
			result.bytes.assign(result.size, '\0');
			BOOST_TEST(module.take(&api, ticket, result.bytes.data(), result.bytes.size()) == result.size);
		}
		return result;
	}

	std::filesystem::path slot_file(const char* suffix = ".sav") const { return dir.path() / "saves" / (std::string("slot") + suffix); }

	void save_twice()
	{
		BOOST_REQUIRE(finished_save(module.save(&api, "slot", "first", 3)) == OK);
		BOOST_REQUIRE(finished_save(module.save(&api, "slot", "second", 4)) == OK);
	}

	static void flip_byte(const std::filesystem::path& file, std::size_t at)
	{
		std::string content;
		{
			std::ifstream in(file, std::ios::binary);
			content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		BOOST_REQUIRE(at < content.size());
		content[at] = static_cast<char>(content[at] ^ 0x5A);
		std::ofstream(file, std::ios::binary | std::ios::trunc) << content;
	}

	test_util::temp_dir dir{ "gs_saves_dll" };
	res::save_service service{ tasks, *rs };
	gs::saves api{ service };
	saves_module module;
};

}

BOOST_FIXTURE_TEST_SUITE(GsSavesDllTests, saves_dll_fixture)

BOOST_AUTO_TEST_CASE(AModuleSavesAndLoadsThroughTheExportsIntoItsOwnBuffer)
{
	const std::uint64_t writing = module.save(&api, "profiles/a/slot1", "from the module", 5);
	BOOST_REQUIRE(writing != 0u);
	BOOST_TEST(finished_save(writing) == OK);
	BOOST_TEST(module.live(&api) == 0u);

	const std::uint64_t reading = module.load(&api, "profiles/a/slot1", 0);
	pump();
	std::uint64_t size = 0;
	std::uint32_t version = 0;
	int backup_readable = 0;
	BOOST_REQUIRE(module.poll_load(&api, reading, &size, &version, &backup_readable) == LOAD_OK);
	BOOST_TEST(size == 15u);
	BOOST_TEST(version == 5u);
	BOOST_TEST(module.live(&api) == 1u);

	char small[4] = {};
	BOOST_TEST(module.take(&api, reading, small, sizeof(small)) == 0u);
	std::string buffer(size, '\0');
	BOOST_TEST(module.take(&api, reading, buffer.data(), buffer.size()) == size);
	BOOST_TEST(buffer == "from the module");
	BOOST_TEST(module.take(&api, reading, buffer.data(), buffer.size()) == 0u);
	BOOST_TEST(module.live(&api) == 0u);
}

BOOST_AUTO_TEST_CASE(AModuleDiscardsASlotAndItIsMissing)
{
	BOOST_REQUIRE(finished_save(module.save(&api, "slot", "bytes", 1)) == OK);
	std::uint64_t moved = 0;
	BOOST_TEST(finished_save(module.discard(&api, "slot"), &moved) == OK);
	BOOST_TEST(moved == 1u);

	const std::uint64_t reading = module.load(&api, "slot", 0);
	pump();
	std::uint64_t size = 1;
	std::uint32_t version = 0;
	int backup_readable = 0;
	BOOST_TEST(module.poll_load(&api, reading, &size, &version, &backup_readable) == LOAD_MISSING);
	BOOST_TEST(size == 0u);
	BOOST_TEST(module.live(&api) == 0u);
}

BOOST_AUTO_TEST_CASE(ADamagedSlotFile_ReachesTheModuleAsTheBackupWithItsGameVersion)
{
	save_twice();
	flip_byte(slot_file(), res::k_save_header_bytes);
	const loaded from_backup = load_bytes("slot");
	BOOST_TEST(from_backup.status == LOAD_FROM_BACKUP);
	BOOST_TEST(from_backup.version == 3u);
	BOOST_TEST(from_backup.bytes == "first");
	BOOST_TEST(std::filesystem::exists(slot_file(".sav.corrupt")));
}

BOOST_AUTO_TEST_CASE(ASlotWithoutAWholeFile_ReachesTheModuleAsCorrupt_WithNoBytes)
{
	BOOST_REQUIRE(finished_save(module.save(&api, "slot", "only", 1)) == OK);
	flip_byte(slot_file(), res::k_save_header_bytes);
	const loaded damaged = load_bytes("slot");
	BOOST_TEST(damaged.status == LOAD_CORRUPT);
	BOOST_TEST(damaged.size == 0u);
	BOOST_TEST(module.live(&api) == 0u);
}

BOOST_AUTO_TEST_CASE(ASaveOfANewerBuild_IsUnsupported_ItsBackupIsReadableAndLoadedAlone)
{
	save_twice();
	std::string newer;
	{
		std::ifstream in(slot_file(), std::ios::binary);
		newer.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	newer[4] = 2;
	std::ofstream(slot_file(), std::ios::binary | std::ios::trunc) << newer;

	const loaded blocked = load_bytes("slot");
	BOOST_TEST(blocked.status == LOAD_UNSUPPORTED);
	BOOST_TEST(blocked.backup_readable == 1);
	BOOST_TEST(blocked.size == 0u);

	const loaded backup = load_bytes("slot", true);
	BOOST_TEST(backup.status == LOAD_FROM_BACKUP);
	BOOST_TEST(backup.version == 3u);
	BOOST_TEST(backup.bytes == "first");
}

BOOST_AUTO_TEST_SUITE_END()
