#include <snk/game_cook/gck_cook.h>
#include "gck_outdated.h"
#include "gck_override_records.h"
#include "gck_source_files.h"
#include <snk/asset_references/arf_references.h>
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/project/prj_project.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_scan.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_shader_bindings.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/resolvers/res_control_block.hpp>
#include <snk/resource/res_pack_writer.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_localization_checks.h>
#include <snk/scene/scn_text_key.h>
#include <boost/json.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <deque>
#include <exception>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
namespace json = boost::json;

// Not in the anonymous namespace: the ASan unit_tests does not link with a catch of a TU-local type (cmake/Sanitizers.cmake).
namespace gck_cook_detail
{
	struct cook_cancelled {};
}

namespace
{
	using gck_cook_detail::cook_cancelled;

	// As the desc loader and the migration scan parse a desc.
	constexpr std::size_t k_max_json_depth = 128;
	constexpr std::string_view k_geometry_type = "geometry_desc";
	// What the model adapter makes of a model file (mdl::model_adapter): a field that takes a prefab takes the model too.
	constexpr std::string_view k_model_type = "prefab_desc";
	constexpr std::array<std::string_view, 4> k_model_extensions{ "glb", "gltf", "obj", "fbx" };
	constexpr std::array<std::string_view, 7> k_shader_extensions{ "vert", "frag", "geom", "comp", "tesc", "tese", "glsl" };

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	std::optional<std::vector<std::byte>> read_file(const fs::path& path)
	{
		std::error_code ec;
		const auto size = fs::file_size(path, ec);
		std::ifstream in(path, std::ios::binary);
		if (ec || !in) return std::nullopt;
		std::vector<std::byte> bytes(static_cast<std::size_t>(size));
		in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		if (static_cast<std::uintmax_t>(in.gcount()) != size) return std::nullopt;
		return bytes;
	}

	std::string_view text_of(std::span<const std::byte> bytes)
	{
		return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
	}

	std::vector<std::byte> bytes_of(std::string_view text)
	{
		const auto bytes = std::as_bytes(std::span{ text });
		return { bytes.begin(), bytes.end() };
	}

	std::string lower_extension(std::string_view path)
	{
		return res::asset_name_key(res::tag{ path }.extension(), true);
	}

	std::string lowered(std::string_view text)
	{
		return res::asset_name_key(text, true);
	}

	// The include the engine fills for each material instead of reading a file, in any folder and letter case (#1461).
	bool is_material_params(std::string_view include_name)
	{
		return lowered(include_name.substr(include_name.find_last_of("/\\") + 1)) == rnd::material_params_include;
	}

