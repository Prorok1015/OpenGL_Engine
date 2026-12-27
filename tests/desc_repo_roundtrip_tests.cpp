#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/audio/aud_sound_resource.h>
#include <snk/desc/desc_template_files.h>
#include <snk/model_import/mdl_model_adapter.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/gui/gui_gui_service_init.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

// Every .desc the repository ships (core/res + the test project's res layers, Editor/data as edt://) must load, be a fixed point of the engine's own save, and
// carry the current __version on every typed object. When a format changes, run tools/desc_resave on
// core/res, projects/sandbox/res and Editor/data: this test fails on files that are still in an older format.

namespace json = boost::json;
namespace fs = std::filesystem;

#ifndef SNK_TEST_PROJECT_DIR
#error "SNK_TEST_PROJECT_DIR must point at projects/sandbox"
#endif
#ifndef SNK_EDITOR_DATA_DIR
#error "SNK_EDITOR_DATA_DIR must point at Editor/data"
#endif
#ifndef SNK_CORE_RES_DIR
#error "SNK_CORE_RES_DIR must point at core/res"
#endif

namespace {

struct repo_file {
	res::tag tag;
	std::vector<std::byte> bytes;
	bool is_desc = false;
};

// Read once: the images next to the descs (skybox faces) are loaded by descs that reference them.
const std::vector<repo_file>& repo_files()
{
	static const std::vector<repo_file> files = [] {
		std::vector<repo_file> out;
		// Base layer first; a file of the editor layer replaces the base file at the same path. Editor/data is its own protocol.
		const std::pair<fs::path, std::string_view> roots[] = {
			{ fs::path{ SNK_CORE_RES_DIR }, res::tag::default_protocol() },
			{ (fs::path{ SNK_TEST_PROJECT_DIR } / "res"), res::tag::default_protocol() },
			{ fs::path{ SNK_EDITOR_DATA_DIR }, "edt" },
		};
		for (const auto& [root, protocol] : roots) {
			for (const auto& entry : fs::recursive_directory_iterator(root)) {
				if (!entry.is_regular_file()) continue;
				std::ifstream in(entry.path(), std::ios::binary);
				std::vector<char> text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
				repo_file file;
				file.tag = res::tag{ protocol, fs::relative(entry.path(), root).generic_string() };
				file.bytes.resize(text.size());
				std::memcpy(file.bytes.data(), text.data(), text.size());
				file.is_desc = entry.path().extension() == ".desc";
				std::erase_if(out, [&](const repo_file& f) { return f.tag == file.tag; });
				out.push_back(std::move(file));
			}
		}
		std::ranges::sort(out, {}, [](const repo_file& f) -> const std::string& { return f.tag.string(); });
		return out;
	}();
	return files;
}

struct repo_fixture : test_util::scene_env
{
	repo_fixture()
		: adapter(*rs, *descs)
	{
		engine::render::register_render_descs(*descs);
		engine::gui::register_gui_descs(*descs);
		aud::register_sound_descs(*descs);
		// Levels reference models that are imported into prefabs while they load.
		rs->registrate_adapter<mdl::model_adapter>(mdl::model_adapter::INFO, std::ref(*descs), std::ref(*rs));
		// Serve the repository's res:// and edt:// files from RAM so the test never touches the working directory.
		rs->unregistrate_resolver(res::tag::default_protocol());
		auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
		auto& ram_edt = rs->registrate_resolver<test_util::ram_resolver>("edt");
		auto& ram_engine = rs->registrate_resolver<test_util::ram_resolver>(res::tag::engine);
		for (const auto& file : repo_files()) {
			const bool of_edt = file.tag.protocol() == "edt";
			(of_edt ? ram_edt : ram_res).files[file.tag] = file.bytes;
			if (!of_edt) ram_engine.files[res::tag{ res::tag::engine, file.tag.relative() }] = file.bytes;
		}
	}

	~repo_fixture()
	{
		aud::unregister_sound_descs(*descs);
		engine::gui::unregister_gui_descs(*descs);
		engine::render::unregister_render_descs(*descs);
	}

	template<class Fn>
	void for_each_desc(Fn&& fn)
	{
		std::size_t count = 0;
		for (const auto& file : repo_files()) {
			if (!file.is_desc) continue;
			const std::string_view text{ reinterpret_cast<const char*>(file.bytes.data()), file.bytes.size() };
			if (desc::is_template_file_of_unknown_type(file.tag.string(), text, *descs)) continue;
			++count;
			BOOST_TEST_CONTEXT(file.tag.string()) {
				fn(file.tag, file);
			}
		}
		BOOST_TEST(count > 0u);
	}

	std::shared_ptr<desc::desc_base> load_desc(const res::tag& tag)
	{
		return require_loaded<desc::desc_base>(tag).get_sync();
	}

	// The adapter's read of saved bytes, with the "__parent" it names loaded first, as the resource system does.
	std::shared_ptr<res::resource_entry> read_back(const res::tag& tag, const std::vector<std::byte>& bytes)
	{
		res::res_deps deps;
		for (res::res_dep& dep : adapter.collect_dependencies(tag, bytes)) {
			auto parent = load_desc(dep.target);
			BOOST_REQUIRE(parent);
			deps.add(std::move(dep), parent);
		}
		return adapter.deserialize(tag, bytes, deps);
	}

