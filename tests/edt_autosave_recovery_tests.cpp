#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "autosave/edt_autosave_component.h"
#include "autosave/edt_autosave_files.h"
#include "autosave/edt_autosave_recovery.h"
#include "autosave/edt_autosave_restore.h"
#include "autosave/edt_autosave_restore_ports.h"
#include "autosave/edt_autosave_source.h"
#include "edt_data_document.h"
#include "edt_file_menu.h"
#include "edt_level_controller.h"
#include "edt_mesh_document.h"
#include "edt_mesh_shape_asset.h"
#include "edt_prefab_document.h"
#include "edt_save_all.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_shader_source_document.h"
#include "localization/edt_strings_document.h"
#include "edt_world_controller.h"
#include <snk/common/hash/sha256.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/platform/plt_file_lock.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <boost/json.hpp>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

// Crash recovery (#1187): the autosaves another editor run left behind are judged by their session's lock, checked
// record by record, asked about in one question and restored through each kind's own open path.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;
using namespace std::chrono_literals;

constexpr const char* k_settings_schema = R"({
	"name": "test.recovery_settings", "kind": "desc", "is_document": true,
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 } ]
})";

constexpr const char* k_preview_template = R"({
	"__type": "world_desc", "__version": 5, "name": "__prefab_preview", "systems": [],
	"components": { "anchor": { "__type": "anchor_desc", "__version": 1 } },
	"children": []
})";

constexpr const char* k_prefab = R"({
	"__type": "prefab_desc", "__version": 2,
	"components": { "stat": { "__type": "stat_desc", "hp": 10 } },
	"children": [
		{ "__id": "00000000000000a1", "name": "arm", "components": { "stat": { "__type": "stat_desc", "hp": 3 } } }
	]
})";

std::string level_text(std::string_view node)
{
	return std::format(R"({{"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{{"__id":"00000000000000a2","name":"{}","components":{{"stat":{{"__type":"stat_desc","hp":3}}}}}}]}}]}})", node);
}

std::vector<std::byte> bytes_of(std::string_view text)
{
	const auto* first = reinterpret_cast<const std::byte*>(text.data());
	return { first, first + text.size() };
}

// A record name may be 160 characters below a deep build folder: past Windows' 260, a plain path cannot open it.
fs::path openable(const fs::path& path)
{
#ifdef _WIN32
	fs::path full = fs::absolute(path);
	full.make_preferred();
	if (full.native().starts_with(L"\\\\?\\")) return full;
	return fs::path(L"\\\\?\\" + full.native());
#else
	return path;
#endif
}

std::string read_file(const fs::path& path)
{
	std::ifstream in(openable(path), std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

void write_file(const fs::path& path, std::string_view text)
{
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	BOOST_REQUIRE_MESSAGE(!ec, "cannot make " << path.parent_path().string() << ": " << ec.message());
	std::ofstream out(openable(path), std::ios::binary);
	out << text;
	out.close();
	BOOST_REQUIRE_MESSAGE(!out.fail(), "cannot write " << path.string());
}

std::set<fs::path> folders_below(const fs::path& root)
{
	std::set<fs::path> out;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_directory()) out.insert(entry.path());
	}
	return out;
}

struct asked_question
{
	std::string title;
	std::string text;
	std::vector<std::string> options;
	std::function<void(std::optional<std::size_t>)> answer;
};

struct recovery_fixture : test_util::scene_env
{
	recovery_fixture()
	{
		fs::create_directories(content);
		fs::create_directories(cache);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ content },
			res::mount_access::read_write, res::write_policy::allow_all());
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::cache, { cache }, res::mount_access::read_write }));
		auto& edt_ram = rs->registrate_resolver<test_util::ram_resolver>("edt");
		edt_ram.store(res::tag("edt://templates/prefab_preview.desc"), test_util::to_bytes(k_preview_template));
		descs->register_schema(desc::parse_type_schema(json::parse(k_settings_schema).as_object()));

		hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
		mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
		services.ctx_manager = mgr;
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		services.base_sfactory = &sf;
		// The mesh document makes no preview world without a context manager.
		mesh_services.base_descs = descs.get();
		mesh_services.base_resources = rs.get();
		mesh_services.base_assembler = assembler.get();
		mesh_services.base_sfactory = &sf;
		state.set_autosave_capture([this] { return level_ctrl.capture_autosave(); });
		autosave = make_autosave();
		autosave->tick();
		BOOST_REQUIRE(fs::is_directory(cache / edt::autosave_session_folder(autosave->session())));
	}

	~recovery_fixture()
	{
		recovery.reset();
		autosave.reset();
		documents.shutdown();
		rs->unregistrate_resolver(res::tag::cache);
		rs->unregistrate_resolver(res::tag::default_protocol());
		// The temp folder's own removal takes plain paths: on Windows a record name past 260 would stay, and the
		// sessions of this test with it, for the next test to find.
		std::error_code ignored;
		fs::remove_all(openable(dir.path()), ignored);
	}

	std::unique_ptr<edt::autosave_component> make_autosave()
	{
		auto made = std::make_unique<edt::autosave_component>(edt::autosave_component::ports{ .documents = documents, .events = events,
			.resources = *rs, .jobs = nullptr, .gesture_active = {}, .problems = &problems });
		made->set_clock_for_tests([this] { return now; });
		return made;
	}

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return content; };
		out.layers = [this] { return std::vector<fs::path>{ content }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	// A session folder of another run: session.json and, unless `lock_file` is false, an unheld session.lock.
	std::string other_session(bool lock_file = true, std::string host = edt::this_host_name(), bool locked = true, std::string named = {})
	{
		const std::string id = named.empty() ? edt::autosave_new_session_id() : std::move(named);
		edt::autosave_session_info info;
		info.session = id;
		info.host = std::move(host);
		info.pid = 4242;
		info.started_at = "2026-11-24T09:00:00Z";
		info.locked = locked;
		const fs::path folder = cache / edt::autosave_session_folder(id);
		write_file(folder / "session.json", edt::autosave_session_text(info));
		if (lock_file) write_file(folder / "session.lock", "");
		return id;
	}

	static edt::autosave_meta meta_of(const std::string& session, std::string_view kind, std::string_view source,
		const std::vector<std::byte>& payload, std::string saved_at = "2026-11-24T10:00:00Z")
	{
		edt::autosave_meta meta;
		meta.session = session;
		meta.kind = std::string(kind);
		meta.source = std::string(source);
		meta.generation = 3;
		meta.saved_at = std::move(saved_at);
		meta.host = edt::this_host_name();
		meta.payload_size = payload.size();
		meta.payload_sha256 = cmn::sha256_hex(payload);
		return meta;
	}

	// The payload and the meta text as they are, at the name autosave gives them.
	std::string put_raw(const std::string& session, std::string_view kind_folder, std::string_view leaf, std::string_view payload,
		std::string_view meta_text)
	{
		const std::string file = edt::autosave_session_folder(session) + "/" + std::string(kind_folder) + "/" + std::string(leaf);
		write_file(cache / file, payload);
		write_file(cache / edt::autosave_meta_of(file), meta_text);
		return file;
	}

	std::string put_record(const std::string& session, std::string_view kind, std::string_view source, const std::vector<std::byte>& payload,
		std::string saved_at = "2026-11-24T10:00:00Z")
	{
		const edt::autosave_meta meta = meta_of(session, kind, source, payload, std::move(saved_at));
		const res::tag tag = source.empty() ? res::tag{} : res::tag::make(source);
		const std::string file = edt::autosave_file_of(session, kind, tag);
		const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
		return put_raw(session, kind, edt::autosave_leaf_of(file), text, edt::autosave_meta_text(meta));
	}

	// An autosave made over other bytes of its source than the file holds now.
	void put_record_of_a_changed_source(const std::string& session, std::string_view kind, std::string_view source, const std::vector<std::byte>& payload)
	{
		edt::autosave_meta meta = meta_of(session, kind, source, payload);
		meta.source_size = 3;
		meta.source_sha256 = std::string(64, '0');
		const std::string file = edt::autosave_file_of(session, kind, res::tag::make(source));
		const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
		put_raw(session, kind, edt::autosave_leaf_of(file), text, edt::autosave_meta_text(meta));
	}

	// The meta of a pair whose payload is put under the record's own name, as put_raw writes it.
	static edt::autosave_meta as_old_pair(edt::autosave_meta meta)
	{
		meta.format = edt::k_autosave_format;
		meta.payload.clear();
		return meta;
	}

	// An autosave made over `source_text`.
	void put_record_over(const std::string& session, std::string_view kind, std::string_view source, std::string_view payload,
		std::string_view source_text)
	{
		edt::autosave_meta meta = meta_of(session, kind, source, bytes_of(payload));
		meta.source_size = source_text.size();
		meta.source_sha256 = cmn::sha256_hex(bytes_of(source_text));
		const std::string file = edt::autosave_file_of(session, kind, res::tag::make(source));
		put_raw(session, kind, edt::autosave_leaf_of(file), payload, edt::autosave_meta_text(meta));
	}

	bool session_exists(const std::string& session) const { return fs::exists(cache / edt::autosave_session_folder(session)); }

	edt::recovery_scan_options scan_options() const
	{
		edt::recovery_scan_options options;
		options.cache_root = cache;
		options.own_session = autosave->session();
		options.host = edt::this_host_name();
		options.res_roots = { content };
		if (!lower_layer.empty()) options.res_roots.insert(options.res_roots.begin(), lower_layer);
		return options;
	}

	edt::autosave_recovery::ports recovery_ports()
	{
		edt::autosave_recovery::ports ports;
		ports.cache_root = [this] { return cache; };
		ports.res_roots = [this] {
			std::vector<fs::path> roots;
			if (!lower_layer.empty()) roots.push_back(lower_layer);
			roots.push_back(content);
			return roots;
		};
		ports.own_session = [this] { return autosave->session(); };
		ports.ensure_own_session = [this] { return autosave->ensure_session(); };
		ports.adopt = [this](edt::document_id id, std::uint64_t generation, const std::string& file) { autosave->adopt(id, generation, file); };
		ports.register_frame = [this](std::string_view, std::function<bool()> poll) { frames.push_back(std::move(poll)); };
		ports.headless = false;
		ports.choose = [this](std::string title, std::string text, std::vector<std::string> options, std::function<void(std::optional<std::size_t>)> answer) {
			asked.push_back({ std::move(title), std::move(text), std::move(options), std::move(answer) });
		};
		ports.message = [this](std::string text) { messages.push_back(std::move(text)); };
		ports.is_document_type = [this](std::string_view type) {
			for (const std::string& known : descs->document_types()) {
				if (known == type) return true;
			}
			return false;
		};
		edt::restore_openers openers;
		openers.load_level = [this](const edt::autosave_recovery::restore_request& request, std::function<void(std::string error)> loaded) {
			before_open();
			const res::tag copy{ std::format("memory://editor/recovery/{}/{}", request.serial, request.working_name) };
			rs->store(copy, *request.bytes);
			auto handle = rs->require_sync<scn::level_desc>(copy);
			loaded(level_ctrl.take_loaded_level(handle, request.source, copy) ? std::string{} : std::string{ "the level did not load" });
		};
		openers.open_prefab = [this](const res::tag& tag) {
			before_open();
			auto made = std::make_unique<edt::prefab_document>(services);
			prefab = made.get();
			documents.adopt(std::move(made));
			prefab->set_files(layout());
			prefab->open(tag);
		};
		openers.prefab_opening = [this](const res::tag&) { return prefab_frames > 0 && prefab_frames-- > 0; };
		openers.prefab = [this](const res::tag&) { return prefab; };
		openers.open_mesh = [this](const res::tag& tag) {
			before_open();
			auto made = std::make_unique<edt::mesh_document>(mesh_services);
			mesh = made.get();
			documents.adopt(std::move(made));
			mesh->set_files(layout());
			mesh->open(tag);
			return mesh;
		};
		openers.open_data = [this](const res::tag& tag) -> edt::data_document* {
			before_open();
			auto made = std::make_unique<edt::data_document>(services, layout());
			if (!made->open(tag).opened) return nullptr;
			return &dynamic_cast<edt::data_document&>(documents.adopt(std::move(made)));
		};
		openers.open_shader = [this](const res::tag& tag) {
			before_open();
			for (edt::shader_source_document* open : shaders_open()) {
				if (open->source() == tag) return true;
			}
			auto made = std::make_unique<edt::shader_source_document>(services);
			made->set_files(shader_layout());
			made->open(tag);
			if (!made->is_open()) return false;
			documents.adopt(std::move(made));
			return true;
		};
		edt::install_restore_ports(ports, state, level_ctrl, documents, services, std::move(openers), alive);
		const auto counted = [](edt::autosave_recovery::restore_port port, int& count) {
			return [port = std::move(port), &count](const edt::autosave_recovery::restore_request& request,
				std::function<void(edt::autosave_recovery::restore_outcome)> done) {
				++count;
				port(request, std::move(done));
			};
		};
		ports.restore_scene = counted(std::move(ports.restore_scene), scene_restores);
		ports.restore_prefab = counted(std::move(ports.restore_prefab), other_restores);
		ports.restore_mesh = counted(std::move(ports.restore_mesh), other_restores);
		ports.restore_data = counted(std::move(ports.restore_data), other_restores);
		ports.restore_shader_source = counted(std::move(ports.restore_shader_source), other_restores);
		return ports;
	}

	std::vector<edt::shader_source_document*> shaders_open()
	{
		std::vector<edt::shader_source_document*> out;
		documents.for_each([&out](edt::document& open) {
			if (auto* found = dynamic_cast<edt::shader_source_document*>(&open)) out.push_back(found);
		});
		return out;
	}

	edt::data_document* data_open()
	{
		edt::data_document* found = nullptr;
		documents.for_each([&found](edt::document& open) {
			if (auto* data = dynamic_cast<edt::data_document*>(&open)) found = data;
		});
		return found;
	}

	// What a file watcher does when the file was touched, whatever it holds.
	void signal(std::string_view source)
	{
		rs->signal_changed(res::tag::make(source));
		pump();
	}

	edt::shader_source_document* shader_open()
	{
		const std::vector<edt::shader_source_document*> all = shaders_open();
		return all.empty() ? nullptr : all.front();
	}

	edt::desc_file_layout shader_layout()
	{
		edt::desc_file_layout out = layout();
		if (!lower_layer.empty()) out.layers = [this] { return std::vector<fs::path>{ lower_layer, content }; };
		return out;
	}

	void run(edt::autosave_recovery::ports ports)
	{
		recovery = std::make_unique<edt::autosave_recovery>(std::move(ports));
		recovery->start();
	}
	void run() { run(recovery_ports()); }

	void answer(std::string_view option)
	{
		BOOST_REQUIRE(!asked.empty());
		asked_question question = std::move(asked.front());
		asked.erase(asked.begin());
		for (std::size_t index = 0; index < question.options.size(); ++index) {
			if (question.options[index] == option) {
				question.answer(index);
				return;
			}
		}
		BOOST_FAIL("no such option");
	}

	// The probe another editor would make: true when the lock of `session` can be taken now.
	bool lock_is_free(const std::string& session) const
	{
		const fs::path relative = fs::path(edt::autosave_session_folder(session)) / "session.lock";
		const platform::lock_attempt attempt = platform::file_lock::acquire(cache, relative, platform::lock_open::existing_only);
		return attempt.outcome == platform::lock_outcome::acquired;
	}

	std::vector<std::byte> own_payload(std::string_view kind, std::string_view source) const
	{
		const std::string file = edt::autosave_file_of(autosave->session(), kind, source.empty() ? res::tag{} : res::tag::make(source));
		const std::optional<edt::autosave_meta> meta = edt::parse_autosave_meta(read_file(cache / edt::autosave_meta_of(file)));
		return bytes_of(read_file(cache / (meta ? edt::autosave_payload_of(file, *meta) : file)));
	}

	std::optional<edt::autosave_meta> own_meta(std::string_view kind, std::string_view source) const
	{
		const std::string file = edt::autosave_file_of(autosave->session(), kind, source.empty() ? res::tag{} : res::tag::make(source));
		return edt::parse_autosave_meta(read_file(cache / edt::autosave_meta_of(file)));
	}

	test_util::temp_dir dir{ "edt_autosave_recovery" };
	const fs::path content = dir.path() / "content";
	const fs::path cache = dir.path() / "cache";
	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory sf;
	std::shared_ptr<scn::context_manager> mgr;
	edt::editor_services services;
	edt::editor_services mesh_services;
	edt::editor_events events;
	edt::scene_document state;
	edt::scene_editor scene_ed{ state, services };
	edt::world_controller world_ctrl{ state, services };
	edt::level_controller level_ctrl{ state, services, scene_ed, world_ctrl };
	edt::document_manager documents{ state, events };
	edt::problem_list problems;
	edt::autosave_component::clock::time_point now{ std::chrono::hours(1) };
	std::unique_ptr<edt::autosave_component> autosave;
	// Owned by `documents`, as the editor's are: a record of a document that is not there is taken as closed.
	edt::prefab_document* prefab = nullptr;
	edt::mesh_document* mesh = nullptr;
	fs::path lower_layer;
	std::unique_ptr<edt::autosave_recovery> recovery;
	std::vector<asked_question> asked;
	std::vector<std::string> messages;
	int scene_restores = 0;
	int other_restores = 0;
	// Runs between the recovery's look at the file and the document's own read of it.
	std::function<void()> before_open = [] {};
	int prefab_frames = 0;
	std::vector<std::function<bool()>> frames;
	std::shared_ptr<int> alive = std::make_shared<int>(0);
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAutosaveRecovery, recovery_fixture)