	// The names in the `#include "..."` lines of a shader, comments left out.
	std::vector<std::string> shader_includes(const std::string& source)
	{
		std::vector<std::string> names;
		const std::string code = rnd::blank_comments(source);
		std::string_view rest = code;
		while (!rest.empty()) {
			const std::size_t end = rest.find('\n');
			std::string_view line = rest.substr(0, end);
			rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
			const auto skip_blank = [&line] { line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size())); };
			skip_blank();
			if (!line.starts_with('#')) continue;
			line.remove_prefix(1);
			skip_blank();
			if (!line.starts_with("include")) continue;
			const std::size_t open = line.find('"');
			const std::size_t close = open == std::string_view::npos ? open : line.find('"', open + 1);
			if (close != std::string_view::npos) names.emplace_back(line.substr(open + 1, close - open - 1));
		}
		return names;
	}

	// A letter and its mark written apart ("e" and U+0301), as macOS once named files: such a name is not in NFC, and the
	// same text typed in a desc does not match it. Not a full test of NFC, which needs the tables of Unicode: combining
	// marks (U+0300 to U+036F), the kana voice marks (U+3099, U+309A) and the Hangul letters (U+1100 to U+11FF).
	bool is_decomposed(std::string_view path)
	{
		const std::u32string text = fs_paths::path_from_utf8(path).u32string();
		return std::ranges::any_of(text, [](char32_t c) {
			return (c >= 0x300 && c <= 0x36F) || c == 0x3099 || c == 0x309A || (c >= 0x1100 && c <= 0x11FF);
		});
	}

	std::string type_of(const json::value& document)
	{
		const json::object* root = document.if_object();
		const json::value* type = root ? root->if_contains("__type") : nullptr;
		return type && type->is_string() ? std::string{ view_of(type->get_string()) } : std::string{};
	}

	bool lies_in(const fs::path& folder, const fs::path& path)
	{
		if (folder.empty()) return false;
		std::error_code ec;
		const fs::path outer = fs::weakly_canonical(folder, ec);
		const fs::path inner = fs::weakly_canonical(path, ec);
		return res::asset_names_case_insensitive ? fs_paths::is_inside_any_case(outer, inner) : fs_paths::is_inside(outer, inner);
	}

	// The ranges a geometry desc names in its binary file (EPIC-79).
	std::vector<res::binary_range> binary_ranges(const json::value& document, std::string& error)
	{
		std::vector<res::binary_range> ranges;
		const json::object* root = document.if_object();
		for (const std::string_view field : { "vertices", "indices" }) {
			const json::value* value = root ? root->if_contains(field) : nullptr;
			if (!value || !value->is_object()) continue;
			std::optional<res::binary_range> range = res::binary_range_from_json(*value, error);
			if (!range) {
				error = std::format("{}: {}", field, error);
				return {};
			}
			ranges.push_back(std::move(*range));
		}
		return ranges;
	}

	class cook
	{
	public:
		cook(const gck::cook_request& request, const gck::cook_context& context) : m_request(request), m_context(context) {}

		gck::cook_report run()
		{
			const auto started = std::chrono::steady_clock::now();
			m_report.engine = prj::to_string(prj::current_engine_version());
			try {
				cook_all();
				m_report.status = m_report.count(gck::severity::error) == 0 ? gck::cook_status::ok : gck::cook_status::failed;
			} catch (const cook_cancelled&) {
				m_report.status = gck::cook_status::cancelled;
			} catch (const std::exception& e) {
				problem(gck::problem_kind::project, std::format("the cook stopped: {}", e.what()));
				m_report.status = gck::cook_status::failed;
			}
			if (m_report.status != gck::cook_status::ok) {
				m_report.pack_size = 0;
			}
			m_report.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
			return std::move(m_report);
		}

	private:
		// A file of the pack. `source` is empty for the binary file of a desc.
		struct node
		{
			std::vector<std::string> paths;
			std::optional<res::asset_id> id;
			std::string type;
			fs::path file;
			std::optional<std::size_t> source;
			// The node that led here first; none for a root, whose name `reached_by` is.
			std::optional<std::size_t> parent;
			std::string reached_by;
			std::vector<std::size_t> dependencies;
			// What goes into the pack when it is not the file as it is: a desc with its references rewritten.
			std::optional<std::vector<std::byte>> content;
			// Of the bytes that were checked, for a file read again when it is written: it must not have changed meanwhile.
			std::string checked_sha256;
			std::uint64_t packed_size = 0;
			// Reached by an #include, so it is a shader source whatever its extension.
			bool included = false;
			bool includes_followed = false;
		};

		void cook_all()
		{
			report_progress(gck::cook_stage::scan, 0, 0);
			warn_about_unfinished_packs();
			std::optional<prj::project_context> project = open_project();
			if (!project) return;
			const auto stopped = [this] { return m_context.stop.stop_requested(); };
			m_files.emplace(m_request.engine_resources, project->content_roots, stopped);
			m_layers = project->content_roots;
			m_layers.push_back(m_request.engine_resources);
			check_cancelled();
			if (refuse_outdated(*project)) return;

			for (const auto& [index, holder] : m_files->duplicate_ids()) {
				const gck::source_file& file = m_files->files()[index];
				m_report.problems.push_back({ gck::severity::error, gck::problem_kind::duplicate_id, file.path(), {},
					std::format("its ID {} is also the ID of '{}'", res::to_text(*file.id), m_files->files()[holder].path()), {} });
			}
			add_roots(*project);
			walk();
			// After the walk, so a file the game reaches says how.
			for (std::size_t i = 0; i < m_files->files().size(); ++i) {
				if (m_files->files()[i].of_engine) add_source(i, std::nullopt, "engine");
			}
			walk();
			check_localization();
			check_data();
			list_unreached();
			if (m_report.count(gck::severity::error) == 0) write();
			list_files();
		}

		// A cook that was killed while it wrote leaves its file (pack_writer: "<pack>.<id>.new"). Only named, never removed: it
		// may be the file of another cook that is still running.
		void warn_about_unfinished_packs()
		{
			const std::string prefix = fs_paths::utf8_of(m_request.output.filename()) + ".";
			std::error_code ec;
			for (fs::directory_iterator it(m_request.output.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
				const std::string name = fs_paths::utf8_of(it->path().filename());
				if (!name.starts_with(prefix) || !name.ends_with(".new")) continue;
				m_report.problems.push_back({ gck::severity::warning, gck::problem_kind::output, {}, {}, std::format("'{}' is an unfinished pack: "
					"delete it unless another cook is writing it now", fs_paths::utf8_of(it->path())), {} });
			}
		}

		std::optional<prj::project_context> open_project()
		{
			prj::open_result opened = prj::open_project(m_request.project);
			if (!opened.context) {
				problem(gck::problem_kind::project, opened.error);
				return std::nullopt;
			}
			m_report.project = opened.context->data.name;
			m_report.project_engine = prj::to_string(opened.context->data.engine);
			std::error_code ec;
			if (!fs::is_directory(m_request.engine_resources, ec)) {
				problem(gck::problem_kind::project, std::format("the engine resources '{}' are not a folder",
					fs_paths::utf8_of(m_request.engine_resources)));
				return std::nullopt;
			}
			if (opened.context->engine_match != prj::version_match::exact && opened.context->engine_match != prj::version_match::patch_differs) {
				problem(gck::problem_kind::outdated, std::format("the project is of engine {}, this is engine {}, and the game would not open it; "
					"migrate it: {}", m_report.project_engine, m_report.engine, migrate_command()));
				return std::nullopt;
			}
			for (const fs::path& written : { m_request.output, m_request.staging }) {
				if (std::string why = gck::place_problem(written, opened.context->content_roots, m_request.engine_resources); !why.empty()) {
					problem(gck::problem_kind::project, std::move(why));
					return std::nullopt;
				}
			}
			const auto text = read_file(opened.context->manifest_file);
			boost::system::error_code error;
			json::value manifest = text ? json::parse(text_of(*text), error) : json::value{};
			if (error || !manifest.is_object()) {
				problem(gck::problem_kind::project, "project.snkproj cannot be read");
				return std::nullopt;
			}
			m_manifest = std::move(manifest.get_object());
			return std::move(opened.context);
		}

		// The whole project, not only what the walk reaches: a cook of other roots gives the same answer (EPIC-71 6.1).
		bool refuse_outdated(const prj::project_context& project)
		{
			prj::migration::scan_options options;
			options.stop = [this] { return m_context.stop.stop_requested(); };
			std::optional<prj::migration::type_catalog> types;
			if (!run_on_main([&] {
				types = prj::migration::type_catalog::from(m_context.descs);
				if (m_context.resources) options.read_only_layers = prj::migration::read_only_layers(*m_context.resources, project.root);
			})) {
				throw std::runtime_error("the main thread is going away");
			}
			const prj::migration::scan_result scan = prj::migration::scan_project(project.root, *types, options);
			check_cancelled();
			bool outdated = false;
			for (const prj::migration::scanned_file& file : scan.files) {
				if (file.kind != prj::migration::file_class::outdated) continue;
				outdated = true;
				m_report.problems.push_back({ gck::severity::error, gck::problem_kind::outdated, tag_of(project.root, file.path), {},
					std::format("the file is of an older format; migrate the project: {}", migrate_command()), {} });
			}
			return outdated;
		}

		// The res:// tag of a file the scan names by its path inside the project.
		std::string tag_of(const fs::path& root, const std::string& relative) const
		{
			const fs::path file = (root / fs_paths::path_from_utf8(relative)).lexically_normal();
			for (const gck::source_file& source : m_files->files()) {
				if (!source.of_engine && source.file.lexically_normal() == file) return source.path();
			}
			return relative;
		}

		bool run_on_main(const std::function<void()>& fn) const
		{
			if (m_context.on_main) return m_context.on_main(fn);
			fn();
			return true;
		}

		// Before the references are collected, so an asset only a removed record names is not packed.
		void clean_overrides(std::size_t index, const std::string& path, json::value& document)
		{
			if (!gck::has_override_records(document)) return;
			if (!m_context.resources || !m_context.assembler) {
				problem_in(index, gck::problem_kind::override_record, "its override records were not checked for stale ones",
					gck::severity::warning);
				return;
			}
			gck::record_cleanup cleanup;
			if (!run_on_main([&] {
				cleanup = gck::clean_override_records(*m_context.resources, *m_context.assembler, res::tag{ path }, document);
			})) {
				cleanup.error = "its override records were not checked: the main thread is going away";
			}
			if (!cleanup.error.empty()) problem_in(index, gck::problem_kind::override_record, cleanup.error);
			m_report.removed_overrides.insert(m_report.removed_overrides.end(), cleanup.removed.begin(), cleanup.removed.end());
			for (const gck::record_note& kept : cleanup.kept) {
				problem_in(index, gck::problem_kind::override_record, std::format("a stale override record is in the pack as it is, "
					"decide what becomes of it in the editor: {}", kept.what), gck::severity::warning, kept.json_pointer);
			}
			for (const gck::record_note& unchecked : cleanup.unchecked) {
				problem_in(index, gck::problem_kind::override_record, std::format("override records not checked for stale ones, "
					"they are in the pack as they are: {}", unchecked.what), gck::severity::warning, unchecked.json_pointer);
			}
		}

		void add_roots(const prj::project_context& project)
		{
			add_manifest_root("start_scene", project.data.start_scene);
			add_manifest_root("input_actions", project.data.input_actions);
			add_manifest_root("default_pipeline", project.default_pipeline);
			// The manifest names its tables and fonts, so the walk takes them: no package_asset for them (EPIC-76 3.8).
			if (const auto manifest = localization_manifest()) add_source(*manifest, std::nullopt, "localization");
			// The engine's code and the files of the engine name these as res://, which the project's file answers.
			for (std::size_t i = 0; i < m_files->files().size(); ++i) {
				if (m_files->overrides_engine(i)) add_source(i, std::nullopt, "override of the engine's file");
			}
			for (const gck::declared_asset& declared : m_request.declared) {
				add_declared(declared.tag, std::format("module {}", declared.module));
			}
			const json::value* package = m_manifest.if_contains("package");
			if (!package) return;
			const json::object* fields = package->if_object();
			const json::value* include = fields ? fields->if_contains("include") : nullptr;
			if (!fields || (include && !include->is_array())) {
				problem(gck::problem_kind::project, "project.snkproj: \"package\" is an object and its \"include\" a list of res:// tags");
				return;
			}
			if (!include) return;
			for (const json::value& tag : include->get_array()) {
				if (!tag.is_string()) {
					problem(gck::problem_kind::project, "project.snkproj: \"package.include\" holds res:// tags only");
					continue;
				}
				add_declared(std::string{ view_of(tag.get_string()) }, "package.include");
			}
		}

		std::optional<std::size_t> localization_manifest() const
		{
			return m_files->find(res::pack_path_of(res::tag{ loc::k_manifest }));
		}

		std::optional<json::object> read_object(std::size_t source) const
		{
			const auto bytes = read_file(m_files->files()[source].file);
			if (!bytes) return std::nullopt;
			boost::system::error_code error;
			json::value document = json::parse(text_of(*bytes), error);
			if (error || !document.is_object()) return std::nullopt;
			return std::move(document.get_object());
		}

		// A tag as a file writes it: a path, or {guid, path}.
		std::optional<std::size_t> source_of(const json::value& reference) const
		{
			if (reference.is_string()) return m_files->find(res::pack_path_of(res::tag{ view_of(reference.get_string()) }));
			const json::object* object = reference.if_object();
			if (!object) return std::nullopt;
			if (const json::value* guid = object->if_contains("guid"); guid && guid->is_string()) {
				if (const auto id = res::asset_id_from_text(view_of(guid->get_string()))) {
					if (const auto found = m_files->find(*id)) return found;
				}
			}
			const json::value* path = object->if_contains("path");
			if (!path || !path->is_string()) return std::nullopt;
			return m_files->find(res::pack_path_of(res::tag{ view_of(path->get_string()) }));
		}

		// The strings of a table as the game reads them: those of its __parent chain under its own.
		json::object strings_of_table(std::size_t source) const
		{
			json::object strings;
			std::optional<std::size_t> next = source;
			for (int depth = 0; next && depth < 16; ++depth) {
				const std::optional<json::object> table = read_object(*next);
				if (!table) break;
				if (const json::value* own = table->if_contains("strings"); own && own->is_object()) {
					for (const auto& member : own->get_object()) strings.emplace(member.key(), member.value());
				}
				const json::value* parent = table->if_contains("__parent");
				next = parent ? source_of(*parent) : std::nullopt;
			}
			return strings;
		}

		// Warnings only: a game with an untranslated string runs. A table that is no JSON is an error of the walk already.
		void check_localization()
		{
			const std::optional<std::size_t> manifest_source = localization_manifest();
			if (!manifest_source) return;
			const std::optional<json::object> manifest = read_object(*manifest_source);
			if (!manifest) return;
			const json::value* base = manifest->if_contains("base");
			const json::value* languages = manifest->if_contains("languages");
			if (!base || !base->is_string() || !languages || !languages->is_array()) return;

			std::deque<loc::string_table_entries> strings;
			std::vector<loc::checked_table> tables;
			for (const json::value& entry : languages->get_array()) {
				const json::object* language = entry.if_object();
				const json::value* code = language ? language->if_contains("code") : nullptr;
				const json::value* listed = language ? language->if_contains("tables") : nullptr;
				if (!code || !code->is_string() || !listed || !listed->is_array()) continue;
				for (const json::value& reference : listed->get_array()) {
					const std::optional<std::size_t> source = source_of(reference);
					if (!source || !read_object(*source)) continue;
					loc::string_table_entries& table = strings.emplace_back();
					desc::json_codec<loc::string_table_entries>::from_json(table, strings_of_table(*source));
					tables.push_back({ std::string{ view_of(code->get_string()) }, m_files->files()[*source].path(), &table });
				}
			}
			report_findings(loc::check_tables(view_of(base->get_string()), tables));
			report_findings(loc::check_keys(keys_of_the_levels(), tables));
		}

		// Whether a text_key can come out of each packed desc: it names one itself, or a file it takes does. Only those are
		// loaded, so a level of meshes does not load them for this.
		std::vector<bool> nodes_with_keys() const
		{
			std::vector<bool> with(m_nodes.size(), false);
			for (std::size_t i = 0; i < m_nodes.size(); ++i) {
				with[i] = m_nodes[i].content && text_of(*m_nodes[i].content).find(scn::text_key_desc::__type) != std::string_view::npos;
			}
			for (bool grown = true; grown;) {
				grown = false;
				for (std::size_t i = 0; i < m_nodes.size(); ++i) {
					if (with[i] || std::ranges::none_of(m_nodes[i].dependencies, [&with](std::size_t on) { return with[on]; })) continue;
					with[i] = grown = true;
				}
			}
			return with;
		}

		// The keys the packed levels spawn, and those of the prefabs no packed one instantiates (code spawns them). A file a
		// turn of the main thread.
		std::vector<loc::named_key> keys_of_the_levels()
		{
			std::vector<loc::named_key> out;
			const std::vector<bool> with_keys = nodes_with_keys();
			if (std::ranges::find(with_keys, true) == with_keys.end()) return out;
			if (!m_context.resources || !m_context.assembler) {
				m_report.problems.push_back({ gck::severity::warning, gck::problem_kind::localization, {}, {},
					"the keys of the text_keys were not checked: the cook has no loaded types", {} });
				return out;
			}
			std::set<std::string> worlds_of_their_own;
			for (const node& packed : m_nodes) {
				if (packed.source && packed.type == scn::world_desc::__type) worlds_of_their_own.insert(packed.paths.front());
			}
			std::vector<res::tag> instantiated;
			for (std::size_t i = 0; i < m_nodes.size(); ++i) {
				check_cancelled();
				const node& packed = m_nodes[i];
				if (!packed.source || !with_keys[i]) continue;
				const res::tag file{ packed.paths.front() };
				std::vector<std::string> keys;
				const bool ran = run_on_main([&] {
					const auto collect = [&](const auto& desc) {
						loc::collect_text_keys(*m_context.assembler, desc->get_root(), file, keys, instantiated);
					};
					if (packed.type == scn::level_desc::__type) {
						if (const auto level = m_context.resources->require_sync<scn::level_desc>(file).get_sync()) {
							for (const auto& world : level->get_worlds()) {
								// A world in a file of its own gives its rows there.
								if (worlds_of_their_own.contains(world.get_tag().string())) continue;
								if (const auto desc = world.get_sync()) collect(desc);
							}
						}
					} else if (packed.type == scn::world_desc::__type) {
						if (const auto world = m_context.resources->require_sync<scn::world_desc>(file).get_sync()) collect(world);
					} else if (packed.type == scn::prefab_desc::__type) {
						if (const auto prefab = m_context.resources->require_sync<scn::prefab_desc>(file).get_sync()) collect(prefab);
					}
				});
				if (!ran) throw std::runtime_error("the main thread is going away");
				for (std::string& key : keys) out.push_back({ packed.paths.front(), std::move(key) });
			}
			std::erase_if(out, [&instantiated](const loc::named_key& named) {
				return std::ranges::any_of(instantiated, [&named](const res::tag& tag) { return tag.string() == named.file; });
			});
			return out;
		}

		// The data documents of the game, as the editor's Problems check them: what their load said and what the module's check
		// finds. In the order of the paths.
		void check_data()
		{
			std::vector<std::string> types;
			if (!run_on_main([&] { types = m_context.descs.checked_document_types(); })) {
				throw std::runtime_error("the main thread is going away");
			}
			std::map<std::string, std::size_t> documents;
			for (std::size_t i = 0; i < m_nodes.size(); ++i) {
				const node& packed = m_nodes[i];
				if (packed.source && !m_files->files()[*packed.source].of_engine && std::ranges::binary_search(types, packed.type)) {
					documents.emplace(packed.paths.front(), i);
				}
			}
			if (documents.empty()) return;
			if (!m_context.resources) {
				m_report.problems.push_back({ gck::severity::warning, gck::problem_kind::data, {}, {},
					"the data of the game was not checked: the cook has no loaded types", {} });
				return;
			}
			evict_with_references(documents);
			for (const auto& [path, index] : documents) {
				check_cancelled();
				res::res_handle<desc::desc_base> handle;
				std::vector<res::diagnostic> found;
				if (!run_on_main([&] {
					handle = m_context.resources->require_sync<desc::desc_base>(res::tag{ path });
					handle.wait();
					if (!handle.has_error()) load_references(handle.get_control_block());
					res::diagnostics_collector collector;
					handle.collect_into(collector);
					found = collector.items();
				})) {
					throw std::runtime_error("the main thread is going away");
				}
				// What another file says of itself is that file's row.
				std::erase_if(found, [&path](const res::diagnostic& item) { return !item.resource.empty() && !same_tag(item.resource, path); });
				if (handle.has_error() && found.empty()) {
					found.push_back({ res::diagnostic_severity::error, std::string{ res::diagnostic_kind::load }, {}, {}, handle.error_text() });
				}
				// Off the main thread: a slow check keeps the editor's window alive.
				if (!handle.has_error()) std::ranges::move(m_context.descs.validate(*handle.get()), std::back_inserter(found));
				for (res::diagnostic& item : found) {
					problem_in(index, gck::problem_kind::data, std::move(item.reason),
						item.severity == res::diagnostic_severity::error ? gck::severity::error : gck::severity::warning, std::move(item.json_path));
				}
			}
		}

		// A cached document holds what it referred to when it was loaded: the checks judge the files as they are now.
		void evict_with_references(const std::map<std::string, std::size_t>& documents) const
		{
			std::vector<std::size_t> pending;
			for (const auto& [path, index] : documents) pending.push_back(index);
			std::set<std::size_t> seen(pending.begin(), pending.end());
			std::vector<res::tag> files;
			while (!pending.empty()) {
				const node& packed = m_nodes[pending.back()];
				pending.pop_back();
				if (packed.paths.front().ends_with(".desc")) files.emplace_back(packed.paths.front());
				for (const std::size_t on : packed.dependencies) {
					if (seen.insert(on).second) pending.push_back(on);
				}
			}
			if (!run_on_main([&] {
				for (const res::tag& file : files) m_context.resources->evict_cached(file);
			})) {
				throw std::runtime_error("the main thread is going away");
			}
		}

		static bool same_tag(std::string_view a, std::string_view b)
		{
			const auto lower = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
			return std::ranges::equal(a, b, {}, lower, lower);
		}

		// Loads what the document's fields refer to, at any depth, so a check finds its handles ready.
		void load_references(const std::shared_ptr<core::res::res_control_block_base>& document) const
		{
			std::set<const void*> seen{ document.get() };
			std::vector<std::shared_ptr<core::res::res_control_block_base>> pending{ document };
			while (!pending.empty()) {
				const auto block = std::move(pending.back());
				pending.pop_back();
				for (const res::child_link& link : block->diagnostics.read().children) {
					const auto child = link.block.lock();
					if (!child || !seen.insert(child.get()).second) continue;
					const std::string file = child->diagnostics.read().resource;
					if (file.ends_with(".desc") || file.starts_with("memory://")) {
						m_context.resources->require_sync<desc::desc_base>(res::tag{ file }).wait();
					}
					pending.push_back(child);
				}
			}
		}

		void report_findings(std::vector<loc::finding> found)
		{
			for (loc::finding& each : found) {
				std::string message = loc::describe(each);
				m_report.problems.push_back({ gck::severity::warning, gck::problem_kind::localization, std::move(each.file), {},
					std::move(message), {}, std::move(each.keys) });
			}
		}

		void add_manifest_root(std::string_view field, const std::string& tag)
		{
			if (tag.empty()) return;
			if (const auto found = find_path(tag, [&](gck::problem_kind kind, std::string why) {
				problem(kind, std::format("project.snkproj: {}: {}", field, why));
			})) {
				add_source(*found, std::nullopt, std::string{ field });
			}
		}

		void add_declared(const std::string& tag, const std::string& by)
		{
			if (tag.ends_with('/')) {
				const std::vector<std::size_t> found = m_files->below(tag);
				if (found.empty()) problem(gck::problem_kind::declared_asset, std::format("{}: no file of the project lies below '{}'", by, tag));
				for (const std::size_t index : found) add_source(index, std::nullopt, by);
				return;
			}
			if (const auto found = find_path(tag, [&](gck::problem_kind kind, const std::string& why) {
				problem(kind == gck::problem_kind::missing_reference ? gck::problem_kind::declared_asset : kind, std::format("{}: {}", by, why));
			})) {
				add_source(*found, std::nullopt, by);
			}
		}

		template<class Complain>
		std::optional<std::size_t> find_path(const std::string& path, Complain&& complain) const
		{
			const std::string folded = res::pack_path_of(res::tag{ path });
			if (folded.empty()) {
				complain(gck::problem_kind::missing_reference, std::format("'{}' names no file, or one outside its root", path));
				return std::nullopt;
			}
			if (const auto found = m_files->find(folded)) return found;
			if (const std::string other = m_files->other_case(folded); !other.empty()) {
				complain(gck::problem_kind::wrong_case, std::format("'{}' is '{}' on the disk: a pack tells letter case apart", path, other));
			} else {
				complain(gck::problem_kind::missing_reference, std::format("no file at '{}'", path));
			}
			return std::nullopt;
		}

		// The node of a source file, made on the first call.
		std::size_t add_source(std::size_t source, std::optional<std::size_t> parent, std::string reached_by)
		{
			if (const auto known = m_node_of.find(source); known != m_node_of.end()) return known->second;
			const gck::source_file& file = m_files->files()[source];
			node added;
			added.paths = file.paths;
			added.id = file.id;
			added.type = lower_extension(file.path());
			added.file = file.file;
			added.source = source;
			added.parent = parent;
			added.reached_by = std::move(reached_by);
			const std::size_t index = add_node(std::move(added));
			m_node_of.emplace(source, index);
			check_identity(index, file);
			check_name(index, file);
			return index;
		}

		std::size_t add_node(node added)
		{
			m_nodes.push_back(std::move(added));
			m_queue.push_back(m_nodes.size() - 1);
			return m_nodes.size() - 1;
		}

		void check_identity(std::size_t index, const gck::source_file& file)
		{
			if (file.editor_only) {
				problem_in(index, gck::problem_kind::editor_only, "the file is for the editor only (\"editor_only\" in its .resource) and may not go into a game");
			}
			if (!file.id_problem.empty()) {
				problem_in(index, gck::problem_kind::missing_id, file.id_problem);
			} else if (!file.id && !file.of_engine) {
				problem_in(index, gck::problem_kind::missing_id, "the file has no ID (.resource): open the project in the editor, or run --migrate");
			}
		}

		void check_name(std::size_t index, const gck::source_file& file)
		{
			if (is_decomposed(file.path())) {
				problem_in(index, gck::problem_kind::bad_name, "the name of the file has a letter and its accent as two characters (not NFC): "
					"rename the file and type the name again");
			}
			for (const std::string& path : file.paths) {
				const auto [holder, first] = m_folded_paths.emplace(res::asset_name_key(path, true), path);
				if (!first && holder->second != path) {
					problem_in(index, gck::problem_kind::bad_name, std::format("'{}' and '{}' differ in letter case only: they are one file on Windows",
						path, holder->second));
				}
			}
		}

		void walk()
		{
			while (!m_queue.empty()) {
				check_cancelled();
				const std::size_t index = m_queue.front();
				m_queue.pop_front();
				visit(index);
				report_progress(gck::cook_stage::walk, m_nodes.size() - m_queue.size(), m_nodes.size());
			}
		}

		void visit(std::size_t index)
		{
			// Adding a node moves the others: nothing here holds a reference into m_nodes over that.
			if (!m_nodes[index].source) return;
			const std::string path = m_nodes[index].paths.front();
			const std::string extension = m_nodes[index].type;
			if (m_nodes[index].included || std::ranges::find(k_shader_extensions, extension) != k_shader_extensions.end()) {
				visit_shader(index);
			} else if (extension == "desc") {
				visit_desc(index, path);
			} else if (extension == "glb") {
				problem_in(index, gck::problem_kind::raw_model, "a raw model goes into the pack as it is and is converted at every start; import it "
					"(Import Model) to load faster", gck::severity::warning);
			} else if (extension == "gltf" || extension == "obj" || extension == "fbx") {
				problem_in(index, gck::problem_kind::raw_model, "a raw model may need files beside it that a cook cannot see: import it (Import Model)");
			}
		}

		void visit_desc(std::size_t index, const std::string& path)
		{
			const auto bytes = read_file(m_nodes[index].file);
			if (!bytes) {
				problem_in(index, gck::problem_kind::invalid_file, "the file cannot be read");
				return;
			}
			const std::string_view text = text_of(*bytes);
			if (!check_class(index, prj::migration::classify_desc(path, text, m_context.descs))) return;
			json::parse_options options;
			options.max_depth = k_max_json_depth;
			boost::system::error_code error;
			json::value document = json::parse(text, error, {}, options);
			if (error) {
				problem_in(index, gck::problem_kind::invalid_file, std::format("not JSON: {}", error.message()));
				return;
			}
			const std::string type = type_of(document);
			if (!type.empty()) m_nodes[index].type = type;

			clean_overrides(index, path, document);
			if (type == "shader_desc") withdraw_culling_of_a_put_over_stage(document);

			for (const arf::raw_reference& reference : arf::collect_raw_references(document)) follow(index, reference);
			for (const arf::raw_reference& other : arf::collect_other_strings(document)) check_other(index, other);
			add_binary(index, path, type, document);

			desc::reference_ids ids;
			ids.id_of = [this](const res::tag& tag) {
				const auto found = m_files->find(tag.view());
				return found ? m_files->files()[*found].id : std::nullopt;
			};
			ids.path_of = [this](const res::asset_id& id) {
				const auto found = m_files->find(id);
				return found ? std::optional{ res::tag{ m_files->files()[*found].path() } } : std::nullopt;
			};
			m_context.descs.write_references_with(document, ids);
			m_nodes[index].content = bytes_of(json::serialize(document));
		}

		// The renderer drops "culling" for a res:// stage file put over another layer's (rnd_material_instance_cache.cpp).
		// A game reads a pack, which has no layers to tell that by: the packed desc has to say it.
		void withdraw_culling_of_a_put_over_stage(json::value& document) const
		{
			json::object* desc = document.if_object();
			if (desc && (is_stage_put_over(stage_of(*desc, "vertex")) || is_stage_put_over(stage_of(*desc, "geometry")))) {
				(*desc)["culling"] = "none";
			}
		}

		// The path of a reference: of the file its ID names, wherever that moved, else the one written.
		std::string referenced_path(const json::value& reference) const
		{
			if (reference.is_string()) return std::string{ view_of(reference.get_string()) };
			const json::object* object = reference.if_object();
			if (!object) return {};
			if (const json::value* guid = object->if_contains("guid"); guid && guid->is_string()) {
				const std::optional<res::asset_id> id = res::asset_id_from_text(view_of(guid->get_string()));
				if (const auto found = id ? m_files->find(*id) : std::nullopt) return m_files->files()[*found].paths.back();
			}
			const json::value* path = object->if_contains("path");
			return path && path->is_string() ? std::string{ view_of(path->get_string()) } : std::string{};
		}

		// The stage file a shader desc is built with: its own, or else the one its __parent chain gives it.
		std::string stage_of(const json::object& desc, std::string_view stage) const
		{
			constexpr int k_max_parents = 16;
			json::object current = desc;
			for (int depth = 0; depth < k_max_parents; ++depth) {
				if (const json::value* own = current.if_contains(stage)) return referenced_path(*own);
				const json::value* parent = current.if_contains("__parent");
				if (!parent) break;
				const auto found = m_files->find(res::pack_path_of(res::tag{ referenced_path(*parent) }));
				const auto bytes = found ? read_file(m_files->files()[*found].file) : std::nullopt;
				boost::system::error_code error;
				json::value document = bytes ? json::parse(text_of(*bytes), error) : json::value{};
				if (error || !document.is_object()) break;
				current = std::move(document.get_object());
			}
			return {};
		}

		// The stage file itself, or one it includes.
		bool is_stage_put_over(const std::string& stage) const
		{
			std::vector<std::string> paths{ stage };
			for (std::size_t at = 0; at < paths.size(); ++at) {
				const std::string path = paths[at];
				if (is_put_over(path)) return true;
				const auto found = m_files->find(res::pack_path_of(res::tag{ path }));
				const auto bytes = found ? read_file(m_files->files()[*found].file) : std::nullopt;
				if (!bytes) continue;
				for (const std::string& name : shader_includes(std::string{ text_of(*bytes) })) {
					if (is_material_params(name)) continue;
					std::string included = (res::tag{ path } + res::tag::make(name)).string();
					if (std::ranges::find(paths, included) == paths.end()) paths.push_back(std::move(included));
				}
			}
			return false;
		}

		bool is_put_over(const std::string& file) const
		{
			const res::tag tag{ file };
			if (!tag.is_valid() || tag.protocol() != res::tag::default_protocol()) return false;
			const fs::path relative = fs_paths::path_from_utf8(tag.relative());
			const auto holds = [&](const fs::path& layer) {
				std::error_code error;
				return fs::exists(layer / relative, error);
			};
			return std::ranges::count_if(m_layers, holds) > 1;
		}

		bool check_class(std::size_t index, const prj::migration::scanned_file& scanned)
		{
			using prj::migration::file_class;
			switch (scanned.kind) {
			case file_class::current:
			case file_class::missing_resource:
				return true;
			case file_class::outdated:
				problem_in(index, gck::problem_kind::outdated, std::format("the file is of an older format; migrate the project: {}",
					migrate_command()));
				return false;
			case file_class::unknown_type: {
				std::string types;
				for (const std::string& type : scanned.unknown_types) types += (types.empty() ? "'" : ", '") + type + "'";
				problem_in(index, gck::problem_kind::invalid_file, std::format("nothing registers the type {}: is its game module loaded?", types));
				return false;
			}
			case file_class::newer:
			case file_class::invalid:
				problem_in(index, gck::problem_kind::invalid_file, scanned.reason);
				return false;
			}
			return false;
		}

		void follow(std::size_t index, const arf::raw_reference& reference)
		{
			const auto kind = arf::classify_reference(reference, &m_context.descs);
			if (!kind) return;
			std::optional<std::size_t> target;
			if (reference.guid) target = m_files->find(*reference.guid);
			// Another scheme beside a dead ID: check_other names it.
			if (!target && !reference.path.empty() && !names_game_file(reference.path)) return;
			if (!target && reference.path.empty()) {
				problem_in(index, gck::problem_kind::missing_reference, std::format("no file has the ID {}", res::to_text(*reference.guid)),
					gck::severity::error, reference.json_pointer);
				return;
			}
			if (!target) {
				target = find_path(reference.path, [&](gck::problem_kind problem, std::string why) {
					problem_in(index, problem, std::move(why), gck::severity::error, reference.json_pointer);
				});
			}
			if (!target) return;
			if (reference.guid && !m_files->find(*reference.guid)) {
				problem_in(index, gck::problem_kind::missing_reference, std::format("no file has the ID {}: '{}' is taken by its path",
					res::to_text(*reference.guid), reference.path), gck::severity::warning, reference.json_pointer);
			}
			check_type(index, reference, m_files->files()[*target]);
			depend(index, add_source(*target, index, m_nodes[index].paths.front()));
		}

		void check_type(std::size_t index, const arf::raw_reference& reference, const gck::source_file& target)
		{
			const std::string expected = arf::expected_type(reference, m_context.descs);
			if (expected.empty()) return;
			const std::string extension = lower_extension(target.path());
			std::string found;
			if (extension == "desc") {
				found = root_type(target);
			} else if (std::ranges::find(k_model_extensions, extension) != k_model_extensions.end()) {
				found = k_model_type;
			}
			if (found != expected) {
				problem_in(index, gck::problem_kind::wrong_type, std::format("'{}' is {}, the field takes a {}", target.path(),
					found.empty() ? "no desc with a type" : "a " + found, expected), gck::severity::error, reference.json_pointer);
			}
		}

		// The "__type" of a desc file; empty when it has none or cannot be read, which its own visit reports.
		std::string root_type(const gck::source_file& file)
		{
			const auto [known, added] = m_type_of.try_emplace(file.path());
			if (added) {
				if (const auto bytes = read_file(file.file)) {
					json::parse_options options;
					options.max_depth = k_max_json_depth;
					boost::system::error_code error;
					const json::value document = json::parse(text_of(*bytes), error, {}, options);
					if (!error) known->second = type_of(document);
				}
			}
			return known->second;
		}

		static bool names_game_file(std::string_view path)
		{
			return path.starts_with("res://") || path.starts_with("engine://");
		}

		// A text that names no file of the game: an error where the schema takes a reference. Elsewhere it may be the game's own
		// data ("user://slot1"), but one that names the editor's or the project's own files never works in a game.
		void check_other(std::size_t index, const arf::raw_reference& text)
		{
			const res::tag named{ text.path };
			std::string why;
			if (arf::takes_reference(text, m_context.descs)) {
				why = named.protocol().empty() ? res::no_protocol_reason(named) : res::reference_problem(named);
			} else if (named.protocol() == "edt" || named.protocol() == res::tag::cache || named.protocol() == res::tag::code) {
				why = std::format("'{}' is not there in a game", text.path);
			}
			if (!why.empty()) problem_in(index, gck::problem_kind::forbidden_scheme, std::move(why), gck::severity::error, text.json_pointer);
		}

		std::string migrate_command() const
		{
			return std::format("editor --headless --project \"{}\" --trust-project --migrate", fs_paths::utf8_of(m_request.project));
		}

		// The binary file of a desc (EPIC-79) lies beside it under a name nothing refers to.
		void add_binary(std::size_t index, const std::string& path, const std::string& type, const json::value& document)
		{
			const auto binary = res::desc_binary::binary_tag(res::tag{ path });
			if (!binary) return;
			std::string error;
			const std::vector<res::binary_range> ranges = type == k_geometry_type ? binary_ranges(document, error) : std::vector<res::binary_range>{};
			if (!error.empty()) {
				problem_in(index, gck::problem_kind::invalid_file, error);
				return;
			}
			fs::path file = m_nodes[index].file.parent_path() / fs_paths::path_from_utf8(binary->name());
			std::error_code ec;
			if (!fs::is_regular_file(file, ec)) {
				if (!ranges.empty()) {
					problem_in(index, gck::problem_kind::missing_reference, std::format("its data file '{}' is missing", binary->view()));
				}
				return;
			}
			node added;
			// The game does not check these hashes again (mount_pack), so they are checked here.
			if (auto bytes = read_file(file)) {
				added.checked_sha256 = cmn::sha256_hex(*bytes);
				if (!ranges.empty()) {
					const res::desc_binary_data parsed = res::desc_binary::parse(binary->view(), std::move(*bytes), ranges, true);
					if (!parsed) problem_in(index, gck::problem_kind::invalid_file, parsed.message);
				}
			}
			for (const std::string& owner : m_nodes[index].paths) {
				if (const auto name = res::desc_binary::binary_tag(res::tag{ owner })) added.paths.emplace_back(name->view());
			}
			added.type = "bin";
			added.file = std::move(file);
			added.parent = index;
			added.reached_by = path;
			depend(index, add_node(std::move(added)));
		}

		void visit_shader(std::size_t index)
		{
			if (std::exchange(m_nodes[index].includes_followed, true)) return;
			const auto bytes = read_file(m_nodes[index].file);
			if (!bytes) {
				problem_in(index, gck::problem_kind::invalid_file, "the file cannot be read");
				return;
			}
			m_nodes[index].checked_sha256 = cmn::sha256_hex(*bytes);
			// The game expands it from the path it was asked by, and the project may stand in for the include at one of them.
			const std::vector<std::string> paths = m_nodes[index].paths;
			for (const std::string& name : shader_includes(std::string{ text_of(*bytes) })) {
				if (is_material_params(name)) continue;
				for (const std::string& path : paths) {
					const res::tag included = res::tag{ path } + res::tag::make(name);
					const auto found = find_path(included.string(), [&](gck::problem_kind kind, const std::string& why) {
						problem_in(index, kind, std::format("#include \"{}\": {}", name, why));
					});
					if (!found) break;
					const std::size_t target = add_source(*found, index, path);
					if (!std::exchange(m_nodes[target].included, true)) m_queue.push_back(target);
					depend(index, target);
				}
			}
		}

		void depend(std::size_t index, std::size_t on)
		{
			std::vector<std::size_t>& dependencies = m_nodes[index].dependencies;
			if (on != index && std::ranges::find(dependencies, on) == dependencies.end()) dependencies.push_back(on);
		}

		void list_unreached()
		{
			for (std::size_t i = 0; i < m_files->files().size(); ++i) {
				const gck::source_file& file = m_files->files()[i];
				if (!file.of_engine && !m_node_of.contains(i)) m_report.unreached.push_back(file.path());
			}
		}

		// The nodes in the order of the pack: by path.
		std::vector<std::size_t> sorted_nodes() const
		{
			std::vector<std::size_t> order(m_nodes.size());
			for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
			std::ranges::sort(order, {}, [this](std::size_t i) -> const std::string& { return m_nodes[i].paths.front(); });
			return order;
		}

		void list_files()
		{
			for (const std::size_t i : sorted_nodes()) {
				const node& listed = m_nodes[i];
				m_report.files.push_back({ listed.paths.front(), listed.type, listed.packed_size, listed.reached_by });
			}
		}

		void write()
		{
			std::error_code ec;
			fs::create_directories(m_request.output.parent_path(), ec);
			const std::vector<std::size_t> order = sorted_nodes();
			std::vector<std::uint32_t> position(m_nodes.size());
			for (std::size_t i = 0; i < order.size(); ++i) position[order[i]] = static_cast<std::uint32_t>(i);

			res::pack_writer writer(m_request.output);
			for (std::size_t i = 0; i < order.size(); ++i) {
				check_cancelled();
				node& written = m_nodes[order[i]];
				res::pack_entry entry;
				entry.id = written.id;
				entry.paths = written.paths;
				entry.type = written.type;
				for (const std::size_t on : written.dependencies) entry.dependencies.push_back(position[on]);
				std::ranges::sort(entry.dependencies);
				const auto bytes = written.content ? written.content : read_file(written.file);
				if (!bytes) {
					problem_in(order[i], gck::problem_kind::invalid_file, "the file cannot be read");
					return;
				}
				if (!written.checked_sha256.empty() && cmn::sha256_hex(*bytes) != written.checked_sha256) {
					problem_in(order[i], gck::problem_kind::invalid_file, "the file changed while the cook ran: cook again");
					return;
				}
				written.packed_size = bytes->size();
				if (const std::string error = writer.add(std::move(entry), *bytes); !error.empty()) {
					problem(gck::problem_kind::output, error);
					return;
				}
				report_progress(gck::cook_stage::write, i + 1, order.size());
			}
			if (const std::string error = writer.finish(m_report.engine, game_manifest()); !error.empty()) {
				problem(gck::problem_kind::output, error);
				return;
			}
			m_report.pack_size = fs::file_size(m_request.output, ec);
		}

		// project.snkproj as the game reads it: without the editor's modules and what only the cook reads.
		std::string game_manifest() const
		{
			json::object manifest = m_manifest;
			manifest.erase("package");
			if (json::value* modules = manifest.if_contains("modules"); modules && modules->is_array()) {
				json::array kept;
				for (const json::value& module : modules->get_array()) {
					const json::object* fields = module.if_object();
					const json::value* kind = fields ? fields->if_contains("kind") : nullptr;
					if (!kind || *kind != "editor") kept.push_back(module);
				}
				*modules = std::move(kept);
			}
			return json::serialize(manifest);
		}

		void problem(gck::problem_kind kind, std::string message)
		{
			m_report.problems.push_back({ gck::severity::error, kind, {}, {}, std::move(message), {} });
		}

		void problem_in(std::size_t index, gck::problem_kind kind, std::string message, gck::severity level = gck::severity::error,
			std::string json_pointer = {})
		{
			std::vector<std::string> chain;
			for (std::optional<std::size_t> at = index; at; at = m_nodes[*at].parent) chain.push_back(m_nodes[*at].paths.front());
			std::ranges::reverse(chain);
			m_report.problems.push_back({ level, kind, m_nodes[index].paths.front(), std::move(json_pointer), std::move(message), std::move(chain) });
		}

		void report_progress(gck::cook_stage stage, std::size_t done, std::size_t total) const
		{
			if (m_context.on_progress) m_context.on_progress({ stage, done, total });
		}

		void check_cancelled() const
		{
			if (m_context.stop.stop_requested()) throw cook_cancelled{};
		}

		const gck::cook_request& m_request;
		const gck::cook_context& m_context;
		gck::cook_report m_report;
		json::object m_manifest;
		std::optional<gck::source_files> m_files;
		std::vector<fs::path> m_layers;
		std::vector<node> m_nodes;
		std::deque<std::size_t> m_queue;
		std::map<std::size_t, std::size_t> m_node_of;
		std::map<std::string, std::string> m_type_of;
		// ASCII letters folded -> the path of the pack.
		std::map<std::string, std::string> m_folded_paths;
	};
}

