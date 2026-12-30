#include <boost/test/unit_test.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/config/cfg_variables.h>
#include <snk/core/core_packed_game.h>
#include <snk/model_codec/res_reference.h>
#include <snk/project/prj_packed_project.h>
#include <snk/project/prj_version.h>
#include <snk/render/shader/rnd_shader_includes.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_pack_writer.h>
#include <snk/resource/res_resource_service_init.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <snk/resource/resources/res_resource_text.h>
#include "test_manual_tasks.hpp"
#include "test_temp_dir.hpp"
#include <boost/json.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The pack of a shipped game (EPIC-71, US-71-A).
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr std::string_view k_level_id = "11111111-1111-4111-8111-111111111111";
constexpr std::string_view k_shader_id = "22222222-2222-4222-8222-222222222222";

std::string this_engine()
{
	return prj::to_string(prj::current_engine_version());
}

std::string project_json()
{
	return std::format(R"({{ "format_version": 2, "name": "Packed", "engine_version": "{}", "start_scene": "res://levels/main.desc" }})", this_engine());
}

std::span<const std::byte> bytes_of(std::string_view text)
{
	return std::as_bytes(std::span{ text });
}

std::string text_of(std::span<const std::byte> bytes)
{
	return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
}

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

void write_file(const fs::path& path, std::string_view content)
{
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(content.data(), static_cast<std::streamsize>(content.size()));
}

res::pack_entry entry(std::vector<std::string> paths, std::string_view id = {})
{
	res::pack_entry made;
	made.paths = std::move(paths);
	made.type = "file";
	if (!id.empty()) made.id = res::asset_id_from_text(id);
	return made;
}

void write_sample(const fs::path& target)
{
	res::pack_writer writer(target);
	res::pack_entry level = entry({ "res://levels/main.desc" }, k_level_id);
	level.dependencies = { 1 };
	BOOST_REQUIRE_EQUAL(writer.add(level, bytes_of("level")), "");
	BOOST_REQUIRE_EQUAL(writer.add(entry({ "engine://shaders/pass.frag", "res://shaders/pass.frag" }, k_shader_id),
		bytes_of("#version 450 core\n#include \"../shaders/lib.glsl\"\n")), "");
	BOOST_REQUIRE_EQUAL(writer.add(entry({ "engine://shaders/lib.glsl" }), bytes_of("// engine-lib\n")), "");
	BOOST_REQUIRE_EQUAL(writer.add(entry({ "res://shaders/lib.glsl" }), bytes_of("// project-lib\n")), "");
	BOOST_REQUIRE_EQUAL(writer.add(entry({ "res://empty.txt" }), {}), "");
	BOOST_REQUIRE_EQUAL(writer.finish(this_engine(), project_json()), "");
}

std::uint64_t u64_at(const std::string& file, std::size_t at)
{
	std::uint64_t value = 0;
	for (std::size_t i = 0; i < 8; ++i) value |= std::uint64_t{ static_cast<unsigned char>(file[at + i]) } << (8 * i);
	return value;
}

// Makes the header of `file` name `text`, which ends it, as its manifest.
void set_manifest_of(std::string& file, const std::string& text)
{
	for (std::size_t i = 0; i < 8; ++i) file[24 + i] = static_cast<char>((std::uint64_t{ text.size() } >> (8 * i)) & 0xFF);
	const std::string hash = cmn::sha256_hex(bytes_of(text));
	for (std::size_t i = 0; i < 32; ++i) file[32 + i] = static_cast<char>(std::stoi(hash.substr(2 * i, 2), nullptr, 16));
}

// The sample with its manifest changed by `edit` and a header that matches it again: only the change can be refused.
void rewrite_manifest(const fs::path& path, const std::function<void(json::object&)>& edit)
{
	std::string file = read_file(path);
	const auto offset = static_cast<std::size_t>(u64_at(file, 16));
	json::value manifest = json::parse(file.substr(offset));
	edit(manifest.as_object());
	const std::string text = json::serialize(manifest);
	file.resize(offset);
	file += text;
	set_manifest_of(file, text);
	write_file(path, file);
}

json::object& asset(json::object& manifest, std::size_t index)
{
	return manifest.at("assets").as_array().at(index).as_object();
}

struct pack_fixture
{
	test_util::temp_dir dir{ "res_pack" };
	fs::path path = dir.path() / "game.pak";

	pack_fixture() { write_sample(path); }

	static std::string repeated_text()
	{
		std::string text;
		for (int i = 0; i < 1000; ++i) text += "a line of a desc\n";
		return text;
	}
	static std::string noise_text()
	{
		std::minstd_rand random(1);
		std::string noise(4096, '\0');
		for (char& c : noise) c = static_cast<char>((random() >> 8) & 0xFF);
		return noise;
	}
	void write_compressed(std::string_view repeated, std::string_view noise) const
	{
		res::pack_writer writer(path);
		BOOST_REQUIRE_EQUAL(writer.add(entry({ "res://repeated.txt" }), bytes_of(repeated)), "");
		BOOST_REQUIRE_EQUAL(writer.add(entry({ "res://noise.bin" }), bytes_of(noise)), "");
		BOOST_REQUIRE_EQUAL(writer.finish(this_engine(), project_json()), "");
	}

	std::string open_error() const
	{
		const res::pack_open_result opened = res::pack_file::open(path);
		BOOST_TEST(opened.error.empty() == static_cast<bool>(opened.file));
		return opened.error;
	}
	void check_refused(std::string_view reason) const
	{
		const std::string error = open_error();
		BOOST_TEST(error.find(reason) != std::string::npos, "expected '" << reason << "', got '" << error << "'");
	}
};

struct user_path_variable
{
	explicit user_path_variable(const fs::path& path) { cfg::set_variable("resource/user_path", fs_paths::utf8_of(path)); }
	~user_path_variable() { cfg::set_variable("resource/user_path", ""); }
};

// As the game host sets it.
struct read_only_run
{
	read_only_run() { cfg::set_variable("res/read_only_project", "true"); }
	~read_only_run() { cfg::set_variable("res/read_only_project", "false"); }
};

std::ptrdiff_t files_in(const fs::path& folder)
{
	return std::distance(fs::directory_iterator(folder), fs::directory_iterator{});
}

struct mounted_fixture : pack_fixture
{
	ds::task_system tasks{ test_util::manual_tasks() };
	res::resource_system sys{ tasks, res::mount_table{} };

	mounted_fixture()
	{
		const res::pack_open_result opened = res::pack_file::open(path);
		BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
		res::mount_pack(sys, opened.file);
	}
};

}