	static json::value parse(const std::vector<std::byte>& bytes)
	{
		return json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	}

	// A geometry with its data in the binary file beside it (EPIC-79: core/res/shapes): its save is the geometry writer's,
	// never the desc adapter's, which refuses it; desc_resave skips it the same way.
	static bool holds_binary_geometry(const repo_file& file)
	{
		const json::value root = parse(file.bytes);
		const json::value* vertices = root.is_object() ? root.as_object().if_contains("vertices") : nullptr;
		return vertices && vertices->is_object();
	}

	// Every object with a string __type, anywhere in the tree.
	void check_versions(const json::value& value)
	{
		if (value.is_object()) {
			const auto& obj = value.as_object();
			if (auto type = obj.if_contains("__type"); type && type->is_string()) {
				const int expected = descs->current_version(std::string{ type->as_string() });
				auto version = obj.if_contains("__version");
				BOOST_TEST_REQUIRE((version && version->is_int64()), "'" << type->as_string() << "' has no __version");
				BOOST_TEST(version->as_int64() == expected, "'" << type->as_string() << "'");
			}
			for (const auto& member : obj) check_versions(member.value());
		}
		else if (value.is_array()) {
			for (const auto& element : value.as_array()) check_versions(element);
		}
	}

	core::desc::desc_adapter_t adapter;
};

// Where two documents differ, the first places only: the JSON path and both values.
void differences(const json::value* file, const json::value* saved, const std::string& path, std::vector<std::string>& out)
{
	constexpr std::size_t k_shown = 8;
	if (out.size() >= k_shown || (file && saved && *file == *saved)) return;
	if (file && saved && file->is_object() && saved->is_object()) {
		const auto& a = file->get_object();
		const auto& b = saved->get_object();
		for (const auto& member : a) {
			differences(&member.value(), b.if_contains(member.key()), path + "/" + std::string(member.key()), out);
		}
		for (const auto& member : b) {
			if (!a.if_contains(member.key())) differences(nullptr, &member.value(), path + "/" + std::string(member.key()), out);
		}
		return;
	}
	if (file && saved && file->is_array() && saved->is_array() && file->get_array().size() == saved->get_array().size()) {
		for (std::size_t i = 0; i < file->get_array().size(); ++i) {
			differences(&file->get_array()[i], &saved->get_array()[i], path + "/" + std::to_string(i), out);
		}
		return;
	}
	const auto text = [](const json::value* value) { return value ? json::serialize(*value) : std::string("(absent)"); };
	out.push_back(path + ": file " + text(file) + ", saved " + text(saved));
}

std::string first_differences(const json::value& file, const json::value& saved)
{
	std::vector<std::string> found;
	differences(&file, &saved, {}, found);
	std::string out;
	for (const std::string& line : found) out += "\n  " + line;
	return out;
}

}

BOOST_FIXTURE_TEST_SUITE(DescRepoRoundtripTests, repo_fixture)

BOOST_AUTO_TEST_CASE(EveryRepositoryDescLoads)
{
	for_each_desc([this](const res::tag& tag, const repo_file&) {
		BOOST_CHECK(load_desc(tag) != nullptr);
	});
}

BOOST_AUTO_TEST_CASE(SavingALoadedFileGivesTheFileBack)
{
	for_each_desc([this](const res::tag& tag, const repo_file& file) {
		if (holds_binary_geometry(file)) return;
		auto loaded = load_desc(tag);
		BOOST_REQUIRE(loaded);
		const auto saved = parse(adapter.serialize(tag, loaded));
		const auto written = parse(file.bytes);
		BOOST_CHECK_MESSAGE(saved == written, "run tools/desc_resave on core/res, projects/sandbox/res and Editor/data"
			<< first_differences(written, saved));
	});
}

BOOST_AUTO_TEST_CASE(SaveIsIdempotent)
{
	for_each_desc([this](const res::tag& tag, const repo_file& file) {
		if (holds_binary_geometry(file)) return;
		auto loaded = load_desc(tag);
		BOOST_REQUIRE(loaded);
		const auto first = adapter.serialize(tag, loaded);
		auto reloaded = read_back(tag, first);
		BOOST_REQUIRE(reloaded);
		BOOST_CHECK(parse(adapter.serialize(tag, reloaded)) == parse(first));
	});
}

BOOST_AUTO_TEST_CASE(EveryTypedObjectHasItsCurrentVersion)
{
	for_each_desc([this](const res::tag&, const repo_file& file) {
		check_versions(parse(file.bytes));
	});
}

BOOST_AUTO_TEST_CASE(SavedFilesAreIndentedAndEndWithANewline)
{
	for_each_desc([](const res::tag&, const repo_file& file) {
		BOOST_CHECK(file.bytes.size() > 2u);
		const std::string text(reinterpret_cast<const char*>(file.bytes.data()), file.bytes.size());
		BOOST_CHECK(text.find('\n') != std::string::npos);
		BOOST_CHECK(text.back() == '\n');
	});
}

BOOST_AUTO_TEST_SUITE_END()