std::string gck::place_problem(const fs::path& path, const std::vector<fs::path>& content_roots, const fs::path& engine_resources)
{
	if (path.empty()) return {};
	const auto refused = [&path](const fs::path& folder) {
		return std::format("'{}' lies in '{}', whose files go into the pack: the next cook would find it there", fs_paths::utf8_of(path),
			fs_paths::utf8_of(folder));
	};
	for (const fs::path& root : content_roots) {
		if (!lies_in(root, path)) continue;
		// A content root "." is the project's folder, whose build/ and the like are never content.
		std::error_code ec;
		const fs::path inside = fs::weakly_canonical(path, ec).lexically_relative(fs::weakly_canonical(root, ec));
		if (!res::is_project_folder_layer(root) || !res::is_in_project_own_folder(inside)) return refused(root);
	}
	return lies_in(engine_resources, path) ? refused(engine_resources) : std::string{};
}

std::string gck::built_modules_problem(const fs::path& path, const prj::project_context& project)
{
	if (!lies_in(project.build_dir() / "bin", path)) return {};
	return std::format("'{}' is inside build/bin of the project, where its game modules load from: give another folder",
		fs_paths::utf8_of(path));
}

gck::cook_report gck::cook_project(const cook_request& request, const cook_context& context)
{
	if (request.allow_outdated) return cook_migrated_copy(request, context);
	return cook(request, context).run();
}