BOOST_AUTO_TEST_CASE(TheOwnSession_IsMadeBeforeTheFirstRecord_AndACleanExitLeavesNoFolder)
{
	const fs::path folder = cache / edt::autosave_session_folder(autosave->session());
	BOOST_TEST(fs::exists(folder / "session.lock"));
	const std::optional<edt::autosave_session_info> info = edt::parse_autosave_session(read_file(folder / "session.json"));
	BOOST_REQUIRE(info.has_value());
	BOOST_TEST(info->session == autosave->session());
	BOOST_TEST(info->host == edt::this_host_name());
	BOOST_TEST(info->locked == autosave->session_locked());
	BOOST_TEST(!fs::exists(folder / "scene"));

	// A level has nothing to capture without its working copy's tag.
	state.editor_tag = tag_of("level.desc");
	state.commit("edit", edt::commit_mode::state_only);
	now += 1s;
	autosave->tick();
	now += 61s;
	autosave->tick();
	BOOST_TEST(fs::exists(cache / edt::autosave_meta_of(edt::autosave_file_of(autosave->session(), "scene", res::tag{}))));

	autosave->shutdown();
	BOOST_TEST(!fs::exists(folder));
}

BOOST_AUTO_TEST_CASE(FormatOneKindFolders_AreRemovedAtStartup_OtherNamesStay)
{
	write_file(cache / "autosave" / "scene" / "untitled", "{}");
	write_file(cache / "autosave" / "data" / "x.desc", "{}");
	write_file(cache / "autosave" / "notes" / "keep.txt", "keep");
	autosave = make_autosave();
	autosave->tick();
	BOOST_TEST(!fs::exists(cache / "autosave" / "scene"));
	BOOST_TEST(!fs::exists(cache / "autosave" / "data"));
	BOOST_TEST(fs::exists(cache / "autosave" / "notes" / "keep.txt"));
}

BOOST_AUTO_TEST_CASE(AHeldLock_IsLive_NothingIsOfferedOrTouched)
{
	const std::string other = other_session();
	const std::string file = put_record(other, "data", "settings.desc", bytes_of("{}"));
	platform::lock_attempt held = platform::file_lock::acquire(cache, fs::path(edt::autosave_session_folder(other)) / "session.lock");
	BOOST_REQUIRE((held.outcome == platform::lock_outcome::acquired));

	run();
	BOOST_TEST(asked.empty());
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(fs::exists(cache / edt::autosave_meta_of(file)));
}

BOOST_AUTO_TEST_CASE(AnUnheldLock_IsDead_AndOffered)
{
	const std::string other = other_session();
	put_record(other, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].title == std::string(edt::autosave_recovery::k_title));
	BOOST_TEST(asked[0].options[0] == std::string(edt::autosave_recovery::k_restore));
	// Held by the scanner while the question is open.
	BOOST_TEST(!lock_is_free(other));
}

BOOST_AUTO_TEST_CASE(AMissingLock_InAFreshFolder_IsAnEditorStarting_InAnOldOneItIsOffered)
{
	const std::string other = other_session(false);
	put_record(other, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_TEST(asked.empty());
	BOOST_TEST(!fs::exists(cache / edt::autosave_session_folder(other) / "session.lock"));

	fs::last_write_time(cache / edt::autosave_session_folder(other), fs::file_time_type::clock::now() - 10min);
	run();
	BOOST_TEST(asked.size() == 1u);
}

// A lock file and no session.json yet in a young folder: an editor between its lock and its session.json.
BOOST_AUTO_TEST_CASE(ALockFileWithoutSessionJson_InAFreshFolder_IsAnEditorStarting_InAnOldOneItIsDead)
{
	const std::string other = other_session();
	const fs::path folder = cache / edt::autosave_session_folder(other);
	fs::remove(folder / "session.json");
	put_record(other, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_TEST(asked.empty());
	BOOST_TEST(fs::exists(folder / "session.lock"));
	BOOST_TEST(lock_is_free(other));

	fs::last_write_time(folder, fs::file_time_type::clock::now() - 10min);
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].title == std::string(edt::autosave_recovery::k_title));
}