BOOST_FIXTURE_TEST_SUITE(ResPack, pack_fixture)

BOOST_AUTO_TEST_CASE(WhatIsWrittenIsReadBack)
{
	const res::pack_open_result opened = res::pack_file::open(path);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
	const res::pack_file& pack = *opened.file;

	BOOST_TEST(pack.manifest().engine == this_engine());
	BOOST_TEST((json::parse(pack.manifest().project) == json::parse(project_json())));
	BOOST_REQUIRE(pack.manifest().entries.size() == 5u);

	const res::pack_entry* level = pack.find(res::tag{ "res://levels/main.desc" });
	BOOST_REQUIRE(level);
	BOOST_TEST(level == pack.find(*res::asset_id_from_text(k_level_id)));
	BOOST_TEST(level->offset % res::k_pack_alignment == 0u);
	BOOST_TEST(level->sha256 == cmn::sha256_hex(bytes_of("level")));
	BOOST_REQUIRE(level->dependencies.size() == 1u);
	BOOST_TEST(level->dependencies.front() == 1u);
	std::vector<std::byte> bytes;
	BOOST_TEST(pack.read(*level, bytes) == "");
	BOOST_TEST(text_of(bytes) == "level");
	BOOST_TEST(pack.read(*pack.find(res::tag{ "res://empty.txt" }), bytes) == "");
	BOOST_TEST(bytes.empty());
}

