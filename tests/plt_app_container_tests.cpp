#include <boost/test/unit_test.hpp>
#include <snk/platform/plt_app_container_setup.h>
#include <snk/platform/plt_process.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
#include <userenv.h>
#include <objbase.h>
#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#pragma comment(lib, "userenv")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")
#endif

BOOST_AUTO_TEST_SUITE(PltAppContainerTests)

#if defined(_WIN32)

namespace
{
	namespace fs = std::filesystem;

	// A profile of this test process alone, gone at the end.
	struct own_profile
	{
		explicit own_profile(std::wstring_view what) : name(std::format(L"snk.test.{}.{}", what, GetCurrentProcessId())) { remove(); }
		~own_profile()
		{
			remove();
			std::error_code ec;
			fs::remove(lock_file(), ec);
		}
		own_profile(const own_profile&) = delete;
		own_profile& operator=(const own_profile&) = delete;

		void remove() const { DeleteAppContainerProfile(name.c_str()); }

		fs::path lock_file() const
		{
			std::wstring base(MAX_PATH, L'\0');
			base.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), static_cast<DWORD>(base.size())));
			return fs::path(base) / "snk" / "app_container" / (name + L".lock");
		}

		std::wstring name;
	};

	// None also for a profile that lost the registry key of its SID, in which nothing starts (#2113).
	std::optional<fs::path> folder_of(PSID sid)
	{
		LPWSTR text = nullptr;
		if (!ConvertSidToStringSidW(sid, &text)) return std::nullopt;
		PWSTR folder = nullptr;
		const HRESULT got = GetAppContainerFolderPath(text, &folder);
		LocalFree(text);
		if (FAILED(got)) return std::nullopt;
		fs::path path(folder);
		CoTaskMemFree(folder);
		std::error_code ec;
		return fs::is_directory(path, ec) ? std::optional(std::move(path)) : std::nullopt;
	}
}

// #2113: two test processes made the profile of the model decoder at the same moment; one got an error, the other a profile that
// was not finished. Threads take the lock as processes do: it belongs to an open file, not to the process.
BOOST_AUTO_TEST_CASE(ManyThatMakeTheSameNewProfileAtOnce_AllGetItFinished)
{
	constexpr std::size_t makers = 8;
	const own_profile profile(L"race");
	for (int round = 0; round < 5; ++round) {
		BOOST_TEST_CONTEXT("round " << round) {
			profile.remove();
			std::array<std::shared_ptr<const platform::app_container>, makers> made;
			std::array<bool, makers> finished{};
			std::barrier start(static_cast<std::ptrdiff_t>(makers));
			{
				std::array<std::jthread, makers> threads;
				for (std::size_t i = 0; i < makers; ++i) {
					threads[i] = std::jthread([&, i] {
						start.arrive_and_wait();
						made[i] = platform::app_container::ensure(profile.name);
						finished[i] = made[i]->ok() && folder_of(made[i]->sid()).has_value();
					});
				}
			}
			for (std::size_t i = 0; i < makers; ++i) {
				BOOST_TEST_CONTEXT("maker " << i) {
					BOOST_REQUIRE_MESSAGE(made[i]->ok(), made[i]->error());
					BOOST_TEST(finished[i]);
					BOOST_TEST(EqualSid(made[i]->sid(), made[0]->sid()));
				}
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(AProfileAnotherHolderIsMaking_IsBusy_AndIsThereOnceItLetsGo)
{
	const own_profile profile(L"busy");
	std::optional<platform::lock_attempt> other = platform::app_container_setup::lock(profile.name);
	BOOST_REQUIRE_MESSAGE(other->lock.has_value(), other->error);

	const auto refused = platform::app_container_setup::ensure(profile.name, std::chrono::milliseconds(50));
	BOOST_TEST(!refused->ok());
	BOOST_TEST(refused->sid() == nullptr);
	BOOST_TEST(platform::app_container_setup::busy(*refused));
	BOOST_CHECK(platform::app_container_setup::turn(*refused) == platform::lock_outcome::held);
	BOOST_TEST(refused->error().find("another process") != std::string::npos, refused->error());

	other.reset();
	const auto made = platform::app_container_setup::ensure(profile.name, std::chrono::milliseconds(50));
	BOOST_REQUIRE_MESSAGE(made->ok(), made->error());
	BOOST_TEST(!platform::app_container_setup::busy(*made));
	BOOST_CHECK(platform::app_container_setup::turn(*made) == platform::lock_outcome::acquired);
}

BOOST_AUTO_TEST_CASE(ALockFileThatCannotBeOpened_KeepsNobodyFromTheProfile_ButIsSaid)
{
	const own_profile profile(L"unshared");
	{ const platform::lock_attempt makes_the_file = platform::app_container_setup::lock(profile.name); }
	const HANDLE unshared = CreateFileW(profile.lock_file().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	BOOST_REQUIRE(unshared != INVALID_HANDLE_VALUE);
	const auto found = platform::app_container_setup::ensure(profile.name, std::chrono::milliseconds(50));
	CloseHandle(unshared);
	BOOST_REQUIRE_MESSAGE(found->ok(), found->error());
	BOOST_CHECK(platform::app_container_setup::turn(*found) == platform::lock_outcome::failed);
	BOOST_TEST(folder_of(found->sid()).has_value());
}

BOOST_AUTO_TEST_CASE(AProfileWindowsRefuses_IsAnErrorWithItsCode_NotBusy)
{
	const std::wstring too_long(100, L'a'); // Windows takes at most 64 characters
	const auto refused = platform::app_container::ensure(too_long);
	std::error_code ec;
	fs::remove(own_profile(L"unused").lock_file().parent_path() / (too_long + L".lock"), ec);
	BOOST_TEST(!refused->ok());
	BOOST_TEST(!platform::app_container_setup::busy(*refused));
	BOOST_TEST(refused->error().find("HRESULT 0x") != std::string::npos, refused->error());
}

#else

BOOST_AUTO_TEST_CASE(OtherSystemsHaveNoContainer_AndNothingToWaitFor)
{
	const auto none = platform::app_container::ensure(L"snk.test");
	BOOST_TEST(!none->ok());
	BOOST_TEST(!platform::app_container_setup::busy(*none));
}

#endif

BOOST_AUTO_TEST_SUITE_END()