// A folder not listed whole may hold records the scan never saw: Discard all leaves it, with its lock file.
BOOST_AUTO_TEST_CASE(ASessionNotReadWhole_IsNeverRemoved_DiscardTakesOnlyWhatItRead)
{
	const std::string other = other_session();
	const fs::path folder = cache / edt::autosave_session_folder(other);
	for (int index = 0; index < 70; ++index) write_file(folder / std::format("extra{}.txt", index), "x");
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("was not fully read") != std::string::npos);
	answer(edt::autosave_recovery::k_discard);
	BOOST_TEST(fs::exists(folder));
	BOOST_TEST(fs::exists(folder / "session.lock"));
	BOOST_TEST(fs::exists(folder / "session.json"));
	BOOST_TEST(lock_is_free(other));
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(AKindFolderThatCannotBeListed_KeepsTheSession)
{
	if (::geteuid() == 0) {
		BOOST_TEST_MESSAGE("running as root: a folder without permissions is still listed");
		return;
	}
	const std::string other = other_session();
	const fs::path folder = cache / edt::autosave_session_folder(other);
	put_record(other, "data", "gone.desc", bytes_of("{}"));
	put_record(other, "prefab", "p.prefab.desc", bytes_of("{}"));
	fs::permissions(folder / "prefab", fs::perms::none);
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	answer(edt::autosave_recovery::k_discard);
	fs::permissions(folder / "prefab", fs::perms::owner_all);
	BOOST_TEST(fs::exists(folder / "prefab" / "p.prefab.desc"));
	BOOST_TEST(fs::exists(folder / "session.lock"));
	BOOST_TEST(!fs::exists(cache / edt::autosave_file_of(other, "data", res::tag::make("gone.desc"))));
}
#endif

BOOST_AUTO_TEST_CASE(ALockFileSystemWithoutLocks_IsUnverifiable_LaterFirst_AndLaterDeletesNothing)
{
	const std::string other = other_session();
	const std::string file = put_record(other, "data", "settings.desc", bytes_of("{}"));
	edt::autosave_recovery::ports ports = recovery_ports();
	ports.lock = [](const fs::path&, const fs::path&, platform::lock_open) {
		platform::lock_attempt attempt;
		attempt.outcome = platform::lock_outcome::unsupported;
		attempt.error = "no locks here";
		return attempt;
	};
	run(std::move(ports));
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].title == std::string(edt::autosave_recovery::k_title_unverifiable));
	BOOST_TEST(asked[0].options[0] == std::string(edt::autosave_recovery::k_later));
	BOOST_TEST(asked[0].text.find("cannot tell whether that editor still runs") != std::string::npos);
	asked[0].answer(0);
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(fs::exists(cache / edt::autosave_session_folder(other) / "session.json"));
}

BOOST_AUTO_TEST_CASE(AnotherHost_OrASessionWithoutALock_IsUnverifiable)
{
	const std::string remote_session = other_session(true, "build-machine-7");
	put_record(remote_session, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].options[0] == std::string(edt::autosave_recovery::k_later));
	BOOST_TEST(asked[0].text.find("may still be running on build-machine-7") != std::string::npos);
	asked[0].answer(std::nullopt);
	asked.clear();
	fs::remove_all(cache / edt::autosave_session_folder(remote_session));

	const std::string unlocked = other_session(true, edt::this_host_name(), false);
	put_record(unlocked, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].title == std::string(edt::autosave_recovery::k_title_unverifiable));
}

BOOST_AUTO_TEST_CASE(TwoScanners_OfOneDeadSession_TheSecondSeesItLive)
{
	const std::string other = other_session();
	put_record(other, "data", "settings.desc", bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);

	std::vector<asked_question> first = std::move(asked);
	asked.clear();
	edt::autosave_recovery second(recovery_ports());
	second.start();
	BOOST_TEST(asked.empty());
	first[0].answer(std::nullopt);
}

BOOST_AUTO_TEST_CASE(Later_KeepsEverything_AndLetsGoOfTheLock)
{
	const std::string other = other_session();
	const std::string file = put_record(other, "data", "settings.desc", bytes_of("{}"));
	run();
	answer(edt::autosave_recovery::k_later);
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(lock_is_free(other));
	BOOST_TEST(!recovery->busy());
}

BOOST_AUTO_TEST_CASE(DiscardAll_RemovesTheDeadSessionsFolder)
{
	const std::string other = other_session();
	put_record(other, "data", "missing.desc", bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("source missing: can only be discarded") != std::string::npos);
	answer(edt::autosave_recovery::k_discard);
	BOOST_TEST(!session_exists(other));
	BOOST_TEST(session_exists(autosave->session()));
}

BOOST_AUTO_TEST_CASE(Headless_AsksNothing_KeepsTheFiles_AndLetsGoOfTheLock)
{
	const std::string other = other_session();
	const std::string file = put_record(other, "data", "settings.desc", bytes_of("{}"));
	edt::autosave_recovery::ports ports = recovery_ports();
	ports.headless = true;
	run(std::move(ports));
	BOOST_TEST(asked.empty());
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(lock_is_free(other));
}

BOOST_AUTO_TEST_CASE(TheRecordsThatFailACheck_AreRejected_WithTheirReason)
{
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of("{\"a\":1}");
	const std::string text = "{\"a\":1}";
	// Wrong payload name.
	put_raw(other, "data", "other.desc", text, edt::autosave_meta_text(meta_of(other, "data", "named.desc", payload)));
	// Another session in the meta.
	put_raw(other, "data", "b.desc", text, edt::autosave_meta_text(meta_of(edt::autosave_new_session_id(), "data", "b.desc", payload)));
	// Another kind in the meta than the folder.
	put_raw(other, "data", "c.prefab.desc", text, edt::autosave_meta_text(meta_of(other, "prefab", "c.prefab.desc", payload)));
	// A meta over 64 KiB.
	put_raw(other, "data", "d.desc", text, edt::autosave_meta_text(meta_of(other, "data", "d.desc", payload)) + std::string(70 << 10, ' '));
	// A size and a hash that are not the payload's.
	edt::autosave_meta sized = meta_of(other, "data", "e.desc", payload);
	sized.payload_size += 1;
	put_raw(other, "data", "e.desc", text, edt::autosave_meta_text(sized));
	edt::autosave_meta hashed = meta_of(other, "data", "f.desc", payload);
	hashed.payload_sha256 = std::string(64, '0');
	put_raw(other, "data", "f.desc", text, edt::autosave_meta_text(hashed));
	// A folder of no known kind.
	put_raw(other, "texture", "g.desc", text, edt::autosave_meta_text(meta_of(other, "texture", "g.desc", payload)));
	// A source outside res://.
	put_raw(other, "data", "%2E%2E%2Fh.desc", text, edt::autosave_meta_text(meta_of(other, "data", "../h.desc", payload)));
	// A folder whose name is no session.
	put_raw("not-a-session", "data", "i.desc", text, edt::autosave_meta_text(meta_of("not-a-session", "data", "i.desc", payload)));
	write_file(cache / "autosave" / "not-a-session" / "session.lock", "");
#if !defined(_WIN32)
	const std::string linked = put_record(other, "data", "j.desc", payload);
	fs::remove(cache / edt::autosave_meta_of(linked));
	write_file(dir.path() / "outside.json", edt::autosave_meta_text(meta_of(other, "data", "j.desc", payload)));
	fs::create_symlink(dir.path() / "outside.json", cache / edt::autosave_meta_of(linked));
	const std::string linked_payload = put_record(other, "data", "k.desc", payload);
	fs::remove(cache / linked_payload);
	write_file(dir.path() / "outside.desc", text);
	fs::create_symlink(dir.path() / "outside.desc", cache / linked_payload);
#endif

	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_REQUIRE(scan.sessions.size() == 1u);
	const edt::recovery_session& session = scan.sessions[0];
	BOOST_TEST(session.id == other);
	BOOST_TEST(session.records.empty());
	std::vector<std::string> reasons;
	for (const edt::recovery_rejected& rejected : session.rejected) reasons.push_back(rejected.reason);
	const auto has = [&reasons](std::string_view part) {
		for (const std::string& reason : reasons) {
			if (reason.find(part) != std::string::npos) return true;
		}
		return false;
	};
	BOOST_TEST(has("file name is not the one of its source"));
	BOOST_TEST(has("is not the folder's"));
	BOOST_TEST(has("larger than 64 KiB"));
	BOOST_TEST(has("size is not the meta's"));
	BOOST_TEST(has("SHA-256 is not the meta's"));
	BOOST_TEST(has("not a folder of a known kind"));
	BOOST_TEST(has("not a path inside res://"));
#if !defined(_WIN32)
	BOOST_TEST(has("the meta is not a regular file"));
	BOOST_TEST(has("the autosave is not a regular file"));
	BOOST_TEST(reasons.size() == 10u);
#else
	BOOST_TEST(reasons.size() == 8u);
#endif
}

BOOST_AUTO_TEST_CASE(APayloadOfAnotherRecord_OrALinkInItsPlace_IsRejected_AndLeftAloneByItsRemoval)
{
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of("{\"a\":1}");
	const std::string theirs = put_record(other, "data", "theirs.desc", payload);
	edt::autosave_meta foreign = meta_of(other, "data", "mine.desc", payload);
	foreign.format = edt::k_autosave_meta_format;
	foreign.payload = "theirs.desc";
	const std::string mine = edt::autosave_file_of(other, "data", res::tag::make("mine.desc"));
	write_file(cache / edt::autosave_meta_of(mine), edt::autosave_meta_text(foreign));
	std::vector<std::string> removed{ mine };
#if !defined(_WIN32)
	edt::autosave_meta linking = meta_of(other, "data", "linked.desc", payload);
	linking.format = edt::k_autosave_meta_format;
	linking.payload = "linked.desc.0123456789abcdef";
	const std::string linked = edt::autosave_file_of(other, "data", res::tag::make("linked.desc"));
	write_file(cache / edt::autosave_meta_of(linked), edt::autosave_meta_text(linking));
	write_file(dir.path() / "outside.desc", "{\"a\":1}");
	fs::create_symlink(dir.path() / "outside.desc", cache / edt::autosave_payload_of(linked, linking));
	removed.push_back(linked);
#endif

	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_REQUIRE(scan.sessions.size() == 1u);
	BOOST_TEST(scan.sessions[0].records.size() == 1u);
	BOOST_TEST(scan.sessions[0].rejected.size() == removed.size());
	for (const std::string& file : removed) {
		static_cast<void>(edt::remove_autosave_files(cache, file));
	}
	BOOST_TEST(fs::exists(cache / theirs));
#if !defined(_WIN32)
	BOOST_TEST(fs::exists(dir.path() / "outside.desc"));
#endif
}

