#include <boost/test/unit_test.hpp>
#include "test_temp_dir.hpp"
#include <snk/platform/plt_random_access_file.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

std::string read_text(const platform::random_access_file& file, std::uint64_t offset, std::size_t size)
{
	std::string text(size, '\0');
	const std::string error = file.read_at(offset, std::as_writable_bytes(std::span{ text }));
	return error.empty() ? text : "ERR:" + error;
}

}

BOOST_AUTO_TEST_SUITE(PltRandomAccessFile)

BOOST_AUTO_TEST_CASE(ReadsAnyRangeAndRefusesOnePastTheEnd)
{
	test_util::temp_dir dir("random_access");
	dir.write("data", "0123456789");
	std::string error;
	auto opened = platform::random_access_file::open(dir.path() / "data", error);
	BOOST_REQUIRE_MESSAGE(opened, error);
	const platform::random_access_file file = std::move(*opened);

	BOOST_TEST(file.size() == 10u);
	BOOST_TEST(read_text(file, 7, 3) == "789");
	BOOST_TEST(read_text(file, 0, 4) == "0123");
	BOOST_TEST(read_text(file, 10, 0).empty());
	BOOST_TEST(read_text(file, 8, 3).starts_with("ERR:"));
	BOOST_TEST(read_text(file, 11, 0).starts_with("ERR:"));
	BOOST_TEST(read_text(file, ~std::uint64_t{ 0 }, 2).starts_with("ERR:"));
}

BOOST_AUTO_TEST_CASE(AMissingFileAndAFolderAreRefusedWithAReason)
{
	test_util::temp_dir dir("random_access_refused");
	for (const auto& path : { dir.path() / "missing", dir.path() }) {
		std::string error;
		BOOST_TEST(!platform::random_access_file::open(path, error).has_value());
		BOOST_TEST(!error.empty());
	}
}

BOOST_AUTO_TEST_CASE(ThreadsReadDifferentPlacesOfOneFile)
{
	test_util::temp_dir dir("random_access_threads");
	constexpr std::size_t k_block = 4096;
	std::string content;
	for (char c = 'a'; c <= 'h'; ++c) content.append(k_block, c);
	dir.write("data", content);
	std::string error;
	const auto file = platform::random_access_file::open(dir.path() / "data", error);
	BOOST_REQUIRE_MESSAGE(file, error);

	std::atomic<int> wrong = 0;
	std::vector<std::thread> threads;
	for (std::size_t block = 0; block < 8; ++block) {
		threads.emplace_back([&, block] {
			const std::string expected(k_block, static_cast<char>('a' + block));
			for (int i = 0; i < 200; ++i) {
				if (read_text(*file, block * k_block, k_block) != expected) ++wrong;
			}
		});
	}
	for (std::thread& thread : threads) thread.join();
	BOOST_TEST(wrong == 0);
}

BOOST_AUTO_TEST_CASE(ANewFileIsNeverOneThatIsThere)
{
	test_util::temp_dir dir("new_file");
	std::string error;
	{
		auto made = platform::new_file::create(dir.path() / "data", error);
		BOOST_REQUIRE_MESSAGE(made, error);
		BOOST_TEST(made->write_at(4, std::as_bytes(std::span{ std::string_view{ "5678" } })) == "");
		BOOST_TEST(made->write_at(0, std::as_bytes(std::span{ std::string_view{ "1234" } })) == "");
		BOOST_TEST(made->flush() == "");
	}
	const auto read = platform::random_access_file::open(dir.path() / "data", error);
	BOOST_REQUIRE_MESSAGE(read, error);
	BOOST_TEST(read_text(*read, 0, 8) == "12345678");
	BOOST_TEST(!platform::new_file::create(dir.path() / "data", error).has_value());
	BOOST_TEST(!error.empty());
}

BOOST_AUTO_TEST_SUITE_END()