BOOST_AUTO_TEST_CASE(TheSameEntriesGiveTheSameBytes)
{
	const fs::path again = dir.path() / "again.pak";
	write_sample(again);
	BOOST_TEST((read_file(path) == read_file(again)));

	write_compressed(repeated_text(), noise_text());
	const std::string compressed = read_file(path);
	write_compressed(repeated_text(), noise_text());
	BOOST_TEST((read_file(path) == compressed));
}

BOOST_AUTO_TEST_CASE(PathsAreFoldedButCaseIsNot)
{
	const auto pack = res::pack_file::open(path).file;
	BOOST_REQUIRE(pack);
	BOOST_TEST(pack->find(res::tag{ "res://levels/../levels/./main.desc" }) != nullptr);
	BOOST_TEST(pack->find(res::tag{ "res://../levels/main.desc" }) == nullptr);
	BOOST_TEST(pack->find(res::tag{ "user://levels/main.desc" }) == nullptr);
	BOOST_TEST(pack->find(res::tag{ "res://" }) == nullptr);

	const res::tag other_case{ "res://Levels/Main.desc" };
	BOOST_TEST(pack->find(other_case) == nullptr);
	BOOST_TEST(pack->missing_reason(other_case).find("'res://levels/main.desc'") != std::string::npos);
	BOOST_TEST(pack->missing_reason(res::tag{ "res://nothing" }).find("not in the pack") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ADamagedFileIsRefusedWithAReason)
{
	const std::string good = read_file(path);
	const auto with_byte = [&](std::size_t at, char value) {
		std::string bad = good;
		bad[at] = value;
		write_file(path, bad);
	};
	with_byte(0, 'X');
	check_refused("not a resource pack");
	with_byte(4, 2);
	check_refused("pack format 2, this game reads format 1");
	with_byte(8, 63);
	check_refused("damaged header");
	with_byte(12, 1);
	check_refused("a flag of its header is not known");
	with_byte(23, 0x7F);
	check_refused("cut short or damaged");
	with_byte(31, 0x7F);
	check_refused("cut short or damaged");
	with_byte(40, static_cast<char>(good[40] ^ 1));
	check_refused("does not match its hash");
	with_byte(good.size() - 1, ' ');
	check_refused("does not match its hash");
	write_file(path, good.substr(0, good.size() - 1));
	check_refused("cut short or damaged");
	write_file(path, good + "x");
	check_refused("cut short or damaged");
	write_file(path, good.substr(0, 20));
	check_refused("the file ends before the data");
	write_file(path, "");
	check_refused("the file ends before the data");
	fs::remove(path);
	check_refused("cannot open");
}

BOOST_AUTO_TEST_CASE(AnEntryThatDoesNotFitIsRefused)
{
	const std::string good = read_file(path);
	const auto refused = [&](std::string_view reason, const std::function<void(json::object&)>& edit) {
		write_file(path, good);
		rewrite_manifest(path, edit);
		BOOST_TEST_CONTEXT(reason) { check_refused(reason); }
	};
	refused("outside the data", [](json::object& m) { asset(m, 0)["offset"] = 0; });
	refused("outside the data", [](json::object& m) { asset(m, 0)["offset"] = 65; });
	refused("outside the data", [](json::object& m) { asset(m, 0)["size"] = 1'000'000; });
	refused("outside the data", [](json::object& m) { asset(m, 0)["offset"] = std::uint64_t{ 0xFFFF'FFFF'FFFF'FFF0u }; });
	refused("outside the data", [](json::object& m) { asset(m, 0)["size"] = ~std::uint64_t{ 0 }; });
	refused("overlap", [](json::object& m) { asset(m, 1)["offset"] = asset(m, 0).at("offset"); });
	refused("overlap", [](json::object& m) { asset(m, 0)["size"] = 17; });
	refused("overlap", [](json::object& m) {
		asset(m, 1)["offset"] = asset(m, 0).at("offset");
		asset(m, 1)["size"] = asset(m, 0).at("size");
	});
	refused("letter case aside", [](json::object& m) { asset(m, 1)["paths"] = json::array{ "res://Levels/MAIN.desc" }; });
	refused("control character", [](json::object& m) { asset(m, 0)["paths"] = json::array{ "res://a\nb" }; });
	refused("letter case aside", [](json::object& m) { asset(m, 1)["paths"] = json::array{ "res://levels/main.desc" }; });
	refused("has the ID of another entry", [](json::object& m) { asset(m, 1)["id"] = k_level_id; });
	refused("depends on an entry that is not there", [](json::object& m) { asset(m, 0)["deps"] = json::array{ 5 }; });
	refused("neither a res:// nor an engine:// path", [](json::object& m) { asset(m, 0)["paths"] = json::array{ "user://save" }; });
	refused("'..' part", [](json::object& m) { asset(m, 0)["paths"] = json::array{ "res://../secret" }; });
	refused("'paths' is empty", [](json::object& m) { asset(m, 0)["paths"] = json::array{}; });
	refused("unknown codec 'lz4'", [](json::object& m) { asset(m, 0)["codec"] = "lz4"; });
	refused("'raw_size' is missing", [](json::object& m) { asset(m, 0)["codec"] = "zstd"; });
	const auto claim = [](json::object& m, std::uint64_t content) {
		asset(m, 0)["codec"] = "zstd";
		asset(m, 0)["raw_size"] = content;
	};
	refused("'raw_size' is not larger than 'size'", [&](json::object& m) { claim(m, 5); });
	refused("bytes, at most", [&](json::object& m) { claim(m, res::k_pack_max_compressed_content + 1); });
	refused("overlap", [&](json::object& m) {
		for (const char* field : { "offset", "size", "sha256" }) asset(m, 1)[field] = asset(m, 0).at(field);
		claim(m, 100);
	});
	refused("'size' is not a non-negative integer", [](json::object& m) { asset(m, 0)["size"] = -1; });
	refused("'id' is not an asset ID", [](json::object& m) { asset(m, 0)["id"] = "x"; });
	refused("'sha256' is missing", [](json::object& m) { asset(m, 0).erase("sha256"); });
	refused("'project' is not an object", [](json::object& m) { m["project"] = 1; });
	refused("'assets' is missing", [](json::object& m) { m.erase("assets"); });
}

BOOST_AUTO_TEST_CASE(ALongerHeaderAndSharedBytesAreFine)
{
	// A later version may add fields after the 64 bytes this one knows.
	std::string file = read_file(path);
	file[8] = 80;
	write_file(path, file);
	check_refused("outside the data");
	rewrite_manifest(path, [](json::object& m) { m["assets"].as_array().erase(m["assets"].as_array().begin()); });
	BOOST_TEST(open_error() == "");

	write_sample(path);
	rewrite_manifest(path, [](json::object& m) {
		for (const char* field : { "offset", "size", "sha256" }) asset(m, 1)[field] = asset(m, 0).at(field);
	});
	BOOST_TEST(open_error() == "");
}

BOOST_AUTO_TEST_CASE(ADamagedByteOfTheDataIsFoundByVerifyAll)
{
	const auto pack = res::pack_file::open(path).file;
	BOOST_REQUIRE(pack);
	BOOST_TEST(pack->verify_all() == "");
	std::string file = read_file(path);
	file[static_cast<std::size_t>(pack->manifest().entries[0].offset)] ^= 1;
	const fs::path damaged = dir.path() / "damaged.pak";
	write_file(damaged, file);
	const auto opened = res::pack_file::open(damaged).file;
	BOOST_REQUIRE(opened);
	BOOST_TEST(opened->verify_all().find("'res://levels/main.desc' does not match its hash") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(WhatGetsSmallerIsCompressedAndReadBackAsItWas)
{
	const std::string repeated = repeated_text();
	const std::string noise = noise_text();
	write_compressed(repeated, noise);
	const res::pack_open_result opened = res::pack_file::open(path);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
	const res::pack_file& pack = *opened.file;

	const res::pack_entry* packed = pack.find(res::tag{ "res://repeated.txt" });
	BOOST_REQUIRE(packed);
	BOOST_TEST((packed->codec == res::pack_codec_kind::zstd));
	BOOST_TEST(packed->size < repeated.size() / 10);
	BOOST_TEST(packed->raw_size == repeated.size());
	BOOST_TEST(packed->sha256 == cmn::sha256_hex(bytes_of(repeated)));
	std::vector<std::byte> bytes;
	BOOST_TEST(pack.read(*packed, bytes) == "");
	BOOST_TEST((text_of(bytes) == repeated));

	const res::pack_entry* same = pack.find(res::tag{ "res://noise.bin" });
	BOOST_REQUIRE(same);
	BOOST_TEST((same->codec == res::pack_codec_kind::none));
	BOOST_TEST(same->size == noise.size());
	BOOST_TEST(same->raw_size == noise.size());
	BOOST_TEST(pack.read(*same, bytes) == "");
	BOOST_TEST((text_of(bytes) == noise));
	BOOST_TEST(pack.verify_all() == "");
}

BOOST_AUTO_TEST_CASE(ACompressedEntryIsLoadedAsAResource)
{
	const std::string repeated = repeated_text();
	write_compressed(repeated, noise_text());
	const res::pack_open_result opened = res::pack_file::open(path);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
	ds::task_system tasks{ test_util::manual_tasks() };
	res::resource_system sys{ tasks, res::mount_table{} };
	res::mount_pack(sys, opened.file);
	const auto text = sys.require_sync<res::text_resource>(res::tag{ "res://repeated.txt" }).get_sync();
	BOOST_REQUIRE(text);
	BOOST_TEST((text->str() == repeated));
}

BOOST_AUTO_TEST_CASE(ADamagedCompressedEntryIsAnErrorWhenItIsRead)
{
	write_compressed(repeated_text(), noise_text());
	const std::string good = read_file(path);
	const auto pack = res::pack_file::open(path).file;
	BOOST_REQUIRE(pack);
	const res::pack_entry written = *pack->find(res::tag{ "res://repeated.txt" });
	const auto refused = [&](const std::function<void()>& damage) {
		write_file(path, good);
		damage();
		const res::pack_open_result opened = res::pack_file::open(path);
		BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
		std::vector<std::byte> bytes;
		const std::string error = opened.file->read(*opened.file->find(res::tag{ "res://repeated.txt" }), bytes);
		BOOST_TEST(error.find("the data is damaged") != std::string::npos, "got '" << error << "'");
		BOOST_TEST(opened.file->verify_all().find("'res://repeated.txt' cannot be read") != std::string::npos);
	};
	for (std::uint64_t i = 0; i < written.size; ++i) {
		BOOST_TEST_CONTEXT("byte " << i) {
			refused([&] {
				std::string bad = good;
				bad[static_cast<std::size_t>(written.offset + i)] ^= 1;
				write_file(path, bad);
			});
		}
	}
	const auto with_raw_size = [&](std::uint64_t size) {
		refused([&] { rewrite_manifest(path, [&](json::object& m) { asset(m, 0)["raw_size"] = size; }); });
	};
	with_raw_size(written.raw_size - 1);
	with_raw_size(written.raw_size + 1);
	with_raw_size(res::k_pack_max_compressed_content);
	for (std::uint64_t size = 0; size < written.size; ++size) {
		BOOST_TEST_CONTEXT("cut to " << size) {
			refused([&] { rewrite_manifest(path, [&](json::object& m) { asset(m, 0)["size"] = size; }); });
		}
	}
	// Bytes that never were zstd.
	refused([&] {
		std::string bad = good;
		for (std::uint64_t i = 0; i < written.size; ++i) bad[static_cast<std::size_t>(written.offset + i)] = 'x';
		write_file(path, bad);
	});
}

BOOST_AUTO_TEST_CASE(AManifestThatIsNoJsonOrTooDeepIsRefused)
{
	const std::string good = read_file(path);
	const auto with_manifest = [&](const std::string& text) {
		std::string file = good.substr(0, static_cast<std::size_t>(u64_at(good, 16))) + text;
		set_manifest_of(file, text);
		write_file(path, file);
	};
	with_manifest("not json");
	check_refused("the manifest is not JSON");
	with_manifest(std::string(200, '[') + std::string(200, ']'));
	check_refused("the manifest is not JSON");
	with_manifest("[]");
	check_refused("the manifest is damaged");
}

BOOST_AUTO_TEST_CASE(LimitsStopABigManifest)
{
	res::pack_limits limits;
	limits.entries = 4;
	BOOST_TEST(res::pack_file::open(path, limits).error.find("5 entries, at most 4") != std::string::npos);
	limits = {};
	limits.manifest_bytes = 16;
	BOOST_TEST(res::pack_file::open(path, limits).error.find("at most 16 are read") != std::string::npos);
	limits = {};
	limits.manifest_memory = 256;
	BOOST_TEST(res::pack_file::open(path, limits).error.find("too much memory") != std::string::npos);
	write_compressed(repeated_text(), noise_text());
	limits = {};
	limits.compressed_content = repeated_text().size() - 1;
	BOOST_TEST(res::pack_file::open(path, limits).error.find("are decompressed") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFailedOrAbandonedWriteLeavesTheOldPack)
{
	const std::string before = read_file(path);
	{
		res::pack_writer writer(path);
		BOOST_TEST(writer.add(entry({ "res://a" }), bytes_of("a")) == "");
	}
	BOOST_TEST((read_file(path) == before));
	{
		res::pack_writer writer(path);
		BOOST_TEST(writer.add(entry({ "res://a" }), bytes_of("a")) == "");
		BOOST_TEST(writer.add(entry({ "res://a" }), bytes_of("b")) == "");
		BOOST_TEST(writer.finish(this_engine(), project_json()).find("letter case aside") != std::string::npos);
	}
	{
		res::pack_writer writer(path);
		BOOST_TEST(writer.finish(this_engine(), "[]").find("not a JSON object") != std::string::npos);
	}
	BOOST_TEST((read_file(path) == before));
	BOOST_TEST(files_in(dir.path()) == 1);
}

BOOST_AUTO_TEST_CASE(TwoWritersOfOnePackDoNotTouchEachOther)
{
	res::pack_writer first(path);
	BOOST_TEST(first.add(entry({ "res://a" }), bytes_of("first")) == "");
	{
		res::pack_writer second(path);
		BOOST_TEST(second.add(entry({ "res://a" }), bytes_of("second")) == "");
	}
	BOOST_TEST(first.finish(this_engine(), project_json()) == "");
	const auto pack = res::pack_file::open(path).file;
	BOOST_REQUIRE(pack);
	std::vector<std::byte> bytes;
	BOOST_TEST(pack->read(pack->manifest().entries.front(), bytes) == "");
	BOOST_TEST(text_of(bytes) == "first");
	BOOST_TEST(files_in(dir.path()) == 1);

	res::pack_writer nowhere(dir.path() / "missing" / "game.pak");
	BOOST_TEST(nowhere.finish(this_engine(), project_json()).find("cannot create") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFolderWithANameOutsideTheCodePage)
{
	const fs::path folder = dir.path() / fs_paths::path_from_utf8("\xD0\x98\xD0\xB3\xD1\x80\xD1\x8B \xE6\xB8\xB8");
	fs::create_directories(folder);
	const fs::path game = folder / fs_paths::path_from_utf8("\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0.pak");
	write_sample(game);
	const res::pack_open_result opened = res::pack_file::open(game);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);

	const read_only_run run;
	ds::app_data_storage data;
	core::open_packed_game(data, game);
	BOOST_TEST((data.require<res::mounted_pack>().file->path() == game));
	BOOST_TEST((data.require<prj::project_context>().root == folder));
}

BOOST_AUTO_TEST_CASE(APackOfAnotherEngineIsRefused)
{
	const read_only_run run;
	const auto open = [this] {
		ds::app_data_storage data;
		core::open_packed_game(data, path);
	};
	rewrite_manifest(path, [](json::object& m) { m["engine"] = "0.1.9"; });
	BOOST_CHECK_THROW(open(), prj::engine_version_error);
	write_sample(path);
	rewrite_manifest(path, [](json::object& m) { m["project"].as_object()["engine_version"] = "0.1.0"; });
	BOOST_CHECK_THROW(open(), prj::engine_version_error);
	write_file(path, "no pack");
	BOOST_CHECK_THROW(open(), prj::project_error);
}

BOOST_FIXTURE_TEST_CASE(OneFileIsOneResourceByPathAliasAndId, mounted_fixture)
{
	// The cache keeps a resource only while a handle to it is held.
	const auto held = sys.require_sync<res::text_resource>(res::tag{ "res://shaders/pass.frag" });
	const auto by_path = held.get_sync();
	BOOST_REQUIRE(by_path);
	BOOST_TEST((sys.engine_file("shaders/pass.frag") == res::tag{ "engine://shaders/pass.frag" }));
	BOOST_TEST(sys.require_sync<res::text_resource>(sys.engine_file("shaders/pass.frag")).get_sync().get() == by_path.get());

	// The path of a reference is stale: the ID leads to the file.
	const res::reference reference{ *res::asset_id_from_text(k_shader_id), res::tag{ "res://moved/pass.frag" } };
	const res::tag resolved = sys.resolve_reference(reference);
	BOOST_TEST(resolved.view() == "engine://shaders/pass.frag");
	BOOST_TEST(sys.require_sync<res::text_resource>(resolved).get_sync().get() == by_path.get());
}

BOOST_FIXTURE_TEST_CASE(ShaderIncludesComeFromThePack, mounted_fixture)
{
	const res::tag origin = sys.engine_file("shaders/pass.frag");
	std::string code = sys.require_sync<res::text_resource>(origin).get_sync()->str();
	const std::string errors = rnd::expand_includes(code, origin, sys);
	BOOST_TEST(errors == "");
	BOOST_TEST(code.find("engine-lib") != std::string::npos);
	BOOST_TEST(code.find("project-lib") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheBinaryFileOfAGeometryIsReadFromThePack)
{
	const fs::path shapes = fs::path{ SNK_CORE_RES_DIR } / "shapes";
	const std::string desc_text = read_file(shapes / "box.geom.desc");
	const fs::path packed = dir.path() / "geometry.pak";
	{
		res::pack_writer writer(packed);
		BOOST_REQUIRE_EQUAL(writer.add(entry({ "engine://shapes/box.geom.desc" }), bytes_of(desc_text)), "");
		BOOST_REQUIRE_EQUAL(writer.add(entry({ "engine://shapes/box.geom.bin" }), bytes_of(read_file(shapes / "box.geom.bin"))), "");
		BOOST_REQUIRE_EQUAL(writer.finish(this_engine(), project_json()), "");
	}
	ds::task_system tasks{ test_util::manual_tasks() };
	res::resource_system sys{ tasks, res::mount_table{} };
	const auto opened = res::pack_file::open(packed);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
	res::mount_pack(sys, opened.file);
	const json::value desc = json::parse(desc_text);
	std::string error;
	const auto vertices = res::binary_range_from_json(desc.at("vertices"), error);
	const auto indices = res::binary_range_from_json(desc.at("indices"), error);
	BOOST_REQUIRE_MESSAGE(vertices && indices, error);
	const std::vector<res::binary_range> ranges{ *vertices, *indices };

	const res::desc_binary_data data = res::desc_binary::read(sys, res::tag{ "engine://shapes/box.geom.desc" }, ranges, true);
	BOOST_REQUIRE_MESSAGE(static_cast<bool>(data), data.message);
	BOOST_REQUIRE(data.ranges.size() == 2u);
	BOOST_TEST(data.ranges[0].size() == vertices->size);
	BOOST_TEST(data.ranges[1].size() == indices->size);
}

BOOST_FIXTURE_TEST_CASE(ThePackIsReadOnlyAndAMissingFileFailsWithAReason, mounted_fixture)
{
	const res::tag level{ "res://levels/main.desc" };
	const std::vector<std::byte> other(3);
	BOOST_TEST(sys.exists(level));
	BOOST_TEST(!sys.store_sync(level, other));
	BOOST_TEST(!sys.create_sync(res::tag{ "res://new.txt" }, other).ok);
	BOOST_TEST(!sys.exists(res::tag{ "res://new.txt" }));

	const auto missing = sys.fetch_data(res::tag{ "res://LEVELS/main.desc" });
	BOOST_REQUIRE(missing);
	missing->wait();
	BOOST_TEST(missing->has_error());
	BOOST_TEST(missing->error_msg.find("case sensitive") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(ManyThreadsReadThroughOneResolver, mounted_fixture)
{
	std::atomic<int> wrong = 0;
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t) {
		threads.emplace_back([&] {
			for (int i = 0; i < 100; ++i) {
				const auto level = sys.fetch_data(res::tag{ "res://levels/main.desc" });
				const auto lib = sys.fetch_data(res::tag{ "engine://shaders/lib.glsl" });
				if (text_of(level->get()) != "level" || text_of(lib->get()) != "// engine-lib\n") ++wrong;
			}
		});
	}
	for (std::thread& thread : threads) thread.join();
	BOOST_TEST(wrong == 0);
}

BOOST_AUTO_TEST_CASE(AGameIsMountedFromThePackAndWritesOnlyToItsUserFolder)
{
	const res::pack_open_result opened = res::pack_file::open(path);
	BOOST_REQUIRE_MESSAGE(opened.file, opened.error);
	prj::open_result project = prj::open_packed_project(opened.file->manifest().project, path);
	BOOST_REQUIRE_MESSAGE(project.context, project.error);
	BOOST_TEST(project.context->data.name == "Packed");
	BOOST_TEST(project.context->data.start_scene == "res://levels/main.desc");
	BOOST_TEST(project.context->content_roots.empty());

	test_util::temp_dir player{ "res_pack_player" };
	const user_path_variable user_path(player.path());
	ds::app_data_storage data;
	data.construct<ds::task_system>(test_util::manual_tasks());
	data.construct<res::mounted_pack>(res::mounted_pack{ opened.file });
	data.construct<prj::project_context>(std::move(*project.context));
	core::res::resource_init(data);

	auto& sys = data.require<res::resource_system>();
	BOOST_TEST(sys.exists(res::tag{ "res://levels/main.desc" }));
	BOOST_TEST(sys.serves("engine"));
	BOOST_TEST(!sys.serves("cache"));
	const std::string save = "saved";
	const auto bytes = bytes_of(save);
	BOOST_TEST(sys.store_sync(res::tag{ "user://save.txt" }, std::vector<std::byte>(bytes.begin(), bytes.end())));
	BOOST_TEST(read_file(player.path() / "save.txt") == save);
	core::res::resource_term(data);

	BOOST_TEST(files_in(dir.path()) == 1);
}

BOOST_AUTO_TEST_CASE(ABrokenProjectInThePackIsAnError)
{
	const prj::open_result project = prj::open_packed_project(R"({ "format_version": 2 })", path);
	BOOST_TEST(!project.context.has_value());
	BOOST_TEST(project.error.find("game.pak") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