BOOST_AUTO_TEST_CASE(MoreThan256Records_TheRestAreCountedNotRead)
{
	const std::string other = other_session();
	for (int index = 0; index < 260; ++index) put_record(other, "data", std::format("d/{}.desc", index), bytes_of("{}"));
	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_REQUIRE(scan.sessions.size() == 1u);
	BOOST_TEST(scan.sessions[0].records.size() + scan.sessions[0].rejected.size() == 256u);
	BOOST_TEST(scan.sessions[0].over_limit == 4u);
}

// Review of #1342: Discard all takes only the records it read; those past a limit stay for the next start.
BOOST_AUTO_TEST_CASE(DiscardAll_OfASessionWithRecordsPastTheLimit_KeepsTheUnreadOnes)
{
	const std::string other = other_session();
	for (int index = 0; index < 260; ++index) put_record(other, "data", std::format("d/{}.desc", index), bytes_of("{}"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	answer(edt::autosave_recovery::k_discard);
	BOOST_TEST(session_exists(other));
	std::size_t metas = 0;
	for (const auto& entry : fs::directory_iterator(cache / "autosave" / other / "data")) {
		if (entry.path().filename().string().ends_with(".autosave.json")) ++metas;
	}
	BOOST_TEST(metas == 4u);
	BOOST_TEST(lock_is_free(other));
}

BOOST_AUTO_TEST_CASE(TheQuestion_ShowsTextFromFilesAsData_AndAChangedSource)
{
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string other = other_session();
	const std::string long_source = std::string(220, 'x') + ".desc";
	put_record(other, "data", long_source, bytes_of("{}"), "2026-11-24T10:00:00Z");
	const std::vector<std::byte> payload = bytes_of("{}");
	edt::autosave_meta changed = meta_of(other, "data", "settings.desc", payload, "2026\x01-11");
	changed.source_size = 3;
	changed.source_sha256 = std::string(64, '0');
	const std::string file = edt::autosave_file_of(other, "data", res::tag::make("settings.desc"));
	put_raw(other, "data", edt::autosave_leaf_of(file), "{}", edt::autosave_meta_text(changed));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	const std::string& text = asked[0].text;
	BOOST_TEST(text.find(std::string(200, 'x') + "...") != std::string::npos);
	BOOST_TEST(text.find(std::string(201, 'x')) == std::string::npos);
	BOOST_TEST(text.find("2026\\x01-11") != std::string::npos);
	BOOST_TEST(text.find('\x01') == std::string::npos);
	BOOST_TEST(text.find("file changed on disk since the autosave") != std::string::npos);

	BOOST_TEST(edt::recovery_shown_text(std::string(300, 'y')) == std::string(200, 'y') + "...");
	BOOST_TEST(edt::recovery_shown_text("a\nb\x7f\xff") == "a\\x0Ab\\x7F\\xFF");
}

BOOST_AUTO_TEST_CASE(AnUntitledLevel_IsRestoredDirty_AndItsAutosaveMovesIntoThisSession)
{
	const std::vector<std::byte> payload = bytes_of(level_text("Barrel"));
	const std::string other = other_session();
	put_record(other, "scene", "", payload);
	const std::set<fs::path> before = folders_below(content);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_TEST(state.is_dirty());
	BOOST_TEST(!state.level_tag.is_valid());
	BOOST_REQUIRE(!state.world_descs.empty());
	BOOST_TEST(state.world_descs[0].get_root().children[0].name == "Barrel");
	BOOST_TEST((folders_below(content) == before));
	BOOST_TEST((own_payload("scene", "") == payload));
	const std::optional<edt::autosave_meta> meta = own_meta("scene", "");
	BOOST_REQUIRE(meta.has_value());
	BOOST_TEST(meta->session == autosave->session());
	BOOST_TEST(meta->host == edt::this_host_name());
	BOOST_TEST(!session_exists(other));
	BOOST_TEST(autosave->written_file(state.id()) == edt::autosave_file_of(autosave->session(), "scene", res::tag{}));
}

BOOST_AUTO_TEST_CASE(ALevelWithASource_IsRestoredDirty_ItsFileUnchanged)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	const std::string on_disk = read_file(content / "levels" / "a.desc");
	const std::vector<std::byte> payload = bytes_of(level_text("Barrel"));
	const std::string other = other_session();
	put_record(other, "scene", "levels/a.desc", payload);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_TEST(state.is_dirty());
	BOOST_TEST((state.level_tag == res::tag::make("levels/a.desc")));
	BOOST_REQUIRE(!state.world_descs.empty());
	BOOST_TEST(state.world_descs[0].get_root().children[0].name == "Barrel");
	BOOST_TEST(read_file(content / "levels" / "a.desc") == on_disk);
	BOOST_TEST((own_payload("scene", "levels/a.desc") == payload));
	BOOST_TEST(!session_exists(other));
}

// #1823: what somebody else wrote into the file after the autosave is not lost to the first Save after a Restore.
BOOST_AUTO_TEST_CASE(ALevel_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	const std::string on_disk = read_file(content / "levels" / "a.desc");
	put_record_of_a_changed_source(other_session(), "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(state.is_dirty());
	BOOST_TEST(!level_ctrl.quick_save_level());
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(state.is_dirty());
	BOOST_TEST(read_file(content / "levels" / "a.desc") == on_disk);

	signal("levels/a.desc");
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(!level_ctrl.quick_save_level());

	const edt::save_result overwritten = level_ctrl.overwrite_disk_change();
	BOOST_REQUIRE_MESSAGE(overwritten.saved, overwritten.error);
	BOOST_TEST(!state.changed_on_disk());
	BOOST_TEST(read_file(content / "levels" / "a.desc").find("Barrel") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ALevel_WhoseFileChangedSinceTheAutosave_TakesTheFileOnReload)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	put_record_of_a_changed_source(other_session(), "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(state.is_dirty());
	const std::string error = level_ctrl.reload_from_disk();
	BOOST_REQUIRE_MESSAGE(error.empty(), error);
	BOOST_TEST(!state.changed_on_disk());
	BOOST_TEST(!state.is_dirty());
	BOOST_REQUIRE(!state.world_descs.empty());
	BOOST_TEST(state.world_descs[0].get_root().children[0].name == "Crate");
}

BOOST_AUTO_TEST_CASE(SaveAll_AsksAboutTheRestoredDocuments_WhoseFilesChanged_AndWritesNone)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string level_on_disk = read_file(content / "levels" / "a.desc");
	const std::string data_on_disk = read_file(content / "settings.desc");
	const std::string other = other_session();
	put_record_of_a_changed_source(other, "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	put_record_of_a_changed_source(other, "data", "settings.desc", bytes_of(R"({"__type":"test.recovery_settings","speed":5.0})"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());

	edt::save_all_scene_ports ports;
	ports.level_path = [this] { return std::string(state.level_tag.relative()); };
	ports.quick_save = [this] { return level_ctrl.quick_save_level(); };
	ports.disk_conflict = [this] { return level_ctrl.disk_conflict(); };
	const edt::save_all_report report = edt::save_all_write(documents, ports);

	BOOST_TEST(report.saved.empty());
	BOOST_TEST(report.failed.empty());
	BOOST_REQUIRE_EQUAL(report.asked.size(), 2u);
	for (const edt::save_all_ask& ask : report.asked) BOOST_TEST((ask.question == edt::save_all_question::disk_changed));
	BOOST_TEST(read_file(content / "levels" / "a.desc") == level_on_disk);
	BOOST_TEST(read_file(content / "settings.desc") == data_on_disk);
}

// The autosave of the restored level must not name the changed file as the one its edits were made over.
BOOST_AUTO_TEST_CASE(ASecondCrash_AfterARestoreOverAChangedFile_RestoresTheConflictAgain)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	const std::string on_disk = read_file(content / "levels" / "a.desc");
	put_record_of_a_changed_source(other_session(), "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(state.changed_on_disk());

	state.commit("Edit after the restore", edt::commit_mode::state_only);
	autosave->tick();
	now += 61s;
	autosave->tick();
	std::optional<edt::autosave_meta> written = own_meta("scene", "levels/a.desc");
	BOOST_REQUIRE(written.has_value());
	BOOST_TEST(written->generation == state.generation());
	BOOST_TEST(written->source_sha256.empty());

	const std::vector<std::byte> payload = own_payload("scene", "levels/a.desc");
	const std::string crashed = other_session();
	written->session = crashed;
	const std::string file = edt::autosave_file_of(crashed, "scene", res::tag::make("levels/a.desc"));
	put_raw(crashed, "scene", edt::autosave_leaf_of(file), std::string(reinterpret_cast<const char*>(payload.data()), payload.size()),
		edt::autosave_meta_text(as_old_pair(*written)));
	run();
	BOOST_REQUIRE(!asked.empty());
	BOOST_TEST(asked[0].text.find("not checked whether the file changed on disk") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);

	BOOST_TEST(messages.empty());
	BOOST_TEST(scene_restores == 2);
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(!level_ctrl.quick_save_level());
	BOOST_TEST(read_file(content / "levels" / "a.desc") == on_disk);
}

BOOST_AUTO_TEST_CASE(AFileChangedWhileTheQuestionStoodOpen_IsAConflictToo)
{
	const std::string first = level_text("Crate");
	write_file(content / "levels" / "a.desc", first);
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of(level_text("Barrel"));
	edt::autosave_meta meta = meta_of(other, "scene", "levels/a.desc", payload);
	meta.source_size = first.size();
	meta.source_sha256 = cmn::sha256_hex(bytes_of(first));
	const std::string file = edt::autosave_file_of(other, "scene", res::tag::make("levels/a.desc"));
	put_raw(other, "scene", edt::autosave_leaf_of(file), level_text("Barrel"), edt::autosave_meta_text(meta));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("changed on disk") == std::string::npos);
	write_file(content / "levels" / "a.desc", level_text("Somebody"));
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(!level_ctrl.quick_save_level());
	BOOST_TEST(read_file(content / "levels" / "a.desc") == level_text("Somebody"));
}

BOOST_AUTO_TEST_CASE(AFileGoneWhileTheQuestionStoodOpen_IsNotMadeAgain_AndTheAutosaveIsKept)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	const std::string other = other_session();
	const std::string kept = put_record(other, "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	fs::remove(content / "levels" / "a.desc");
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(scene_restores == 0);
	BOOST_REQUIRE_EQUAL(messages.size(), 1u);
	BOOST_TEST(messages[0].find("its file is gone") != std::string::npos);
	BOOST_TEST(!fs::exists(content / "levels" / "a.desc"));
	BOOST_TEST(fs::exists(cache / kept));
}

BOOST_AUTO_TEST_CASE(ALevel_WhoseFileIsTheOneOfTheAutosave_IsSavedWithoutAQuestion)
{
	const std::string on_disk = level_text("Crate");
	write_file(content / "levels" / "a.desc", on_disk);
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of(level_text("Barrel"));
	edt::autosave_meta meta = meta_of(other, "scene", "levels/a.desc", payload);
	meta.source_size = on_disk.size();
	meta.source_sha256 = cmn::sha256_hex(bytes_of(on_disk));
	const std::string file = edt::autosave_file_of(other, "scene", res::tag::make("levels/a.desc"));
	put_raw(other, "scene", edt::autosave_leaf_of(file), level_text("Barrel"), edt::autosave_meta_text(meta));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(state.is_dirty());
	BOOST_TEST(!state.changed_on_disk());
	BOOST_TEST(level_ctrl.quick_save_level());
	BOOST_TEST(read_file(content / "levels" / "a.desc").find("Barrel") != std::string::npos);
}

// The file is written between the last look of the recovery and the document's own read of it: what the document read is not
// the file the autosave was made over.
BOOST_AUTO_TEST_CASE(ALevel_WhoseFileIsWrittenWhileItOpens_IsAConflictToo)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	put_record_over(other_session(), "scene", "levels/a.desc", level_text("Barrel"), level_text("Crate"));
	before_open = [this] { write_file(content / "levels" / "a.desc", level_text("Somebody")); };
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(!level_ctrl.quick_save_level());
	BOOST_TEST(read_file(content / "levels" / "a.desc") == level_text("Somebody"));
}

BOOST_AUTO_TEST_CASE(APrefab_WhoseFileIsWrittenWhileItOpensOverFrames_IsAConflictToo)
{
	const auto with_child = [](std::string_view name) {
		std::string text = k_prefab;
		text.replace(text.find("arm"), 3, name);
		return text;
	};
	const fs::path file = content / "prefabs" / "a.prefab.desc";
	write_file(file, k_prefab);
	put_record_over(other_session(), "prefab", "prefabs/a.prefab.desc", with_child("leg"), k_prefab);
	before_open = [&] { write_file(file, with_child("eye")); };
	prefab_frames = 2;
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(prefab != nullptr);
	BOOST_TEST(!prefab->is_dirty());
	BOOST_REQUIRE_EQUAL(frames.size(), 1u);
	BOOST_TEST(frames[0]());
	BOOST_TEST(!frames[0]());

	BOOST_TEST(messages.empty());
	BOOST_TEST(prefab->is_dirty());
	BOOST_TEST(prefab->changed_on_disk());
	BOOST_TEST(!prefab->save().saved);
	BOOST_TEST(read_file(file) == with_child("eye"));
}

BOOST_AUTO_TEST_CASE(ADataDocument_WhoseFileIsWrittenWhileItOpens_IsAConflictToo)
{
	const auto with_speed = [](int speed) { return std::format(R"({{"__type":"test.recovery_settings","speed":{}.0}})", speed); };
	write_file(content / "settings.desc", with_speed(2));
	put_record_over(other_session(), "data", "settings.desc", with_speed(5), with_speed(2));
	before_open = [&] { write_file(content / "settings.desc", with_speed(3)); };
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(data_open() != nullptr);
	BOOST_TEST(data_open()->is_dirty());
	BOOST_TEST(data_open()->changed_on_disk());
	BOOST_TEST(!data_open()->save().saved);
	BOOST_TEST(read_file(content / "settings.desc") == with_speed(3));
}

// A document that read its file from the autosave's own version is restored without a question, whatever its kind.
BOOST_AUTO_TEST_CASE(ADataDocument_WhoseFileIsTheOneOfTheAutosave_IsSavedWithoutAQuestion)
{
	const std::string on_disk = R"({"__type":"test.recovery_settings","speed":2.0})";
	write_file(content / "settings.desc", on_disk);
	put_record_over(other_session(), "data", "settings.desc", R"({"__type":"test.recovery_settings","speed":5.0})", on_disk);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(data_open() != nullptr);
	BOOST_TEST(!data_open()->changed_on_disk());
	const edt::save_result saved = data_open()->save();
	BOOST_TEST(saved.saved, saved.error);
	BOOST_TEST(read_file(content / "settings.desc") != on_disk);
}

// Another program holds the file at the moment of the restore: the level is flagged all the same.
BOOST_AUTO_TEST_CASE(ALevel_WhoseFileCannotBeReadWhenTheConflictIsRaised_IsFlaggedAllTheSame)
{
	const fs::path file = content / "levels" / "a.desc";
	write_file(file, level_text("Crate"));
	put_record_over(other_session(), "scene", "levels/a.desc", level_text("Barrel"), level_text("Crate"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(state.is_dirty());
	BOOST_REQUIRE(!state.changed_on_disk());

	fs::remove(file);
	level_ctrl.raise_conflict();
	BOOST_TEST(state.changed_on_disk());
	write_file(file, level_text("Crate"));
	signal("levels/a.desc");
	BOOST_TEST(state.changed_on_disk());
	BOOST_TEST(!level_ctrl.quick_save_level());
	BOOST_TEST(read_file(file) == level_text("Crate"));
}

// The file was changed and the watcher has not said so (or never will): the autosave must not name that file as its own.
BOOST_AUTO_TEST_CASE(AnAutosave_OverAFileChangedWithoutASignal_NamesNoHash_AndItsRestoreIsAConflict)
{
	const fs::path file = content / "settings.desc";
	write_file(file, R"({"__type":"test.recovery_settings","speed":2.0})");
	auto made = std::make_unique<edt::data_document>(services, layout());
	BOOST_REQUIRE(made->open(res::tag::make("settings.desc")).opened);
	auto& edited = dynamic_cast<edt::data_document&>(documents.adopt(std::move(made)));
	BOOST_REQUIRE(edited.edit([](json::value& shown) {
		shown.as_object()["speed"] = 5.0;
		return true;
	}));
	const std::string by_somebody = R"({"__type":"test.recovery_settings","speed":3.0})";
	write_file(file, by_somebody);
	autosave->tick();
	now += 61s;
	autosave->tick();
	std::optional<edt::autosave_meta> written = own_meta("data", "settings.desc");
	BOOST_REQUIRE(written.has_value());
	BOOST_TEST(written->source_sha256.empty());
	BOOST_TEST(!written->source_size.has_value());
	const std::vector<std::byte> payload = own_payload("data", "settings.desc");
	documents.close(edited.id());

	const std::string crashed = other_session();
	written->session = crashed;
	put_raw(crashed, "data", "settings.desc", std::string(reinterpret_cast<const char*>(payload.data()), payload.size()),
		edt::autosave_meta_text(as_old_pair(*written)));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(data_open() != nullptr);
	BOOST_TEST(data_open()->changed_on_disk());
	BOOST_TEST(!data_open()->save().saved);
	BOOST_TEST(read_file(file) == by_somebody);
}

BOOST_AUTO_TEST_CASE(AnAgent_IsRefusedTheSaveOfARestoredLevel_WhoseFileChanged)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	const std::string on_disk = read_file(content / "levels" / "a.desc");
	put_record_of_a_changed_source(other_session(), "scene", "levels/a.desc", bytes_of(level_text("Barrel")));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(state.is_dirty());

	edt::dialog_service dialogs;
	edt::action_registry actions;
	edt::save_all_scene_ports scene;
	scene.level_path = [this] { return std::string(state.level_tag.relative()); };
	scene.quick_save = [this] { return level_ctrl.quick_save_level(); };
	scene.disk_conflict = [this] { return level_ctrl.disk_conflict(); };
	edt::file_menu_hooks hooks;
	hooks.has_scene = [] { return true; };
	hooks.is_dirty = [this] { return state.is_dirty(); };
	hooks.level_path = scene.level_path;
	hooks.quick_save = scene.quick_save;
	hooks.save_level_as = [this](const std::string& path) { return level_ctrl.save_level_as(path); };
	hooks.level_disk_conflict = scene.disk_conflict;
	hooks.save_all = [this, scene] { return edt::save_all_write(documents, scene); };
	edt::file_menu menu(dialogs, actions, std::move(hooks));
	menu.register_actions();

	const cmd::result saved = actions.commands().invoke("file.save", json::object{}, cmd::origin::agent("s1"));
	BOOST_TEST(!saved.ok);
	BOOST_TEST(saved.code == cmd::codes::needs_input, saved.error);
	const cmd::result all = actions.commands().invoke("file.save_all", json::object{}, cmd::origin::agent("s1"));
	BOOST_TEST(!all.ok);
	BOOST_TEST(all.code == cmd::codes::needs_input, all.error);
	BOOST_TEST(state.is_dirty());
	BOOST_TEST(read_file(content / "levels" / "a.desc") == on_disk);
}

BOOST_AUTO_TEST_CASE(OnlyTheNewestLevel_IsRestored_TheOthersAreKept)
{
	write_file(content / "levels" / "a.desc", level_text("Crate"));
	write_file(content / "levels" / "b.desc", level_text("Crate"));
	const std::string older = other_session();
	const std::string kept = put_record(older, "scene", "levels/a.desc", bytes_of(level_text("Old")), "2026-11-24T09:00:00Z");
	const std::string newer = other_session();
	put_record(newer, "scene", "levels/b.desc", bytes_of(level_text("New")), "2026-11-24T11:00:00Z");
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("only one level can be open") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(scene_restores == 1);
	BOOST_TEST(state.world_descs[0].get_root().children[0].name == "New");
	BOOST_TEST(fs::exists(cache / kept));
	BOOST_TEST(session_exists(older));
	BOOST_TEST(!session_exists(newer));
	BOOST_TEST(lock_is_free(older));
}

BOOST_AUTO_TEST_CASE(AKindThatDoesNotFitItsSource_IsNotRestored)
{
	write_file(content / "shaders" / "a.glsl", "void main() {}");
	write_file(content / "prefabs" / "p.prefab.desc", k_prefab);
	const std::string other = other_session();
	const std::string glsl = put_record(other, "scene", "shaders/a.glsl", bytes_of(level_text("X")));
	const std::string prefab_file = put_record(other, "scene", "prefabs/p.prefab.desc", bytes_of(level_text("Y")));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("its source is not a level file") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(scene_restores == 0);
	BOOST_TEST(fs::exists(cache / glsl));
	BOOST_TEST(fs::exists(cache / prefab_file));
	BOOST_TEST(session_exists(other));
}

BOOST_AUTO_TEST_CASE(AMissingSource_IsNotRestored_DiscardRemovesIt)
{
	const std::string other = other_session();
	const std::string file = put_record(other, "data", "gone.desc", bytes_of(R"({"__type":"test.recovery_settings"})"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(fs::exists(cache / file));

	run();
	answer(edt::autosave_recovery::k_discard);
	BOOST_TEST(!session_exists(other));
}

BOOST_AUTO_TEST_CASE(APrefab_IsRestoredDirty_ItsFileUnchanged)
{
	write_file(content / "prefabs" / "a.prefab.desc", k_prefab);
	const std::string on_disk = read_file(content / "prefabs" / "a.prefab.desc");
	std::vector<std::byte> payload;
	{
		edt::prefab_document edited(services);
		edited.assign_id(71);
		edited.open(res::tag::make("prefabs/a.prefab.desc"));
		BOOST_REQUIRE(edited.is_open());
		BOOST_REQUIRE(edited.edit([](scn::prefab_desc& working) {
			working.get_root().children[0].name = "leg";
			return true;
		}));
		payload = edited.autosave_capture().bytes;
		edited.close();
	}
	BOOST_REQUIRE(!payload.empty());
	const std::string other = other_session();
	put_record(other, "prefab", "prefabs/a.prefab.desc", payload);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(prefab != nullptr);
	BOOST_TEST(prefab->is_dirty());
	BOOST_TEST(prefab->working()->get_root().children[0].name == "leg");
	BOOST_TEST((prefab->autosave_capture().bytes == payload));
	BOOST_TEST(read_file(content / "prefabs" / "a.prefab.desc") == on_disk);
	BOOST_TEST((own_payload("prefab", "prefabs/a.prefab.desc") == payload));
	BOOST_TEST(own_meta("prefab", "prefabs/a.prefab.desc").value_or(edt::autosave_meta{}).session == autosave->session());
	BOOST_TEST(!session_exists(other));
}

BOOST_AUTO_TEST_CASE(APrefab_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt)
{
	write_file(content / "prefabs" / "a.prefab.desc", k_prefab);
	const std::string on_disk = read_file(content / "prefabs" / "a.prefab.desc");
	std::string edited = on_disk;
	const std::size_t name = edited.find("\"arm\"");
	BOOST_REQUIRE(name != std::string::npos);
	edited.replace(name, 5, "\"leg\"");
	put_record_of_a_changed_source(other_session(), "prefab", "prefabs/a.prefab.desc", bytes_of(edited));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(prefab != nullptr);
	BOOST_REQUIRE(prefab->is_dirty());
	BOOST_TEST(!prefab->save().saved);
	BOOST_TEST(prefab->changed_on_disk());
	BOOST_TEST(prefab->is_dirty());
	BOOST_TEST(read_file(content / "prefabs" / "a.prefab.desc") == on_disk);

	signal("prefabs/a.prefab.desc");
	BOOST_TEST(prefab->changed_on_disk());
	const edt::save_result overwritten = prefab->overwrite();
	BOOST_REQUIRE_MESSAGE(overwritten.saved, overwritten.error);
	BOOST_TEST(!prefab->changed_on_disk());
	BOOST_TEST(read_file(content / "prefabs" / "a.prefab.desc").find("leg") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AMesh_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt)
{
	const res::tag geometry{ "res://shapes/crate.geom.desc" };
	const edt::mesh::shape_asset_result now_there = edt::mesh::build_shape_asset(edt::mesh::box_params{}, geometry);
	edt::mesh::box_params larger;
	larger.size *= 2.f;
	const edt::mesh::shape_asset_result autosaved = edt::mesh::build_shape_asset(larger, geometry);
	BOOST_REQUIRE(now_there.files.has_value() && autosaved.files.has_value());
	write_file(content / "shapes" / "crate.poly.desc", now_there.files->poly);
	const std::string on_disk = read_file(content / "shapes" / "crate.poly.desc");
	put_record_of_a_changed_source(other_session(), "mesh", "shapes/crate.poly.desc", bytes_of(autosaved.files->poly));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(mesh != nullptr);
	BOOST_REQUIRE(mesh->is_dirty());
	BOOST_TEST(!mesh->save().saved);
	BOOST_TEST(mesh->changed_on_disk());
	BOOST_TEST(mesh->is_dirty());
	BOOST_TEST(read_file(content / "shapes" / "crate.poly.desc") == on_disk);

	signal("shapes/crate.poly.desc");
	BOOST_TEST(mesh->changed_on_disk());
	const std::string error = mesh->revert();
	BOOST_REQUIRE_MESSAGE(error.empty(), error);
	BOOST_TEST(!mesh->changed_on_disk());
	BOOST_TEST(!mesh->is_dirty());
}

BOOST_AUTO_TEST_CASE(AMesh_IsRestoredDirty_ItsFileUnchanged)
{
	const edt::mesh::shape_asset_result box = edt::mesh::build_shape_asset(edt::mesh::box_params{}, res::tag{ "res://shapes/crate.geom.desc" });
	BOOST_REQUIRE_MESSAGE(box.files.has_value(), box.error);
	write_file(content / "shapes" / "crate.poly.desc", box.files->poly);
	const std::string on_disk = read_file(content / "shapes" / "crate.poly.desc");
	std::vector<std::byte> payload;
	{
		edt::mesh_document edited(mesh_services);
		edited.assign_id(91);
		edited.set_files(layout());
		edited.open(res::tag::make("shapes/crate.poly.desc"));
		BOOST_REQUIRE(edited.is_open());
		BOOST_REQUIRE(edited.edit([](edt::mesh::poly_mesh& working) {
			working.set_position(working.vertices().begin()->first, glm::vec3{ 5.f, 5.f, 5.f });
			return true;
		}));
		payload = edited.autosave_capture().bytes;
		edited.close();
	}
	BOOST_REQUIRE(!payload.empty());
	const std::string other = other_session();
	put_record(other, "mesh", "shapes/crate.poly.desc", payload);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(mesh != nullptr);
	BOOST_TEST(mesh->is_dirty());
	BOOST_TEST((mesh->autosave_capture().bytes == payload));
	BOOST_TEST(read_file(content / "shapes" / "crate.poly.desc") == on_disk);
	BOOST_TEST((own_payload("mesh", "shapes/crate.poly.desc") == payload));
	BOOST_TEST(!session_exists(other));
}

namespace {
	constexpr const char* k_shader_on_disk = "\xEF\xBB\xBF#version 450 core\r\nvoid main()\r\n{\r\n}\r\n";
	constexpr const char* k_shader_autosaved = "\xEF\xBB\xBF#version 450 core\r\nvoid main()\r\n{\r\n\tgl_Position = vec4(0.0);\r\n}\r\n";
}

BOOST_AUTO_TEST_CASE(AShaderSource_IsRestoredDirty_ItsFileUnchanged_AndKeepsItsBomAndCrlfOnSave)
{
	write_file(content / "shaders" / "a.vert", k_shader_on_disk);
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of(k_shader_autosaved);
	edt::autosave_meta meta = meta_of(other, "shader_source", "shaders/a.vert", payload);
	meta.source_size = std::string_view(k_shader_on_disk).size();
	meta.source_sha256 = cmn::sha256_hex(bytes_of(k_shader_on_disk));
	const std::string file = edt::autosave_file_of(other, "shader_source", res::tag::make("shaders/a.vert"));
	put_raw(other, "shader_source", edt::autosave_leaf_of(file), k_shader_autosaved, edt::autosave_meta_text(meta));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	edt::shader_source_document* shader = shader_open();
	BOOST_REQUIRE(shader != nullptr);
	BOOST_TEST(shader->is_dirty());
	BOOST_TEST(!shader->changed_on_disk());
	BOOST_TEST(shader->text() == "#version 450 core\nvoid main()\n{\n\tgl_Position = vec4(0.0);\n}\n");
	BOOST_TEST(read_file(content / "shaders" / "a.vert") == k_shader_on_disk);
	BOOST_TEST((shader->autosave_capture().bytes == bytes_of(k_shader_autosaved)));
	BOOST_TEST((own_payload("shader_source", "shaders/a.vert") == bytes_of(k_shader_autosaved)));
	BOOST_TEST(!session_exists(other));
	BOOST_REQUIRE(shader->save().saved);
	BOOST_TEST(read_file(content / "shaders" / "a.vert") == k_shader_autosaved);
}

BOOST_AUTO_TEST_CASE(AShaderSource_WhoseFileChangedSinceTheAutosave_IsRestoredAsADiskConflict)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of("void main() { discard; }\n");
	edt::autosave_meta changed = meta_of(other, "shader_source", "shaders/a.frag", payload);
	changed.source_size = 3;
	changed.source_sha256 = std::string(64, '0');
	const std::string file = edt::autosave_file_of(other, "shader_source", res::tag::make("shaders/a.frag"));
	put_raw(other, "shader_source", edt::autosave_leaf_of(file), "void main() { discard; }\n", edt::autosave_meta_text(changed));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	edt::shader_source_document* shader = shader_open();
	BOOST_REQUIRE(shader != nullptr);
	BOOST_TEST(shader->is_dirty());
	BOOST_TEST(shader->changed_on_disk());
	BOOST_TEST(read_file(content / "shaders" / "a.frag") == "void main() {}\n");
	BOOST_TEST(shader->save().saved == false);
	signal("shaders/a.frag");
	BOOST_TEST(shader->changed_on_disk());
	BOOST_TEST(shader->revert().empty());
	BOOST_TEST(!shader->is_dirty());
	BOOST_TEST(shader->text() == "void main() {}\n");
}

BOOST_AUTO_TEST_CASE(AShaderSource_WhoseConflictIsOverwritten_WritesTheRestoredText)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	const std::string other = other_session();
	const std::vector<std::byte> payload = bytes_of("void main() { discard; }\n");
	edt::autosave_meta changed = meta_of(other, "shader_source", "shaders/a.frag", payload);
	changed.source_size = 3;
	changed.source_sha256 = std::string(64, '0');
	const std::string file = edt::autosave_file_of(other, "shader_source", res::tag::make("shaders/a.frag"));
	put_raw(other, "shader_source", edt::autosave_leaf_of(file), "void main() { discard; }\n", edt::autosave_meta_text(changed));
	run();
	answer(edt::autosave_recovery::k_restore);
	edt::shader_source_document* shader = shader_open();
	BOOST_REQUIRE(shader != nullptr);
	BOOST_REQUIRE(shader->changed_on_disk());
	BOOST_REQUIRE(shader->overwrite().saved);
	BOOST_TEST(read_file(content / "shaders" / "a.frag") == "void main() { discard; }\n");
	BOOST_TEST(!shader->changed_on_disk());
}

BOOST_AUTO_TEST_CASE(AShaderSourceAutosave_OfARunBeforeTheFix_WithoutASourceHash_IsRestoredAsADiskConflict)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	const std::string other = other_session();
	put_record(other, "shader_source", "shaders/a.frag", bytes_of("void main() { discard; }\n"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	edt::shader_source_document* shader = shader_open();
	BOOST_REQUIRE(shader != nullptr);
	BOOST_TEST(shader->is_dirty());
	BOOST_TEST(shader->changed_on_disk());
	BOOST_TEST(!session_exists(other));
}

BOOST_AUTO_TEST_CASE(AShaderSource_AlreadyOpenWithUnsavedChanges_IsNotRestoredOver_ItsRecordIsKept)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	auto made = std::make_unique<edt::shader_source_document>(services);
	made->set_files(shader_layout());
	made->open(res::tag::make("shaders/a.frag"));
	BOOST_REQUIRE(made->is_open());
	auto& open = dynamic_cast<edt::shader_source_document&>(documents.adopt(std::move(made)));
	BOOST_REQUIRE(open.set_text("// the person's edit\n"));
	const std::string other = other_session();
	const std::string file = put_record(other, "shader_source", "shaders/a.frag", bytes_of("void main() { discard; }\n"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(messages.size() == 1u);
	BOOST_TEST(messages[0].find("unsaved changes") != std::string::npos);
	BOOST_TEST(open.text() == "// the person's edit\n");
	BOOST_TEST(fs::exists(cache / file));
}

BOOST_AUTO_TEST_CASE(RestoreShaderSource_WhenTheShaderDoesNotOpen_SaysSo)
{
	const edt::shader_restore_result result = edt::restore_shader_source(documents, [](const res::tag&) { return false; },
		res::tag::make("shaders/a.frag"), bytes_of("x"), {});
	BOOST_TEST(result.error == "the shader did not open");
	const edt::shader_restore_result unfound = edt::restore_shader_source(documents, [](const res::tag&) { return true; },
		res::tag::make("shaders/a.frag"), bytes_of("x"), {});
	BOOST_TEST(unfound.error == "the shader did not open");
}

BOOST_AUTO_TEST_CASE(AShaderSourceWithTypingNotHandedOver_IsAutosavedWithTheTypedText_WithoutFlushing)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	edt::shader_source_document document(services);
	document.set_files(shader_layout());
	document.open(res::tag::make("shaders/a.frag"));
	BOOST_REQUIRE(document.is_open());
	int flushes = 0;
	document.set_edit_source([] { return true; }, [&flushes] { ++flushes; }, [] { return std::string("void main() { typed(); }\r\n"); });
	BOOST_TEST((document.autosave_capture().bytes == bytes_of("void main() { typed(); }\n")));
	BOOST_TEST(flushes == 0);
	document.set_edit_source({}, {});
}

BOOST_AUTO_TEST_CASE(AShaderSource_OfALowerLayer_IsNotRestored_ItsRecordIsKept)
{
	lower_layer = dir.path() / "lower";
	write_file(lower_layer / "shaders" / "a.frag", "void main() {}\n");
	rs->unregistrate_resolver(res::tag::default_protocol());
	rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ lower_layer, content },
		res::mount_access::read_write, res::write_policy::allow_all());
	const std::string other = other_session();
	const std::string file = put_record(other, "shader_source", "shaders/a.frag", bytes_of("void main() { discard; }\n"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_REQUIRE(messages.size() == 1u);
	BOOST_TEST(messages[0].find("belongs to a layer below the project") != std::string::npos);
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(session_exists(other));
}

BOOST_AUTO_TEST_CASE(AShaderSourceRecord_OfAnotherKindsSource_OrOfAMissingFile_IsNotRestored)
{
	write_file(content / "a.desc", R"({"__type":"test.recovery_settings"})");
	const std::string other = other_session();
	const std::string wrong = put_record(other, "shader_source", "a.desc", bytes_of("void main() {}\n"));
	const std::string missing = put_record(other, "shader_source", "shaders/gone.frag", bytes_of("void main() {}\n"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("its source is not a shader source file") != std::string::npos);
	BOOST_TEST(asked[0].text.find("source missing: can only be discarded") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(other_restores == 0);
	BOOST_TEST(fs::exists(cache / wrong));
	BOOST_TEST(fs::exists(cache / missing));
}

BOOST_AUTO_TEST_CASE(ADirtyShaderSource_IsWrittenByTheAutosave_AndIsKnownToTheRecovery)
{
	write_file(content / "shaders" / "a.frag", "void main() {}\n");
	auto made = std::make_unique<edt::shader_source_document>(services);
	made->set_files(shader_layout());
	made->open(res::tag::make("shaders/a.frag"));
	BOOST_REQUIRE(made->is_open());
	auto& open = dynamic_cast<edt::shader_source_document&>(documents.adopt(std::move(made)));
	BOOST_REQUIRE(open.set_text("void main() { discard; }\n"));
	now += 1s;
	autosave->tick();
	now += 61s;
	autosave->tick();
	BOOST_TEST((own_payload("shader_source", "shaders/a.frag") == bytes_of("void main() { discard; }\n")));
	BOOST_TEST(edt::is_autosave_kind("shader_source"));
}

BOOST_AUTO_TEST_CASE(ADataDocument_IsRestoredDirty_ItsFileUnchanged)
{
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string on_disk = read_file(content / "settings.desc");
	std::vector<std::byte> payload;
	{
		edt::data_document edited(services, layout());
		BOOST_REQUIRE(edited.open(res::tag::make("settings.desc")).opened);
		BOOST_REQUIRE(edited.edit([](json::value& shown) {
			shown.as_object()["speed"] = 5.0;
			return true;
		}));
		payload = edited.autosave_capture().bytes;
	}
	BOOST_REQUIRE(!payload.empty());
	const std::string other = other_session();
	put_record(other, "data", "settings.desc", payload);
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	edt::data_document* restored = nullptr;
	documents.for_each([&restored](edt::document& open) {
		if (auto* data = dynamic_cast<edt::data_document*>(&open)) restored = data;
	});
	BOOST_REQUIRE(restored != nullptr);
	BOOST_TEST(restored->is_dirty());
	BOOST_TEST((restored->autosave_capture().bytes == payload));
	BOOST_TEST(read_file(content / "settings.desc") == on_disk);
	BOOST_TEST((own_payload("data", "settings.desc") == payload));
	BOOST_TEST(!session_exists(other));
	BOOST_TEST(autosave->written_file(restored->id()) == edt::autosave_file_of(autosave->session(), "data", res::tag::make("settings.desc")));
}

BOOST_AUTO_TEST_CASE(ADataDocument_WhoseFileChangedSinceTheAutosave_IsNotSavedOverIt)
{
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string on_disk = read_file(content / "settings.desc");
	put_record_of_a_changed_source(other_session(), "data", "settings.desc", bytes_of(R"({"__type":"test.recovery_settings","speed":5.0})"));
	run();
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	edt::data_document* restored = data_open();
	BOOST_REQUIRE(restored != nullptr);
	BOOST_REQUIRE(restored->is_dirty());
	BOOST_TEST(!restored->save().saved);
	BOOST_TEST(restored->changed_on_disk());
	BOOST_TEST(restored->is_dirty());
	BOOST_TEST(read_file(content / "settings.desc") == on_disk);

	signal("settings.desc");
	BOOST_TEST(restored->changed_on_disk());
	const edt::save_result overwritten = restored->save_over();
	BOOST_REQUIRE_MESSAGE(overwritten.saved, overwritten.error);
	BOOST_TEST(!restored->changed_on_disk());
	BOOST_TEST(read_file(content / "settings.desc") != on_disk);
}

BOOST_AUTO_TEST_CASE(AnOwnLockTakenByAnotherEditor_MakesItUseAnotherFolder_AndLeavesThatOneAlone)
{
	autosave.reset();
	const std::string first = edt::autosave_session_id();
	std::optional<platform::lock_attempt> theirs;
	autosave = make_autosave();
	autosave->set_lock_for_tests([&theirs](const fs::path& root, const fs::path& relative, platform::lock_open open) {
		if (!theirs) theirs = platform::file_lock::acquire(root, relative, platform::lock_open::create);
		return platform::file_lock::acquire(root, relative, open);
	});
	autosave->tick();
	BOOST_REQUIRE(theirs.has_value());
	BOOST_REQUIRE((theirs->outcome == platform::lock_outcome::acquired));
	BOOST_TEST(autosave->session() != first);
	BOOST_TEST(autosave->session_locked());
	const fs::path taken = cache / edt::autosave_session_folder(first);
	BOOST_TEST(fs::exists(taken / "session.lock"));
	BOOST_TEST(!fs::exists(taken / "session.json"));
	BOOST_TEST(!lock_is_free(first));
	BOOST_TEST(fs::exists(cache / edt::autosave_session_folder(autosave->session()) / "session.json"));
}

// The empty dead session is listed again under its lock before it goes: a record written after the scan keeps it.
BOOST_AUTO_TEST_CASE(AnEmptyDeadSession_ThatGainsARecordAfterTheScan_IsKept)
{
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string first = other_session(true, edt::this_host_name(), true, std::string(31, '0') + "1");
	put_record(first, "data", "settings.desc", bytes_of(R"({"__type":"test.recovery_settings"})"));
	const std::string empty = other_session(true, edt::this_host_name(), true, std::string(32, 'f'));
	edt::autosave_recovery::ports ports = recovery_ports();
	const auto known = ports.is_document_type;
	bool planted = false;
	ports.is_document_type = [&](std::string_view type) {
		if (!planted) {
			planted = true;
			put_record(empty, "data", "late.desc", bytes_of("{}"));
		}
		return known(type);
	};
	run(std::move(ports));
	BOOST_TEST(planted);
	BOOST_TEST(session_exists(empty));
	BOOST_TEST(fs::exists(cache / edt::autosave_file_of(empty, "data", res::tag::make("late.desc"))));
	BOOST_REQUIRE(asked.size() == 1u);
	answer(edt::autosave_recovery::k_later);
}

BOOST_AUTO_TEST_CASE(AnEmptyDeadSession_IsRemoved)
{
	const std::string empty = other_session();
	run();
	BOOST_TEST(asked.empty());
	BOOST_TEST(!session_exists(empty));
}

BOOST_AUTO_TEST_CASE(ManyStartingOrFutureFolders_DoNotPushOutADeadSession)
{
	for (int index = 0; index < 70; ++index) fs::create_directories(cache / edt::autosave_session_folder(edt::autosave_new_session_id()));
	for (int index = 0; index < 3; ++index) {
		const fs::path future = cache / edt::autosave_session_folder(edt::autosave_new_session_id());
		fs::create_directories(future);
		fs::last_write_time(future, fs::file_time_type::clock::now() + 1h);
	}
	const std::string dead = other_session(true, edt::this_host_name(), true, std::string(32, 'f'));
	put_record(dead, "data", "real.desc", bytes_of("{}"));
	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_TEST(scan.starting == 70u);
	BOOST_TEST(scan.unchecked_sessions == 0u);
	bool found = false;
	for (const edt::recovery_session& session : scan.sessions) {
		if (session.id == dead) found = session.records.size() == 1u;
		// A folder dated in the future is no editor starting.
		BOOST_TEST((session.state == edt::recovery_state::dead));
	}
	BOOST_TEST(found);
	BOOST_TEST(scan.sessions.size() == 4u);
}

BOOST_AUTO_TEST_CASE(PrefabMeshAndDataRecords_OfAnotherKindsSource_AreNotRestored)
{
	write_file(content / "a.desc", R"({"__type":"test.recovery_settings"})");
	write_file(content / "m.desc", R"({"__type":"test.recovery_settings"})");
	write_file(content / "p.prefab.desc", k_prefab);
	const std::string other = other_session();
	const std::string prefab_file = put_record(other, "prefab", "a.desc", bytes_of(k_prefab));
	const std::string mesh_file = put_record(other, "mesh", "m.desc", bytes_of("{}"));
	const std::string data_file = put_record(other, "data", "p.prefab.desc", bytes_of(k_prefab));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("its source is not a prefab file") != std::string::npos);
	BOOST_TEST(asked[0].text.find("its source is not a mesh source file") != std::string::npos);
	BOOST_TEST(asked[0].text.find("its source is not a data document file") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(other_restores == 0);
	BOOST_TEST(fs::exists(cache / prefab_file));
	BOOST_TEST(fs::exists(cache / mesh_file));
	BOOST_TEST(fs::exists(cache / data_file));
	BOOST_TEST(session_exists(other));
}

BOOST_AUTO_TEST_CASE(ALevelRecord_WhoseSourceIsAnotherDescType_IsNotRestored)
{
	write_file(content / "materials" / "m.desc", R"({"__type":"test.recovery_settings","speed":2.0})");
	const std::string on_disk = read_file(content / "materials" / "m.desc");
	const std::string other = other_session();
	const std::string file = put_record(other, "scene", "materials/m.desc", bytes_of(level_text("X")));
	const std::string untyped = put_record(other, "scene", "", bytes_of(R"({"__type":"test.recovery_settings"})"));
	run();
	BOOST_REQUIRE(asked.size() == 1u);
	BOOST_TEST(asked[0].text.find("its source is not a level file") != std::string::npos);
	BOOST_TEST(asked[0].text.find("the autosave is not a level") != std::string::npos);
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(scene_restores == 0);
	BOOST_TEST(read_file(content / "materials" / "m.desc") == on_disk);
	BOOST_TEST(fs::exists(cache / file));
	BOOST_TEST(fs::exists(cache / untyped));
}

BOOST_AUTO_TEST_CASE(TheWorkingCopy_EndsWithTheKindsExtension)
{
	BOOST_TEST(edt::recovery_working_name("scene", "untitled") == "untitled.desc");
	BOOST_TEST(edt::recovery_working_name("scene", "levels%2Fa.desc") == "levels%2Fa.desc");
	BOOST_TEST(edt::recovery_working_name("prefab", "x~0123456789abcdef") == "x~0123456789abcdef.prefab.desc");
	BOOST_TEST(edt::recovery_working_name("prefab", "p%2Fa.prefab.desc") == "p%2Fa.prefab.desc");
	BOOST_TEST(edt::recovery_working_name("mesh", "m~0123456789abcdef") == "m~0123456789abcdef.poly.desc");
	BOOST_TEST(edt::recovery_working_name("data", "s~0123456789abcdef") == "s~0123456789abcdef.desc");
}

BOOST_AUTO_TEST_CASE(FilesNoMetaAccountsFor_KeepAnEmptyLookingSession)
{
	const std::string other = other_session();
	write_file(cache / edt::autosave_session_folder(other) / "scene" / ".untitled.0123456789abcdef.tmp", "{");
	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_REQUIRE(scan.sessions.size() == 1u);
	BOOST_TEST(scan.sessions[0].unread == 1u);
	BOOST_TEST(!scan.sessions[0].fully_read());
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(ALinkAtASessionFolderOrAtItsLock_IsNeverFollowed)
{
	const fs::path outside = dir.path() / "outside_session";
	write_file(outside / "session.lock", "");
	write_file(outside / "data" / "x.desc", "{}");
	fs::create_directories(cache / "autosave");
	const std::string linked = edt::autosave_new_session_id();
	fs::create_directory_symlink(outside, cache / edt::autosave_session_folder(linked));

	const std::string other = other_session(false);
	write_file(dir.path() / "outside.lock", "keep");
	fs::create_symlink(dir.path() / "outside.lock", cache / edt::autosave_session_folder(other) / "session.lock");
	put_record(other, "data", "settings.desc", bytes_of("{}"));

	const edt::recovery_scan_result scan = edt::scan_autosave_sessions(scan_options());
	BOOST_REQUIRE(scan.sessions.size() == 1u);
	BOOST_TEST(scan.sessions[0].id == other);
	BOOST_TEST((scan.sessions[0].state == edt::recovery_state::unverifiable));
	BOOST_TEST(read_file(dir.path() / "outside.lock") == "keep");
	BOOST_TEST(fs::exists(outside / "data" / "x.desc"));
}
#endif

BOOST_AUTO_TEST_CASE(TheStringTablesAreAutosaved_RecoveredByTheNextRun_AndTheirRecordGoesWithTheSave)
{
	constexpr std::size_t k_other_form = 3;
	const res::tag manifest{ "res://locale/localization.desc" };
	write_file(content / "locale" / "localization.desc", R"({"__type":"localization_desc","base":"en","languages":[
		{"code":"en","name":"English","tables":["res://locale/ui.en.strings.desc"]},
		{"code":"ru","name":"Russian","tables":["res://locale/ui.ru.strings.desc"]}]})");
	write_file(content / "locale" / "ui.en.strings.desc", R"({"__type":"string_table_desc","language":"en","strings":{"play":"Play"}})");
	write_file(content / "locale" / "ui.ru.strings.desc", R"({"__type":"string_table_desc","language":"ru","strings":{}})");
	write_file(content / "settings.desc", R"({"__type":"test.recovery_settings"})");
	const auto open_strings = [this] {
		auto made = std::make_unique<edt::strings_document>(edt::strings_document::ports{ .resources = *rs, .descs = *descs,
			.layout = [this] { return layout(); } });
		BOOST_REQUIRE(made->reload().empty());
		return static_cast<edt::strings_document*>(&documents.adopt(std::move(made)));
	};

	edt::strings_document* edited = open_strings();
	BOOST_REQUIRE(edited->set("ru", "play", k_other_form, "Mine").empty());
	now += 1s;
	autosave->tick();
	now += 61s;
	autosave->tick();
	BOOST_REQUIRE(!autosave->written_file(edited->id()).empty());
	const std::vector<std::byte> payload = own_payload("strings", "locale/localization.desc");
	std::optional<edt::autosave_meta> meta = own_meta("strings", "locale/localization.desc");
	BOOST_REQUIRE(meta.has_value());
	documents.close(edited->id());
	autosave->tick();

	const std::string crashed = other_session();
	meta->session = crashed;
	const std::string dead = edt::autosave_file_of(crashed, "strings", manifest);
	put_raw(crashed, "strings", edt::autosave_leaf_of(dead), std::string(reinterpret_cast<const char*>(payload.data()), payload.size()),
		edt::autosave_meta_text(as_old_pair(*meta)));
	put_record(crashed, "data", "settings.desc", bytes_of(R"({"__type":"test.recovery_settings","speed":2.0})"));

	edt::strings_document* restored = nullptr;
	edt::autosave_recovery::ports ports = recovery_ports();
	ports.restore_strings = [&](const edt::autosave_recovery::restore_request& request,
		std::function<void(edt::autosave_recovery::restore_outcome)> done) {
		restored = open_strings();
		const auto result = restored->restore(*request.bytes);
		edt::autosave_recovery::restore_outcome outcome{ result.error, restored->id(), restored->generation() };
		outcome.content = std::make_shared<const std::vector<std::byte>>(restored->autosave_capture().bytes);
		done(std::move(outcome));
	};
	run(std::move(ports));
	answer(edt::autosave_recovery::k_restore);
	BOOST_TEST(messages.empty());
	BOOST_REQUIRE(restored != nullptr);
	BOOST_TEST((restored->model().value("ru", "play", k_other_form) == "Mine"));
	BOOST_TEST(!session_exists(crashed));
	const fs::path own_strings = cache / edt::autosave_meta_of(edt::autosave_file_of(autosave->session(), "strings", manifest));
	const fs::path own_data = cache / edt::autosave_meta_of(
		edt::autosave_file_of(autosave->session(), "data", res::tag::make("settings.desc")));
	BOOST_TEST(fs::exists(openable(own_strings)));
	BOOST_TEST(fs::exists(openable(own_data)));

	BOOST_REQUIRE(restored->save().saved);
	autosave->tick();
	BOOST_TEST(!fs::exists(openable(own_strings)));
	BOOST_TEST(fs::exists(openable(own_data)));
}

BOOST_AUTO_TEST_CASE(ARecoveredStringsRecordDoesNotTakeThePlaceOfWhatTheRunHasAlready)
{
	constexpr std::size_t k_other_form = 3;
	const res::tag manifest{ "res://locale/localization.desc" };
	write_file(content / "locale" / "localization.desc", R"({"__type":"localization_desc","base":"en","languages":[
		{"code":"en","name":"English","tables":["res://locale/ui.en.strings.desc"]}]})");
	write_file(content / "locale" / "ui.en.strings.desc",
		R"({"__type":"string_table_desc","language":"en","strings":{"a":"A","b":"B"}})");
	const auto record_of = [](std::string_view key, std::string_view was, std::string_view now_text) {
		return bytes_of(std::format(R"({{"format":1,"tables":[{{"file":"res://locale/ui.en.strings.desc","keys":{{"{}":{{"was":"{}","now":"{}"}}}}}}]}})",
			key, was, now_text));
	};
	auto made = std::make_unique<edt::strings_document>(edt::strings_document::ports{ .resources = *rs, .descs = *descs,
		.layout = [this] { return layout(); } });
	BOOST_REQUIRE(made->reload().empty());
	auto* strings = static_cast<edt::strings_document*>(&documents.adopt(std::move(made)));
	BOOST_REQUIRE(strings->set("en", "a", k_other_form, "mine").empty());
	put_record(other_session(), "strings", "locale/localization.desc", record_of("b", "B", "theirs"));
	put_record(other_session(), "strings", "locale/localization.desc", record_of("a", "older", "lost?"),
		"2026-11-24T11:00:00Z");

	edt::autosave_recovery::ports ports = recovery_ports();
	ports.restore_strings = [&](const edt::autosave_recovery::restore_request& request,
		std::function<void(edt::autosave_recovery::restore_outcome)> done) {
		const auto result = strings->restore(*request.bytes);
		edt::autosave_recovery::restore_outcome outcome{ result.error, strings->id(), strings->generation() };
		if (result.error.empty()) {
			outcome.content = std::make_shared<const std::vector<std::byte>>(result.content);
		}
		done(std::move(outcome));
	};
	run(std::move(ports));
	answer(edt::autosave_recovery::k_restore);

	const std::vector<std::byte> kept = own_payload("strings", "locale/localization.desc");
	const std::string text(reinterpret_cast<const char*>(kept.data()), kept.size());
	for (const char* expected : { "mine", "theirs", "lost?" }) BOOST_CHECK_MESSAGE(text.find(expected) != std::string::npos, expected);
}

BOOST_AUTO_TEST_SUITE_END()
