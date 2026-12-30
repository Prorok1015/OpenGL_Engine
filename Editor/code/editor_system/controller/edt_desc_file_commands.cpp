#include "edt_desc_file_commands.h"
#include "edt_imported_clip.h"
#include "edt_asset_ops.h"
#include "edt_forge_types.h"
#include "edt_code_commands.h"
#include "edt_file_menu.h"
#include "edt_material_creator.h"
#include "edt_forge_types.h"
#include "edt_reference.h"
#include "edt_tag_text.h"
#include <snk/model_codec/res_reference.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_free_name.h>
#include <snk/resource/res_json_body.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_pretty_json.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/scene/scn_timeline_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <iterator>
#include <limits>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
	namespace json = boost::json;
	namespace fs = std::filesystem;

	constexpr std::chrono::seconds k_read_timeout{ 5 };
	constexpr std::size_t k_max_reported = 20;

	json::value parse_schema(std::string_view text)
	{
		boost::system::error_code ec;
		json::value parsed = json::parse(text, ec);
		ASSERT_MSG(!ec, "a desc.* schema is not JSON: {}", ec.message());
		return parsed;
	}

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	std::string text_of(const std::vector<std::byte>& bytes)
	{
		return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
	}

	std::string who(const cmd::origin& from)
	{
		switch (from.kind) {
		case cmd::origin_kind::agent: return "agent " + from.session;
		case cmd::origin_kind::test: return "test";
		case cmd::origin_kind::game: return "game";
		case cmd::origin_kind::ui: return "ui";
		}
		return "ui";
	}

	json::object diagnostic_json(const res::diagnostic& item)
	{
		return json::object{ { "severity", item.severity == res::diagnostic_severity::error ? "error" : "warning" },
			{ "kind", item.kind }, { "resource", item.resource }, { "json_path", item.json_path }, { "reason", item.reason } };
	}

	std::string one_line(const std::vector<res::diagnostic>& problems)
	{
		const res::diagnostic& first = problems.front();
		std::string text = std::format("{}{}: {}", first.resource, first.json_path, first.reason);
		if (problems.size() > 1) text += std::format(" (and {} more)", problems.size() - 1);
		return text;
	}

	cmd::result invalid_content(const std::vector<res::diagnostic>& problems)
	{
		cmd::result out = cmd::result::failure(cmd::codes::invalid_args,
			"the desc does not fit its schemas, nothing was written: " + one_line(problems));
		json::array errors;
		for (const res::diagnostic& item : problems) errors.push_back(diagnostic_json(item));
		out.value = json::object{ { "errors", std::move(errors) } };
		return out;
	}

	cmd::result stale(std::string_view path, const std::string& version)
	{
		cmd::result out = cmd::result::failure(cmd::codes::stale,
			std::format("'{}' changed since that version was read: read it again", path));
		out.value = json::object{ { "version", version } };
		return out;
	}

	struct located_file
	{
		fs::path file;
		std::size_t layer = 0;
		bool found = false;
		std::string error;
	};

	// What the open level says of a file: not its own, its own (the level file or one of its worlds), or it cannot say,
	// since one of its `worlds` entries is a res:// tag the path rules reject and that entry is not this file (#966).
	enum class level_claim { none, this_file, unreadable_entry };

	struct level_answer
	{
		level_claim claim = level_claim::none;
		// unreadable_entry only: the level file, the entry as the file spells it and the rule it breaks.
		std::string level;
		std::string entry;
		std::string rule;
	};

	// Why desc.create does not make `relative` although no file has that name (#1361).
	std::string name_held_text(std::string_view relative, const res::name_refusal& taken)
	{
		const std::string held = fs_paths::utf8_of(taken.existing.filename());
		if (taken.meta_left) {
			return std::format("'res://{}' was the name of a deleted asset: its '{}' is still there and would give "
				"the new file that asset's ID; choose another name, or a person removes that file", relative, held);
		}
		return std::format("'res://{}' is held by '{}' in a layer of res://: choose another name", relative, held);
	}

	class desc_files
	{
	public:
		explicit desc_files(edt::desc_file_deps deps) : m_deps(std::move(deps)) {}

		std::vector<fs::path> layers() const
		{
			std::vector<fs::path> out = m_deps.layers ? m_deps.layers() : std::vector<fs::path>{};
			if (out.empty() && m_deps.top_layer) out.push_back(m_deps.top_layer());
			return out;
		}

		// The file res://<relative> names in the highest layer that has one; a link or a folder anywhere is an error.
		located_file locate(const std::string& relative) const
		{
			located_file out;
			const std::vector<fs::path> roots = layers();
			for (std::size_t i = roots.size(); i-- > 0;) {
				switch (edt::inspect_level_file(roots[i], relative)) {
				case edt::level_file_state::unsafe:
					out.error = std::format("'{}' is not a plain file inside the project", relative);
					return out;
				case edt::level_file_state::file:
					out.file = roots[i] / fs_paths::path_from_utf8(relative);
					out.layer = i;
					out.found = true;
					return out;
				case edt::level_file_state::missing: break;
				}
			}
			return out;
		}

		bool is_top_layer(const located_file& file) const
		{
			return file.found && file.layer + 1 == layers().size();
		}

		// Whether `target` is the file of the open level or one of the world files that level refers to: the same file on
		// disk (links, case, short names resolved), not the same text. An entry the path rules reject is compared as the file
		// the resolver opens for it; when that is not `target` the answer is unreadable_entry (#966).
		level_answer belongs_to_open_level(const located_file& target) const
		{
			if (!target.found) return {};
			const auto same_path = [&target](const fs::path& other) {
				std::error_code ec;
				return fs::equivalent(other, target.file, ec) && !ec;
			};
			const auto same_file = [&same_path](const located_file& other) { return other.found && same_path(other.file); };
			return claim_of_open_level(
				[&](const std::string& open) { return same_file(locate(open)); },
				[&](const std::string& named) { return same_file(locate(named)); },
				same_path,
				[&](const std::vector<fs::path>& roots, std::string_view entry) {
					// The highest layer that has the file is the one the resolver opens.
					for (std::size_t i = roots.size(); i-- > 0;) {
						const std::optional<fs::path> candidate = resolver_path(roots[i], entry);
						std::error_code ec;
						if (candidate && fs::exists(*candidate, ec)) return same_path(*candidate);
					}
					return false;
				});
		}

		// The files an entry of a level's `worlds` names, as a path or as {guid, path}: where the guid is now and what `path`
		// spells, since the index may have moved the guid while the stale path still names a world (#920). None when inline,
		// and none for an empty tag (a guid no file holds, without a path): the resolver loads nothing by it. Nor for a tag under
		// a protocol that is neither res:// nor engine:// (memory://, RES://): it names no folder a project file can be in (#966).
		std::vector<res::tag> world_files_of(const json::value& world) const
		{
			std::vector<res::tag> files;
			const std::optional<res::reference> reference = res::reference_from_json(world);
			if (!reference) return files;
			const auto has_folder = [](const res::tag& file) {
				return file.protocol().empty() || file.protocol() == res::tag::default_protocol() || file.protocol() == res::tag::engine;
			};
			const res::tag resolved = m_deps.res.resolve_reference(*reference);
			if (resolved.is_valid() && has_folder(resolved)) files.push_back(resolved);
			if (reference->path.is_valid() && !(reference->path == resolved) && has_folder(reference->path)) files.push_back(reference->path);
			return files;
		}

		// The same question for a path no file has: it is the open level's own name or one of the names in its `worlds`, so a
		// file written there would be the level's. Names are compared the way the file system does (without case on Windows
		// and macOS). A level file that cannot be read or understood makes every name its own, as above.
		level_answer names_open_level(const std::string& relative) const
		{
			const std::string wanted = name_key(relative);
			const std::vector<fs::path> own = layers();
			const std::optional<fs::path> wanted_file = own.empty() ? std::nullopt : resolver_path(own.back(), relative);
			const auto same_name = [&](const fs::path& file) {
				return wanted_file
					&& name_key(fs_paths::generic_utf8_of(file)) == name_key(fs_paths::generic_utf8_of(*wanted_file));
			};
			return claim_of_open_level(
				[&](const std::string& open) { return name_key(open) == wanted; },
				[&](const std::string& named) { return name_key(named) == wanted; },
				same_name,
				[&](const std::vector<fs::path>& roots, std::string_view entry) {
					// A new file lands in the top folder: the entry names it when both spell one path there.
					if (roots.empty() || !wanted_file) return false;
					const std::optional<fs::path> candidate = resolver_path(roots.back(), entry);
					return candidate && name_key(fs_paths::generic_utf8_of(*candidate)) == name_key(fs_paths::generic_utf8_of(*wanted_file));
				});
		}

		// The file a vfs mount over `root` opens for `relative`, as vfs_resolver::safe_path builds it (the folder made
		// canonical, so `//` and `/./` are gone); none for what it refuses (`..`, a control character, a drive, an absolute path).
		static std::optional<fs::path> resolver_path(const fs::path& root, std::string_view relative)
		{
			if (root.empty() || relative.empty() || res::has_control_chars(relative)) return std::nullopt;
			const fs::path rel = fs_paths::path_from_utf8(relative);
			if (rel.has_root_name() || rel.has_root_directory()) return std::nullopt;
			for (const fs::path& part : rel) {
				const std::string name = fs_paths::generic_utf8_of(part);
				if (name == "..") return std::nullopt;
				if (name.size() >= 2 && std::isalpha(static_cast<unsigned char>(name[0])) && name[1] == ':') return std::nullopt;
			}
			const fs::path joined = root / rel;
			if (!joined.has_filename()) return std::nullopt;
			std::error_code ec;
			fs::path candidate = fs::weakly_canonical(joined.parent_path(), ec);
			if (ec) return std::nullopt;
			candidate /= joined.filename();
			return candidate;
		}

		static std::string name_key(std::string name)
		{
#if defined(_WIN32) || defined(__APPLE__)
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
			return name;
		}

		static res::tag tag_of(const std::string& relative)
		{
			return res::tag("res://" + relative);
		}

		struct read_result
		{
			std::vector<std::byte> bytes;
			std::string error;
			bool ok() const { return error.empty(); }
		};

		// The bytes on disk now, through the resolver, never the cache; at most `limit`.
		read_result read_fresh(const std::string& relative, const located_file& file, std::size_t limit = edt::k_desc_file_limit) const
		{
			const auto too_large = [&](std::uint64_t size) {
				return std::format("'{}' is {} bytes: at most {} {}", relative, size, limit,
					limit == edt::k_desc_file_limit ? "go through desc.* in one call" : "are opened");
			};
			std::error_code ec;
			const auto size = fs::file_size(file.file, ec);
			if (ec) return { {}, std::format("'{}' could not be read", relative) };
			if (size > limit) return { {}, too_large(size) };
			const auto raw = m_deps.res.fetch_data(tag_of(relative));
			if (!raw) return { {}, "the project resources are not mounted" };
			if (!raw->wait_for(k_read_timeout)) return { {}, std::format("'{}' could not be read in {} s", relative, k_read_timeout.count()) };
			if (!raw->is_ready()) return { {}, std::format("'{}' could not be read", relative) };
			if (raw->data.size() > limit) return { {}, too_large(raw->data.size()) };
			return { raw->data, {} };
		}

		void changed(const cmd::call& call, std::string_view command, std::string target, std::size_t bytes) const
		{
			egLOG_INFO("agent", "{} {} ({} bytes) by {}", command, target, bytes, who(call.from));
			if (m_deps.events && call.from.kind == cmd::origin_kind::agent) {
				m_deps.events->agent_action.emit(edt::agent_action_info{ std::string(command), std::move(target), bytes, call.from.session });
			}
		}

		const edt::desc_file_deps& deps() const { return m_deps; }

		std::optional<std::string> write_blocked() const
		{
			return m_deps.write_blocker ? m_deps.write_blocker() : std::nullopt;
		}

		std::optional<std::string> index_wait() const
		{
			return m_deps.asset_index_wait ? m_deps.asset_index_wait() : std::nullopt;
		}

	private:
		// One pass over the open level's files and their `worlds`. `is_level(name)`: the level file itself; `is_named(path)`:
		// an entry the path rules accept; `is_opened(file)`: the file the engine:// resolver opens for an entry;
		// `is_resolved(roots, relative)`: an entry compared as the file a mount over `roots` opens.
		template<class IsLevel, class IsNamed, class IsOpened, class IsResolved>
		level_answer claim_of_open_level(const IsLevel& is_level, const IsNamed& is_named, const IsOpened& is_opened,
			const IsResolved& is_resolved) const
		{
			level_answer out;
			if (!m_deps.open_level_files) return out;
			const level_answer mine{ level_claim::this_file, {}, {}, {} };
			for (const std::string& open : m_deps.open_level_files()) {
				if (is_level(open)) return mine;
				const located_file level = locate(open);
				if (!level.found) continue;
				// A level file that cannot be read or understood cannot be told from its worlds: everything is its own.
				const read_result text = read_fresh(open, level);
				if (!text.ok()) return mine;
				boost::system::error_code parse_error;
				const json::value parsed = json::parse(text_of(text.bytes), parse_error);
				if (parse_error || !parsed.is_object()) return mine;
				const json::value* worlds = parsed.as_object().if_contains("worlds");
				if (!worlds || !worlds->is_array()) continue;
				for (const json::value& world : worlds->as_array()) {
					for (const res::tag& world_file : world_files_of(world)) {
						// The project's root may be the engine's base folder: engine:// then names project files.
						if (world_file.protocol() == res::tag::engine) {
							// Asked of the resolver, not of its roots (#1086). Unmounted, the entry names no file; a
							// resolver that reads no files leaves it the level's, so the write is asked about.
							if (!m_deps.res.serves(res::tag::engine)) continue;
							const std::optional<res::disk_file> opened = m_deps.res.disk_file_of(world_file);
							if (!opened || is_opened(opened->file)) return mine;
							// A file the agent puts in the top folder would shadow a world read from a lower one.
							const std::vector<fs::path> engine_roots = m_deps.res.mount_roots(res::tag::engine);
							const std::optional<fs::path> top = engine_roots.empty() ? std::nullopt
								: resolver_path(engine_roots.back(), world_file.relative());
							if (top && is_opened(*top)) return mine;
							continue;
						}
						const edt::agent_level_path named = edt::check_agent_folder(world_file.view());
						if (named.ok()) {
							if (is_named(named.path)) return mine;
							continue;
						}
						// The resolver still opens a res:// tag the path rules reject (`//`, `/./`, an overlong path) (#966).
						if (world_file.protocol() == res::tag::default_protocol() && is_resolved(layers(), world_file.relative())) return mine;
						if (out.claim == level_claim::none) out = level_answer{ level_claim::unreadable_entry, open, world_file.string(), named.error };
					}
				}
			}
			return out;
		}

		edt::desc_file_deps m_deps;
	};

	// Why an agent writes no desc file while the open level has an entry the guard cannot read; `answer.entry` comes from a file.
	std::string unreadable_entry_text(const level_answer& answer)
	{
		// Every piece from the level file escaped once here: the question shows this text through escaped_message (#991).
		return std::format("the open level '{}' has a worlds entry '{}' that the path rules reject ({}): "
			"desc files are not written until it is fixed or the level is closed", edt::forge::escaped_text(answer.level, 200),
			edt::forge::escaped_text(answer.entry, 200), edt::forge::escaped_text(answer.rule, 300));
	}

	struct request_path
	{
		std::string relative;
		std::string error;
		bool ok() const { return error.empty(); }
	};

	request_path path_of(const cmd::call& call)
	{
		const std::string_view text = view_of(call.args.as_object().at("path").as_string());
		if (res::is_asset_meta_name(text)) {
			return { {}, "a .resource file holds the ID of its file and is the editor's own: desc.* neither reads nor writes it" };
		}
		const edt::agent_level_path named = edt::check_agent_level_path(text);
		if (!named.ok()) {
			std::string why = named.error;
			constexpr std::string_view level_file = "a level file (*.desc)";
			if (const std::size_t at = why.find(level_file); at != std::string::npos) why.replace(at, level_file.size(), "a desc file (*.desc)");
			return { {}, std::move(why) };
		}
		return { named.path, {} };
	}

	// What an agent sends as the file: an object, whose header the editor writes (__version is stamped, a wrong one is refused).
	struct prepared_file
	{
		std::vector<std::byte> bytes;
		std::vector<res::diagnostic> problems;
		json::array warnings;
		std::string error;
		// Why the content cannot be judged now (busy): it holds a guid and the asset index is not complete (#968).
		std::string busy;
	};

	// Where `content` carries a __guid, at any depth: the ID of a file is the editor's to write (EPIC-57).
	void find_guid_keys(const json::value& value, const std::string& pointer, const std::string& resource, std::vector<res::diagnostic>& out)
	{
		if (value.is_array()) {
			std::size_t index = 0;
			for (const json::value& element : value.as_array()) find_guid_keys(element, std::format("{}/{}", pointer, index++), resource, out);
			return;
		}
		if (!value.is_object()) return;
		for (const auto& member : value.as_object()) {
			if (out.size() >= k_max_reported) return;
			const std::string_view key(member.key().data(), member.key().size());
			if (key == "__guid") {
				out.push_back({ res::diagnostic_severity::error, std::string(res::diagnostic_kind::schema), resource, pointer + "/__guid",
					"`__guid` is written by the editor: leave it out (desc.write keeps the one the file has)" });
			} else {
				find_guid_keys(member.value(), pointer + "/" + res::json_pointer_token(key), resource, out);
			}
		}
	}

	// What the question adds while the content's guid waits for the asset index (#968).
	constexpr std::string_view k_waits_for_index = "\nThe asset index is still being built: the file is replaced once it is ready, "
		"unless a guid then turns out to name another file than its path (then the call is refused and nothing is written).";

	// `kept_guid`: the __guid of the file being replaced, written back so a desc.write does not drop the file's ID. `replaced`:
	// that file's bytes, whose reference guids are kept the same way (desc_system::write_references).
	// `index_wait`: why the asset index is not complete. No guid is looked up in it then (its verdict could be wrong either
	// way), and content that holds one gets `busy` = that reason once everything else passed; the bytes are still made (#968).
	prepared_file prepare(const desc::desc_system& descs, const res::resource_system& resources, const std::optional<std::string>& index_wait,
		const std::string& relative,
		const json::value& content, const std::string& kept_guid = {}, std::span<const std::byte> replaced = {})
	{
		prepared_file out;
		const std::string resource = "res://" + relative;
		find_guid_keys(content, "", resource, out.problems);
		edt::desc_tree_check checked = edt::validate_desc_tree(descs, content, resource, index_wait ? nullptr : &resources);
		for (res::diagnostic& item : checked.problems) {
			if (item.severity == res::diagnostic_severity::error) out.problems.push_back(std::move(item));
			else out.warnings.push_back(diagnostic_json(item));
		}
		if (!out.problems.empty()) return out;
		json::value stamped = content;
		if (!kept_guid.empty() && stamped.is_object()) stamped.as_object()["__guid"] = kept_guid;
		descs.stamp_tree(stamped);
		descs.write_references(stamped, replaced);
		if (std::optional<std::string> pointer = res::first_non_finite(stamped)) {
			out.problems.push_back(res::diagnostic{ res::diagnostic_severity::error, std::string{ res::diagnostic_kind::schema },
				resource, std::move(*pointer), "not a finite number: NaN and infinity are never written to a desc" });
			return out;
		}
		const std::vector<std::byte> bytes = descs.serialize_to_bytes(stamped);
		if (bytes.size() > edt::k_desc_file_limit) {
			out.error = std::format("the file would be {} bytes: at most {} go through desc.* in one call", bytes.size(), edt::k_desc_file_limit);
			return out;
		}
		out.bytes = bytes;
		if (index_wait && checked.has_guid) out.busy = *index_wait;
		return out;
	}

	std::string_view type_name_of(const json::value& value)
	{
		const json::value* type = value.is_object() ? value.as_object().if_contains("__type") : nullptr;
		return type && type->is_string() ? view_of(type->as_string()) : std::string_view{};
	}

	bool is_mesh_type(std::string_view type_name)
	{
		return type_name == "geometry_desc" || type_name == "poly_mesh_desc";
	}

	// The pointer of the first inline geometry or editable mesh below the root of `value` (a desc_ref field takes an
	// inline desc), empty when there is none.
	std::string nested_mesh_at(const json::value& value, const std::string& pointer)
	{
		if (value.is_object()) {
			for (const auto& member : value.as_object()) {
				const std::string at = pointer + "/" + res::json_pointer_token(std::string_view(member.key().data(), member.key().size()));
				if (is_mesh_type(type_name_of(member.value()))) return at;
				if (std::string found = nested_mesh_at(member.value(), at); !found.empty()) return found;
			}
		} else if (value.is_array()) {
			const json::array& items = value.as_array();
			for (std::size_t index = 0; index < items.size(); ++index) {
				const std::string at = std::format("{}/{}", pointer, index);
				if (is_mesh_type(type_name_of(items[index]))) return at;
				if (std::string found = nested_mesh_at(items[index], at); !found.empty()) return found;
			}
		}
		return {};
	}

	// Mesh data is written by the editor, never as a desc: a geometry keeps its vertices in a binary file beside the desc
	// (EPIC-79), an editable mesh is the editor's (EPIC-77). Empty when neither `relative`, the content's `__type` nor an
	// inline desc in it is one.
	std::string mesh_file_refusal(std::string_view relative, const json::value& content)
	{
		std::string lower(relative);
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		const std::string_view type_name = type_name_of(content);
		if (lower.ends_with(".geom.desc") || type_name == "geometry_desc") {
			return std::format("'res://{}': a geometry is written by the editor with its binary file (a model import: file.import_model, a mesh save), "
				"not by desc.create or desc.write", relative);
		}
		if (lower.ends_with(".poly.desc") || type_name == "poly_mesh_desc") {
			return std::format("'res://{}': an editable mesh is written by the editor's mesh tools, not by desc.create or desc.write",
				relative);
		}
		if (const std::string at = nested_mesh_at(content, {}); !at.empty()) {
			return std::format("'res://{}': {} is an inline geometry or editable mesh; mesh data is written by the editor, refer to a "
				"mesh file instead", relative, at);
		}
		return {};
	}

	std::string lowered_copy(std::string_view text)
	{
		std::string out(text);
		std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return out;
	}

	std::string type_of_text(std::string_view text)
	{
		boost::system::error_code ec;
		const json::value parsed = json::parse(text, ec);
		if (ec || !parsed.is_object()) return {};
		const json::value* type = parsed.as_object().if_contains("__type");
		return type && type->is_string() ? std::string(view_of(type->as_string())) : std::string{};
	}

	class desc_commands
	{
	public:
		explicit desc_commands(edt::desc_file_deps deps) : m_files(std::move(deps)) {}

		cmd::result read(const cmd::call& call) const
		{
			const request_path path = path_of(call);
			if (!path.ok()) return cmd::result::failure(cmd::codes::invalid_args, path.error);
			const located_file found = m_files.locate(path.relative);
			if (!found.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, found.error);
			if (!found.found) return cmd::result::failure(cmd::codes::not_found, std::format("no file 'res://{}'", path.relative));
			const auto file = m_files.read_fresh(path.relative, found);
			if (!file.ok()) return cmd::result::failure(cmd::codes::failed, file.error);
			const std::string text = text_of(file.bytes);
			if (!edt::is_valid_utf8(text)) return cmd::result::failure(cmd::codes::failed, std::format("'{}' is not a text file (not UTF-8)", path.relative));
			return cmd::result::success(json::object{ { "text", text }, { "type", type_of_text(text) },
				{ "version", edt::code_version_of(file.bytes) }, { "bytes", file.bytes.size() } });
		}

		// A material's file is named and checked as the menu's New Material names and checks it (#1198): its kind's suffix (another
		// name is refused, naming the one to use), then document_creator::check (a name before the suffix, no hidden name).
		std::string material_name_refusal(const std::string& relative, const json::value& content) const
		{
			if (type_name_of(content) != edt::k_material_type) return {};
			const std::shared_ptr<const edt::document_creator>& names = m_files.deps().document_names;
			if (!names) return std::format("'res://{}': no material can be created here (the editor's file names are not wired)", relative);
			const std::size_t slash = relative.rfind('/');
			const std::string folder = slash == std::string::npos ? std::string{} : relative.substr(0, slash);
			const std::string file = slash == std::string::npos ? relative : relative.substr(slash + 1);
			const std::string expected = names->file_name_of(edt::k_material_type, file);
			if (lowered_copy(expected) != lowered_copy(file)) {
				return std::format("'res://{}': a material's file is named like 'res://{}' (its kind's suffix); create that instead", relative,
					folder.empty() ? expected : folder + "/" + expected);
			}
			if (std::string problem = names->check(folder, edt::k_material_type, file); !problem.empty()) {
				return std::format("'res://{}': {}", relative, problem);
			}
			return {};
		}

		cmd::result create(const cmd::call& call) const
		{
			const request_path path = path_of(call);
			if (!path.ok()) return cmd::result::failure(cmd::codes::invalid_args, path.error);
			if (std::string why = mesh_file_refusal(path.relative, call.args.as_object().at("desc")); !why.empty()) {
				return cmd::result::failure(cmd::codes::invalid_args, std::move(why));
			}
			if (std::optional<std::string> why = m_files.write_blocked()) return cmd::result::failure(cmd::codes::busy, std::move(*why));
			const located_file found = m_files.locate(path.relative);
			if (!found.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, found.error);
			if (found.found) {
				return cmd::result::failure(cmd::codes::needs_input,
					std::format("'res://{}' exists: desc.create never replaces a file; read it and use desc.write (a person confirms that)", path.relative));
			}
			// #1361: the name may be held by something other than the file: a .resource a deleted file left (the new
			// file would take that asset's ID), a geometry desc's .bin, a name differing only in case.
			if (const std::optional<res::name_refusal> taken = res::name_taken(m_files.layers(), path.relative)) {
				if (!taken->error.empty()) {
					return cmd::result::failure(cmd::codes::failed,
						std::format("'res://{}' cannot be checked: {}", path.relative, taken->error));
				}
				return cmd::result::failure(cmd::codes::needs_input, name_held_text(path.relative, *taken));
			}
			const level_answer level = m_files.names_open_level(path.relative);
			if (level.claim == level_claim::this_file) {
				return cmd::result::failure(cmd::codes::busy,
					std::format("'res://{}' is a name of the open level (its file or one of its worlds): change the level with the scene commands and save it with file.save", path.relative));
			}
			if (level.claim == level_claim::unreadable_entry) return cmd::result::failure(cmd::codes::busy, unreadable_entry_text(level));
			// After the name checks above, so a taken name stays `needs_input`.
			if (std::string why = material_name_refusal(path.relative, call.args.as_object().at("desc")); !why.empty()) {
				return cmd::result::failure(cmd::codes::invalid_args, std::move(why));
			}
			json::value content = call.args.as_object().at("desc");
			if (content.is_object()) edt::add_material_defaults(content.as_object());
			const prepared_file ready = prepare(m_files.deps().current_descs(), m_files.deps().res, m_files.index_wait(), path.relative, content);
			if (!ready.problems.empty()) return invalid_content(ready.problems);
			if (!ready.busy.empty()) return cmd::result::failure(cmd::codes::busy, ready.busy);
			if (!ready.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, ready.error);
			// Exclusive: refused when the file appears while it is written (create_sync).
			const res::file_operation made = m_files.deps().res.create_sync(desc_files::tag_of(path.relative), ready.bytes);
			if (!made.ok) return cmd::result::failure(cmd::codes::failed, std::format("'res://{}' was not created: {}", path.relative, made.error));
			m_files.changed(call, "desc.create", path.relative, ready.bytes.size());
			return cmd::result::success(json::object{ { "version", edt::code_version_of(ready.bytes) }, { "bytes", ready.bytes.size() }, { "warnings", ready.warnings } });
		}

		cmd::result write(const cmd::call& call) const
		{
			const request_path path = path_of(call);
			if (!path.ok()) return cmd::result::failure(cmd::codes::invalid_args, path.error);
			if (std::string why = mesh_file_refusal(path.relative, call.args.as_object().at("desc")); !why.empty()) {
				return cmd::result::failure(cmd::codes::invalid_args, std::move(why));
			}
			if (std::optional<std::string> why = m_files.write_blocked()) return cmd::result::failure(cmd::codes::busy, std::move(*why));
			const located_file found = m_files.locate(path.relative);
			if (!found.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, found.error);
			if (!found.found) {
				return cmd::result::failure(cmd::codes::not_found, std::format("no file 'res://{}': desc.create makes a new one", path.relative));
			}
			const level_answer level = m_files.belongs_to_open_level(found);
			if (level.claim == level_claim::this_file) {
				return cmd::result::failure(cmd::codes::busy,
					std::format("'res://{}' belongs to the open level (its file or one of its worlds): change the level with the scene commands and save it with file.save", path.relative));
			}
			if (level.claim == level_claim::unreadable_entry) return cmd::result::failure(cmd::codes::busy, unreadable_entry_text(level));
			if (!m_files.is_top_layer(found)) {
				return cmd::result::failure(cmd::codes::invalid_args,
					std::format("'res://{}' belongs to a lower layer (the engine or a package), not to the project's own res/", path.relative));
			}
			// Checked here, after the person's answer, and written in the same step on the main thread: a file that changed
			// between the question and the yes is `stale`.
			const auto current = m_files.read_fresh(path.relative, found);
			if (!current.ok()) return cmd::result::failure(cmd::codes::failed, current.error);
			const std::string version = edt::code_version_of(current.bytes);
			if (view_of(call.args.as_object().at("version").as_string()) != version) return stale(path.relative, version);
			const prepared_file ready = prepare(m_files.deps().current_descs(), m_files.deps().res, m_files.index_wait(), path.relative, call.args.as_object().at("desc"),
				edt::desc_root_guid(current.bytes), current.bytes);
			if (!ready.problems.empty()) return invalid_content(ready.problems);
			if (!ready.busy.empty()) return cmd::result::failure(cmd::codes::busy, ready.busy);
			if (!ready.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, ready.error);
			const res::tag tag = desc_files::tag_of(path.relative);
			if (!m_files.deps().res.store_sync(tag, ready.bytes)) {
				return cmd::result::failure(cmd::codes::failed, std::format("'res://{}' could not be written", path.relative));
			}
			m_files.deps().res.signal_changed(tag);
			m_files.changed(call, "desc.write", path.relative, ready.bytes.size());
			json::array warnings = ready.warnings;
			// Written all the same: the person confirmed the write, and only the next import undoes it.
			if (const res::tag prefab = m_files.deps().top_layer ? edt::imported_with(m_files.deps().top_layer(), tag) : res::tag{}; prefab.is_valid()) {
				warnings.push_back(diagnostic_json({ res::diagnostic_severity::warning, "imported", "res://" + path.relative, {},
					std::format("imported with {}: a re-import overwrites this file", prefab.view()) }));
			}
			return cmd::result::success(json::object{ { "version", edt::code_version_of(ready.bytes) }, { "bytes", ready.bytes.size() }, { "warnings", std::move(warnings) } });
		}

		std::optional<std::string> describe_write(const cmd::call& call) const
		{
			// A reason may quote the file or the agent's desc: it stays one line of the question (#943). Each foreign text is
			// escaped once (#991): a reason that quotes it raw through escaped_text, the editor's blocker (whose foreign
			// pieces were escaped where it was built) through escaped_message.
			const auto refused_message = [](std::string_view message) {
				return std::optional<std::string>("This request will be refused: " + edt::forge::escaped_message(message, 1024));
			};
			const auto refused = [](std::string_view why) {
				return std::optional<std::string>("This request will be refused: " + edt::forge::escaped_text(why, 1024));
			};
			const request_path path = path_of(call);
			if (!path.ok()) return refused(path.error);
			if (std::string why = mesh_file_refusal(path.relative, call.args.as_object().at("desc")); !why.empty()) return refused(why);
			if (std::optional<std::string> why = m_files.write_blocked()) return refused_message(*why);
			const std::string shown_path = edt::forge::escaped_text(path.relative, 1024);
			const located_file found = m_files.locate(path.relative);
			if (!found.error.empty()) return refused(found.error);
			if (!found.found) return refused_message(std::format("no file 'res://{}'", shown_path));
			const level_answer level = m_files.belongs_to_open_level(found);
			if (level.claim == level_claim::this_file) return refused_message(std::format("'res://{}' belongs to the open level", shown_path));
			if (level.claim == level_claim::unreadable_entry) return refused_message(unreadable_entry_text(level));
			if (!m_files.is_top_layer(found)) return refused_message(std::format("'res://{}' belongs to a lower layer, not to the project's own res/", shown_path));
			const auto current = m_files.read_fresh(path.relative, found);
			if (!current.ok()) return refused(current.error);
			if (view_of(call.args.as_object().at("version").as_string()) != edt::code_version_of(current.bytes)) {
				return refused_message("the file changed since that version was read");
			}
			const prepared_file ready = prepare(m_files.deps().current_descs(), m_files.deps().res, m_files.index_wait(), path.relative, call.args.as_object().at("desc"),
				edt::desc_root_guid(current.bytes), current.bytes);
			if (!ready.problems.empty()) return refused(one_line(ready.problems));
			if (!ready.error.empty()) return refused(ready.error);
			const std::string type = type_of_text(text_of(current.bytes));
			std::string text = std::format("Replace the desc file\n  res://{}\n  type {}, {} bytes now, {} bytes after\nThe old content is not kept. "
				"If the open level uses this file, the change is applied to it at once (hot reload) and cannot be undone with undo.",
				shown_path, type.empty() ? "?" : edt::forge::escaped_text(type, 128), current.bytes.size(),
				ready.bytes.size());
			// An approved busy call is retried until the index is ready, so the person approves the write itself (#968).
			if (!ready.busy.empty()) text += k_waits_for_index;
			return text;
		}

	private:
		desc_files m_files;
	};
}

namespace {
	// The keys with "__" a desc file may carry; any other would hide an object from the check.
	bool is_allowed_header_key(std::string_view key)
	{
		return key == "__type" || key == "__version" || key == "__guid" || key == "__id" || key == "__parent";
	}

	bool is_other_protocol(std::string_view protocol) { return edt::is_other_tag_protocol(protocol); }

	// The custom fields that hold names or numbers, not tags (#604: action names and key names; a geometry's attribute
	// types and bounds). Only the strict tag rule is off for them; the walk over every string still refuses one that names
	// another protocol. A field of the person's own JSON is marked free_json in its schema instead (#1525).
	bool holds_plain_text(std::string_view type, std::string_view field_key)
	{
		if (type == "geometry_desc") return field_key == "/layout" || field_key == "/bounds";
		if (type == "texture_2d_desc") return field_key == "/header" || field_key == "/pixels";
		// Interpolation names of a timeline's track (#1472).
		if (type == "timeline_track") return field_key == "/interp";
		// The links of a pipeline (#1628): names, `__type` and `when` are text beside the `__parent` tags, not tags. What a link may hold is
		// checked by validate_desc_tree itself: the link keys by rnd::check_pipeline_json, the rest by the pass_desc schema (is_pipeline_link).
		if (type == "pipeline_desc") return field_key == "passes" || field_key == "/passes";
		return type == "input_actions_desc" && (field_key == "actions" || field_key == "/actions");
	}

	// A field's key or one of its read aliases: a JSON pointer into the object (registration refuses any other key; the
	// plain name is for the legacy spelling holds_plain_text also knows).
	const json::value* value_at_key(const json::object& object, std::string_view key)
	{
		if (!key.starts_with('/')) return object.if_contains(key);
		const std::size_t rest = key.find('/', 1);
		std::vector<std::string> first;
		if (!desc::json_pointer_tokens(key.substr(0, rest), first) || first.size() != 1) return nullptr;
		const json::value* held = object.if_contains(first.front());
		if (!held || rest == std::string_view::npos) return held;
		return desc::json_pointer_get(*held, key.substr(rest));
	}

	std::string pointer_of_key(std::string_view key)
	{
		return key.starts_with('/') ? std::string(key) : "/" + res::json_pointer_token(key);
	}

	// The loader reads these of every geometry_desc, a child of another one too: __parent is copied in first and the
	// child's own JSON is read over it whole (read_geometry_json). The schema has no notion of a required field (#1180).
	std::string geometry_members_problem(std::string_view type, const json::object& object)
	{
		if (type != "geometry_desc") return {};
		for (const std::string_view key : { "layout", "indices", "vertices" }) {
			if (!object.contains(key)) return std::format("a geometry_desc needs \"layout\", \"indices\" and \"vertices\" (the loader reads all three): \"{}\" is missing", key);
		}
		if (!object.at("layout").is_object()) return "\"layout\" of a geometry_desc is an object of attribute names and types";
		return {};
	}

	constexpr std::size_t k_max_checked_parents = 16;

	// The files of an object's __parent chain, nearest first, each migrated.
	struct parent_chain
	{
		struct file
		{
			std::string tag;
			json::object data;
		};
		std::vector<file> files;
		// Why the chain was not read whole: what depends on it is not checked.
		std::string unread;
	};

	parent_chain read_parent_chain(const desc::desc_system& descs, const res::resource_system* resources, std::string_view type,
		const json::object& object)
	{
		parent_chain out;
		std::unordered_set<std::string> seen;
		const json::object* current = &object;
		while (const json::value* parent = current->if_contains("__parent")) {
			if (!resources) {
				out.unread = "its __parent chain is not read while the asset index is built";
				return out;
			}
			if (out.files.size() >= k_max_checked_parents) {
				out.unread = std::format("its __parent chain is longer than {}", k_max_checked_parents);
				return out;
			}
			const std::optional<res::reference> reference = res::reference_from_json(*parent);
			const res::tag tag = reference ? resources->resolve_reference(*reference) : res::tag{};
			if (!tag.is_valid() || !seen.insert(std::string(tag.view())).second) {
				out.unread = "its __parent chain does not name each file once";
				return out;
			}
			const auto raw = resources->fetch_data(tag);
			if (!raw || !raw->wait_for(k_read_timeout) || !raw->is_ready() || raw->data.size() > res::max_json_bytes) {
				out.unread = std::format("its __parent '{}' could not be read", tag.view());
				return out;
			}
			boost::system::error_code ec;
			json::value parsed = json::parse(std::string_view(reinterpret_cast<const char*>(raw->data.data()), raw->data.size()), ec);
			if (ec || !parsed.is_object()) {
				out.unread = std::format("its __parent '{}' is not a JSON object", tag.view());
				return out;
			}
			try {
				descs.migrate_tree(parsed.as_object(), tag.view());
			} catch (const std::exception& e) {
				out.unread = std::format("its __parent '{}' does not migrate: {}", tag.view(), e.what());
				return out;
			}
			const json::value* parent_type = parsed.as_object().if_contains("__type");
			if (!parent_type || !parent_type->is_string() || view_of(parent_type->as_string()) != type) {
				out.unread = std::format("its __parent '{}' is no {}", tag.view(), type);
				return out;
			}
			out.files.push_back({ std::string(tag.view()), std::move(parsed.as_object()) });
			current = &out.files.back().data;
		}
		return out;
	}

	struct timeline_check
	{
		std::vector<scn::timeline_problem> problems;
		// Why the __parent chain was not read: nothing was checked.
		std::string unread;
	};

	// The checks of a timeline's loader (scn::timeline_problems) over what a load reads: the file's fields over its __parent
	// chain, each parent read as the desc adapter reads it (the parent copied in first, the child's fields over it), so a save
	// refuses what a load would refuse or warn about (#1472).
	timeline_check timeline_members_problems(const desc::desc_system& descs, const res::resource_system* resources, std::string_view type,
		const json::object& object, const json::object& fields)
	{
		timeline_check out;
		if (type != scn::timeline_desc::__type) return out;
		const parent_chain parents = read_parent_chain(descs, resources, type, object);
		if (!parents.unread.empty()) {
			out.unread = parents.unread;
			return out;
		}
		scn::timeline_desc timeline;
		for (auto it = parents.files.rbegin(); it != parents.files.rend(); ++it) {
			desc::deserialize(scn::timeline_desc::binding(), &timeline, it->data);
		}
		desc::deserialize(scn::timeline_desc::binding(), &timeline, fields);
		out.problems = scn::timeline_problems(timeline);
		if (!parents.files.empty()) {
			for (scn::timeline_problem& problem : out.problems) {
				const std::size_t end = problem.pointer.find('/', 1);
				const std::string first = problem.pointer.substr(1, end == std::string::npos ? std::string::npos : end - 1);
				if (!fields.contains(first)) problem.reason += " (a value of the __parent chain)";
			}
		}
		return out;
	}

	struct uv_rects_check
	{
		std::string problem;
		// Why the __parent chain was not read: nothing was checked.
		std::string unread;
	};

	// The length rule of a material's loader (#1623), over what a load reads: the parent's lists count.
	uv_rects_check material_uv_rects_check(const desc::desc_system& descs, const res::resource_system* resources, std::string_view type,
		const json::object& object, const json::object& fields)
	{
		uv_rects_check out;
		const json::value* rects = fields.if_contains("sampler_uv_rects");
		const json::value* samplers = fields.if_contains("samplers");
		// With neither of its own the material reads what its parent does.
		if (type != rnd::material_desc::__type || (!rects && !samplers) || (rects && rects->is_null())) return out;
		parent_chain parents;
		if (!rects || !samplers) {
			parents = read_parent_chain(descs, resources, type, object);
		}
		std::string from;
		for (const parent_chain::file& parent : parents.files) {
			if (!rects) {
				rects = parent.data.if_contains("sampler_uv_rects");
				if (rects) from = parent.tag;
			}
			if (!samplers) samplers = parent.data.if_contains("samplers");
		}
		// An unread file further up only matters while it could still give one of the lists.
		if (!parents.unread.empty() && (!rects || !samplers)) {
			out.unread = std::move(parents.unread);
			return out;
		}
		const auto length = [](const json::value* list) { return list && list->is_array() ? list->as_array().size() : 0; };
		out.problem = rnd::material_uv_rects_problem(length(rects), length(samplers), from);
		return out;
	}

	// Why the value of a binary_ref field is not one; empty when it is a range, an array (the inline data of a file
	// written before the binary file, EPIC-79) or null (no range, as an empty slot, #1180).
	std::string binary_ref_problem(const json::value& value)
	{
		if (value.is_null() || value.is_array()) return {};
		if (!value.is_object()) return "a blob field holds a range of the binary file {offset, size, sha256, layout}";
		std::string error;
		if (res::binary_range_from_json(value, error)) return {};
		return "not a range of the binary file: " + error;
	}

	// `/passes/<n>` or, in a repeat group, `/passes/<n>/passes/<m>` holding a pass_desc node of a pipeline_desc file: a link of a pipeline. Another type's `passes` (a shader's) is no link.
	bool is_pipeline_link(std::string_view root_type, std::string_view type, std::string_view pointer)
	{
		constexpr std::string_view prefix = "/passes/";
		if (root_type != rnd::pipeline_desc::__type || type != rnd::pass_desc::__type) return false;
		const auto take_index = [&pointer, prefix]() {
			if (!pointer.starts_with(prefix)) return false;
			pointer.remove_prefix(prefix.size());
			const std::size_t digits = std::min(pointer.find_first_not_of("0123456789"), pointer.size());
			pointer.remove_prefix(digits);
			return digits != 0;
		};
		if (!take_index()) return false;
		return pointer.empty() || (take_index() && pointer.empty());
	}

	// The keys a link has of its own; the rest of it is a pass_desc (rnd_pipeline_desc.cpp: is_link_key).
	bool is_pipeline_link_key(std::string_view key)
	{
		return key == "name" || key == "enabled" || key == "when";
	}

	// A tag a file refers to: literally "res://" and then a path inside the project. Nothing else is rewritten or guessed.
	std::string strict_tag_problem(std::string_view text)
	{
		if (!text.starts_with("res://")) return "a tag must be written as res://<path> (a path inside the project)";
		return edt::check_agent_folder(text).error;
	}

	// Empty when `text` as a plain string value cannot reach another protocol: res::tag gives it none, it does not begin like
	// a mounted one ("user/x", edt_tag_text.h) and holds no "://"; or it is a good res:// tag.
	std::string loose_tag_problem(std::string_view text)
	{
		const std::string normalized = edt::tag_text_normalized(text);
		const std::string_view protocol = edt::tag_protocol(normalized);
		const std::string_view prefix = edt::protocol_like_prefix(normalized);
		if (protocol == "res" || (protocol.empty() && prefix == "res")) return strict_tag_problem(normalized);
		if (!protocol.empty() || is_other_protocol(prefix) || normalized.find("://") != std::string::npos) {
			const std::string_view named = protocol.empty() ? prefix : protocol;
			return std::format("'{}' is not a place a project file may refer to: only res://<path> tags are written", std::string(named).substr(0, 40));
		}
		return {};
	}

	// A string of a free JSON field (#1525) is the person's text: only one that starts with an engine scheme and "://"
	// is a tag. A web address, "user: hello" or a res:// inside a sentence is free.
	std::string free_json_text_problem(std::string_view text)
	{
		const std::size_t end = text.find("://");
		if (end == std::string_view::npos) return {};
		const std::string_view scheme = text.substr(0, end);
		constexpr std::array<std::string_view, 7> engine_schemes{
			"res", "memory", "engine", "cache", "code", "user", "edt" };
		if (std::ranges::find(engine_schemes, scheme) == engine_schemes.end()) return {};
		if (scheme == "res") return strict_tag_problem(text);
		return std::format("'{}' is not a place a project file may refer to: only res://<path> tags are written",
			scheme);
	}
}

edt::desc_tree_check edt::validate_desc_tree(const desc::desc_system& descs, const json::value& root, std::string_view resource,
	const res::resource_system* resources, reference_rule rule)
{
	const bool agent = rule == reference_rule::agent;
	desc_tree_check checked;
	std::vector<res::diagnostic>& out = checked.problems;
	std::size_t errors = 0;
	std::size_t warnings = 0;
	std::unordered_set<std::string> unchecked;
	// Where a reference was checked as a schema's field: the walk over every value does not report it again.
	std::unordered_set<std::string> referenced;
	// Errors and warnings are counted apart: a pile of warnings cannot push an error out of the list.
	const auto add = [&](std::string kind, std::string pointer, std::string reason, res::diagnostic_severity severity = res::diagnostic_severity::error) {
		std::size_t& count = severity == res::diagnostic_severity::error ? errors : warnings;
		if (count >= k_max_reported) return;
		++count;
		out.push_back({ severity, std::move(kind), std::string(resource), std::move(pointer), std::move(reason) });
	};
	const auto schema_error = [&](std::string pointer, std::string reason) {
		add(std::string(res::diagnostic_kind::schema), std::move(pointer), std::move(reason));
	};
	// A {guid, path} reference (EPIC-57 section 4.4): its form, its path a tag a file may hold, then what the asset index
	// says of its guid (reference_rule).
	const auto check_reference = [&](const json::value& value, const std::string& at) {
		if (!referenced.insert(at).second) return;
		const json::object& object = value.as_object();
		if (edt::is_guid_reference(object)) checked.has_guid = true;
		if (std::string problem = agent ? edt::agent_reference_form_problem(object) : edt::reference_object_problem(object); !problem.empty()) {
			schema_error(at, std::move(problem));
			return;
		}
		const std::string path = edt::reference_path_text(object);
		if (!path.empty()) {
			if (std::string problem = strict_tag_problem(path); !problem.empty()) {
				schema_error(at + "/path", std::move(problem));
				return;
			}
		}
		if (agent) {
			if (std::string problem = edt::agent_reference_guid_problem(object, resources); !problem.empty()) {
				schema_error(at, std::move(problem));
				return;
			}
		}
		const std::optional<edt::reference_target> target = edt::target_of(value, resources);
		if (!target || !target->unknown_id) return;
		const std::string guid = res::to_text(target->reference.guid);
		if (path.empty()) {
			schema_error(at + "/guid", std::format("no file has the ID {} and the reference has no path", guid));
		} else {
			add(std::string(res::diagnostic_kind::reference), at + "/guid", std::format("no file has the ID {}: '{}' is loaded by its path", guid, path),
				res::diagnostic_severity::warning);
		}
	};

	// Structures whose type has no schema, one problem each: nothing says which of their values are tags.
	std::unordered_set<std::string> unschemed;
	// Under such a structure only the shape tells a reference, as in a prefab's component; its strings get the loose walk.
	const auto check_references_by_shape = [&](const auto& self_shape, const json::value& value, const std::string& at) -> void {
		if (const json::array* items = value.if_array()) {
			std::size_t index = 0;
			for (const json::value& item : *items) self_shape(self_shape, item, std::format("{}/{}", at, index++));
			return;
		}
		const json::object* members = value.if_object();
		if (!members || members->contains("__type")) return;
		if (edt::is_guid_reference(*members)) {
			check_reference(value, at);
			return;
		}
		for (const auto& member : *members) {
			self_shape(self_shape, member.value(), at + "/" + res::json_pointer_token(std::string_view(member.key().data(), member.key().size())));
		}
	};

	// The fields `schema` says hold a tag: a path inside the project, whatever it looks like. A structure, alone or as the
	// elements of a list or the values of a map, is checked by its own schema the same way: the walk over every string is
	// only the loose side (#1445).
	// Where a free JSON field (#1525) lies: the walk below checks the strings under it by free_json_text_problem.
	std::unordered_set<std::string> free_json_at;
	const auto in_free_json = [&](const std::string& pointer) {
		return std::ranges::any_of(free_json_at, [&](const std::string& root) {
			return pointer.starts_with(root) && (pointer.size() == root.size() || pointer[root.size()] == '/');
		});
	};

	const auto check_tag_fields = [&](const auto& self_fields, const desc::type_schema& schema, std::string_view type, const json::object& object,
		const std::string& pointer, int depth) -> void {
		if (depth > 32) {
			schema_error(pointer, "nested deeper than 32: not checked");
			return;
		}
		// Under its key and under each read alias: the loader takes either (#1450).
		const auto check_field = [&](const desc::field_schema& field, std::string_view field_key) {
			const json::value* held = value_at_key(object, field_key);
			if (!held) return;
			const std::string at = pointer + pointer_of_key(field_key);
			const bool container = field.kind == desc::field_kind::array || field.kind == desc::field_kind::map;
			if (field.kind == desc::field_kind::structure || (container && field.element == desc::field_kind::structure)) {
				const desc::type_schema* nested = descs.find_schema(field.ref_type);
				if (!nested) {
					const std::string named = field.ref_type.empty() ? std::format("{}{}", type, field.key) : field.ref_type;
					if (unschemed.insert(named).second) {
						// A warning, as for a desc whose type has no schema: a module's type may nest a struct without .ref(), and such a
						// file was savable before #1445. The {guid, path} references under it are still checked below.
						add(std::string(res::diagnostic_kind::schema), at, field.ref_type.empty()
							? std::format("field '{}' of '{}' names no schema for its structures: the tags in them are not checked", field.name, type)
							: std::format("'{}' has no schema: the tags in its structures are not checked", field.ref_type),
							res::diagnostic_severity::warning);
					}
					check_references_by_shape(check_references_by_shape, *held, at);
					return;
				}
				const auto check_nested = [&](const json::value& value, const std::string& nested_at) {
					const json::object* members = value.if_object();
					if (!members) return;
					// An inline desc of a type with a schema is checked by the walk under its own type: not here a second time.
					if (const json::value* inline_type = members->if_contains("__type"); inline_type && inline_type->is_string()
						&& descs.find_schema(view_of(inline_type->as_string()))) {
						return;
					}
					self_fields(self_fields, *nested, nested->name, *members, nested_at, depth + 1);
				};
				if (field.kind == desc::field_kind::structure) {
					check_nested(*held, at);
				} else if (const json::array* items = held->if_array(); items && field.kind == desc::field_kind::array) {
					std::size_t index = 0;
					for (const json::value& item : *items) check_nested(item, std::format("{}/{}", at, index++));
				} else if (const json::object* entries = held->if_object(); entries && field.kind == desc::field_kind::map) {
					for (const auto& entry : *entries) {
						check_nested(entry.value(), at + "/" + res::json_pointer_token(std::string_view(entry.key().data(), entry.key().size())));
					}
				}
				return;
			}
			// A custom field (a list of tags by slot, say) is read as tags too: the strict side.
			// The elements of a list or map of a custom type are read as a single custom field is (#1450). A list or map of
			// lists or maps is too: deduce_kind gives any sequence the kind array, a codec of its own or not.
			const bool custom = field.kind == desc::field_kind::custom
				|| (container && (field.element == desc::field_kind::custom || field.element == desc::field_kind::array
					|| field.element == desc::field_kind::map));
			const bool tag_field = field.kind == desc::field_kind::res_tag || field.kind == desc::field_kind::desc_ref || custom
				|| (container && (field.element == desc::field_kind::res_tag || field.element == desc::field_kind::desc_ref));
			// A free JSON field (#1525) is the person's own: the walk over every string checks only the strings that
			// start with an engine scheme (a res:// one strictly, another refused) and leaves the rest alone.
			if (field.free_json) {
				free_json_at.insert(at);
				return;
			}
			if (!tag_field || (custom && holds_plain_text(type, field.key))) return;
			// Inline descs (desc_ref objects) are walked as descs; the values of any other object are all tags.
			const bool inline_descs_allowed = field.kind == desc::field_kind::desc_ref || field.element == desc::field_kind::desc_ref;
			const auto check_tag = [&](const auto& self_tag, const json::value& tag, const std::string& tag_at) -> void {
				if (tag.is_string()) {
					if (tag.as_string().empty()) return;
					if (const std::string problem = strict_tag_problem(view_of(tag.as_string())); !problem.empty()) schema_error(tag_at, problem);
				} else if (tag.is_array()) {
					std::size_t index = 0;
					for (const json::value& element : tag.as_array()) self_tag(self_tag, element, std::format("{}/{}", tag_at, index++));
				} else if (custom ? edt::is_reference_in_custom_field(tag) : edt::is_reference_object(tag)) {
					check_reference(tag, tag_at);
				} else if (tag.is_object() && !inline_descs_allowed) {
					for (const auto& member : tag.as_object()) {
						self_tag(self_tag, member.value(), tag_at + "/" + res::json_pointer_token(std::string_view(member.key().data(), member.key().size())));
					}
				}
			};
			if (field.kind == desc::field_kind::map) {
				// The values of a map are the tags (or inline descs), one by one, never the map itself as one inline desc.
				if (const json::object* entries = held->if_object()) {
					for (const auto& entry : *entries) {
						check_tag(check_tag, entry.value(), at + "/" + res::json_pointer_token(std::string_view(entry.key().data(), entry.key().size())));
					}
				}
				return;
			}
			check_tag(check_tag, *held, at);
		};
		for (const desc::field_schema& field : schema.fields) {
			check_field(field, field.key);
			for (const std::string& alias : field.read_aliases) check_field(field, alias);
		}
	};

	// The type the file says it is: a pipeline_desc has links under /passes, no other type has.
	std::string root_type;
	if (root.is_object()) {
		if (const json::value* declared = root.as_object().if_contains("__type"); declared && declared->is_string()) {
			root_type = std::string(view_of(declared->as_string()));
		}
	}
	// The pipeline's own rules (rnd::check_pipeline_json: its keys, the link keys name/enabled/when, a link's __parent form) and that every
	// link is a typed pass_desc node; what a link holds of a pass is checked by the walk below, as for a standalone pass.
	const auto check_pipeline_links = [&](const json::object& file) {
		for (const rnd::pipeline_problem& problem : rnd::check_pipeline_json(descs, res::tag{ std::string(resource) }, file)) {
			// What the walk or the loop below reports is not asked twice (the rows are counted): the fields of a pass, the form of a link and
			// of its `__type` and `__parent`, the fields of the pipeline itself. A new pipeline has no `passes` yet: it opens, and the window adds them.
			const std::string_view code = problem.code;
			if (code == "pipeline/invalid_pass" || code == "pipeline/invalid_link" || code == "pipeline/invalid_pass_type" || code == "pipeline/missing_parent") continue;
			const bool under_links = problem.json_pointer.starts_with("/passes/");
			if ((code == "pipeline/unknown_field" || code == "pipeline/invalid_value") && !under_links) continue;
			if (!file.contains("passes") && problem.json_pointer == "/passes") continue;
			schema_error(problem.json_pointer, problem.message);
		}
		const json::value* passes = file.if_contains("passes");
		if (!passes || !passes->is_array()) return;
		std::unordered_set<std::string> names;
		const auto check_links = [&](const auto& self, const json::array& links, const std::string& prefix) -> void {
			std::size_t index = 0;
			for (const json::value& link : links) {
				const std::string at = std::format("{}/{}", prefix, index++);
				if (!link.is_object()) {
					schema_error(at, "a pass link must be an object {\"__type\": \"pass_desc\", \"name\": ..., \"__parent\": ...}");
					continue;
				}
				const json::object& node = link.as_object();
				if (node.contains("repeat")) {
					// The group's own form is check_pipeline_json's (above); its passes are links like any other.
					if (const json::value* inner = node.if_contains("passes"); inner && inner->is_array()) self(self, inner->get_array(), at + "/passes");
					continue;
				}
				const json::value* type = node.if_contains("__type");
				if (!type || !type->is_string() || view_of(type->as_string()) != rnd::pass_desc::__type) {
					schema_error(at + "/__type", "a pass link is a `pass_desc` node: `__type` must be \"pass_desc\"");
				}
				const json::value* name = node.if_contains("name");
				if (!name || !name->is_string() || name->as_string().empty()) {
					schema_error(at + "/name", "a pass link needs a `name`: a non-empty string");
				} else if (!names.emplace(view_of(name->as_string())).second) {
					schema_error(at + "/name", std::format("'{}' is the name of another pass link", view_of(name->as_string())));
				}
				if (const json::value* enabled = node.if_contains("enabled"); enabled && !enabled->is_bool()) {
					schema_error(at + "/enabled", "`enabled` must be true or false");
				}
			}
		};
		check_links(check_links, passes->get_array(), "/passes");
	};

	const auto walk = [&](const auto& self, const json::value& value, const std::string& pointer) -> void {
		if (value.is_string()) {
			const std::string_view text = view_of(value.as_string());
			std::string problem = in_free_json(pointer) ? free_json_text_problem(text) : loose_tag_problem(text);
			if (!problem.empty()) {
				schema_error(pointer, std::move(problem));
			}
			return;
		}
		if (value.is_array()) {
			std::size_t index = 0;
			for (const json::value& element : value.as_array()) self(self, element, std::format("{}/{}", pointer, index++));
			return;
		}
		if (!value.is_object()) return;
		const json::object& object = value.as_object();
		// The keys of this object's binary_ref fields: a range is checked whole above, its strings (a hash, a layout) are no
		// tags and the old inline data is megabytes of numbers, so the walk does not go into it.
		std::vector<std::string_view> blob_keys;
		// No schema reads a prefab's component, an override record or a world's content: there the shape tells a reference.
		if (agent && !pointer.empty() && edt::is_guid_reference(object)) {
			check_reference(value, pointer);
			return;
		}
		for (const auto& member : object) {
			const std::string_view key(member.key().data(), member.key().size());
			if (key.starts_with("__") && !is_allowed_header_key(key)) {
				schema_error(pointer + "/" + res::json_pointer_token(key), "a key with \"__\" other than __type, __version, __guid, __id and __parent is not allowed");
			}
		}
		if (const json::value* parent = object.if_contains("__parent")) {
			// The object form is checked by its path as written, like the string.
			std::optional<std::string> written;
			if (parent->is_object() && edt::is_guid_reference(parent->as_object())) checked.has_guid = true;
			if (parent->is_string()) {
				written = std::string(view_of(parent->as_string()));
			} else if (!parent->is_object()) {
				schema_error(pointer + "/__parent", "`__parent` must be a string tag or a {\"guid\", \"path\"} reference");
			} else if (std::string problem = agent ? edt::agent_reference_form_problem(parent->as_object()) : edt::reference_object_problem(parent->as_object());
				!problem.empty()) {
				schema_error(pointer + "/__parent", "`__parent`: " + problem);
			} else {
				written = edt::reference_path_text(parent->as_object());
			}
			if (written) {
				if (std::string problem = strict_tag_problem(*written); !problem.empty()) {
					schema_error(pointer + "/__parent", "`__parent`: " + problem);
				} else if (const edt::agent_level_path named = edt::check_agent_level_path(*written); !named.ok()) {
					schema_error(pointer + "/__parent", "`__parent` must name a desc file of the project: " + named.error);
				} else if (agent && parent->is_object()) {
					if (std::string elsewhere = edt::agent_reference_guid_problem(parent->as_object(), resources); !elsewhere.empty()) {
						schema_error(pointer + "/__parent", "`__parent`: " + elsewhere);
					}
				}
			}
		}
		if (const json::value* type_value = object.if_contains("__type")) {
			if (!type_value->is_string()) {
				add(std::string(res::diagnostic_kind::unknown_type), pointer + "/__type", "`__type` must be a string");
			} else {
				const std::string type(view_of(type_value->as_string()));
				const desc::type_schema* schema = descs.find_schema(type);
				if (!schema) {
					if (!descs.is_registered(type)) {
						add(std::string(res::diagnostic_kind::unknown_type), pointer + "/__type", std::format("no desc type '{}' is registered", type));
					} else {
						// Hand-written descs (level, world, prefab...) have no schema yet: only their shape is checked.
						if (unchecked.insert(type).second) {
							add(std::string(res::diagnostic_kind::schema), pointer + "/__type", std::format("'{}' has no schema: its fields are not checked", type), res::diagnostic_severity::warning);
						}
						if (type == "level_desc") {
							const json::value* worlds = object.if_contains("worlds");
							if (worlds && !worlds->is_array()) schema_error(pointer + "/worlds", "`worlds` must be an array");
							// The walk refuses an odd res:// entry; one without a protocol is a project path to the open-level guard (#966).
							if (worlds && worlds->is_array()) {
								std::size_t index = 0;
								for (const json::value& world : worlds->as_array()) {
									const std::string at = std::format("{}/worlds/{}", pointer, index++);
									const bool by_reference = world.is_object() && !world.as_object().contains("__type");
									const json::value* spelled = by_reference ? world.as_object().if_contains("path") : &world;
									if (!spelled || !spelled->is_string()) continue;
									const std::string_view text = view_of(spelled->as_string());
									if (text.empty() || !loose_tag_problem(text).empty()) continue;
									const std::string problem = edt::check_agent_folder(edt::tag_text_normalized(text)).error;
									if (!problem.empty()) schema_error(by_reference ? at + "/path" : at, "a `worlds` entry must be a path inside the project: " + problem);
								}
							}
							const json::value* level_name = object.if_contains("name");
							if (level_name && !level_name->is_string()) schema_error(pointer + "/name", "`name` must be a string");
						}
					}
				} else {
					// A link of a pipeline is a pass_desc node with the link's own keys (name, enabled, when) the pass schema has not: those are
					// checked by rnd::check_pipeline_json at the root; what is left of the link is a pass_desc, checked as a standalone one is.
					const bool link = is_pipeline_link(root_type, type, pointer);
					bool fits = true;
					if (const json::value* version = object.if_contains("__version")) {
						std::int64_t number = 0;
						if (!desc::json_to_int64(*version, number) || number != descs.current_version(type)) {
							schema_error(pointer + "/__version", std::format("`__version` is written by the editor (now {}): leave it out", descs.current_version(type)));
							fits = false;
						}
					}
					if (std::string problem = geometry_members_problem(type, object); !problem.empty()) {
						schema_error(pointer, std::move(problem));
						fits = false;
					}
					for (const desc::field_schema& field : schema->fields) {
						if (field.kind != desc::field_kind::binary_ref) continue;
						const std::string_view key = std::string_view(field.key).starts_with('/') ? std::string_view(field.key).substr(1) : std::string_view(field.key);
						blob_keys.push_back(key);
						if (const json::value* held = object.if_contains(key)) {
							if (std::string problem = binary_ref_problem(*held); !problem.empty()) {
								schema_error(pointer + "/" + res::json_pointer_token(key), std::move(problem));
							}
						}
					}
					if (fits) {
						json::object patch;
						for (const auto& member : object) {
							const std::string_view key(member.key().data(), member.key().size());
							if (!key.starts_with("__") && std::ranges::find(blob_keys, key) == blob_keys.end() && !(link && is_pipeline_link_key(key))) {
								patch.emplace(member.key(), member.value());
							}
						}
						// The pass loads the shorthands normalized (inputs: ["accum"], a scalar clear_value, blend: "none").
						if (link) patch = rnd::normalize_pass_json(patch);
						const desc::override_failure bad = desc::check_override_object(*schema, patch, nullptr, &descs.schemas());
						if (bad.status != desc::override_status::valid) {
							const std::string expected = desc::override_expectation(*schema, bad, &descs.schemas());
							const std::string owner = desc::override_owner(*schema, bad, &descs.schemas());
							schema_error(pointer + bad.pointer,
								bad.status == desc::override_status::stale ? std::format("'{}' has no such field", owner)
									: std::format("the value does not fit the field of '{}'{}{}", owner, expected.empty() ? "" : ": expected ", expected));
						} else {
							timeline_check timeline = timeline_members_problems(descs, resources, type, object, patch);
							for (scn::timeline_problem& problem : timeline.problems) {
								schema_error(pointer + problem.pointer, std::move(problem.reason));
							}
							if (!timeline.unread.empty()) {
								add(std::string(res::diagnostic_kind::schema), pointer + "/__parent", std::format("the timeline is not checked: {}", timeline.unread),
									res::diagnostic_severity::warning);
							}
							uv_rects_check uv_rects = material_uv_rects_check(descs, resources, type, object, patch);
							if (!uv_rects.problem.empty()) {
								schema_error(pointer + "/sampler_uv_rects", std::move(uv_rects.problem));
							}
							if (!uv_rects.unread.empty()) {
								add(std::string(res::diagnostic_kind::schema), pointer + "/__parent",
									std::format("the uv rects are not checked: {}", uv_rects.unread), res::diagnostic_severity::warning);
							}
						}
						check_tag_fields(check_tag_fields, *schema, type, patch, pointer, 0);
					}
				}
			}
		} else if (pointer.empty()) {
			add(std::string(res::diagnostic_kind::unknown_type), "/__type", "the file must be an object with a `__type`");
		}
		// Inline pixels (#1204) are numbers, a format name and base64, which may begin like a mounted protocol ("res/..."):
		// never a tag, and texture_2d_desc reads them strictly itself.
		const json::value* object_type = object.if_contains("__type");
		const bool texture = object_type && object_type->is_string() && view_of(object_type->as_string()) == "texture_2d_desc";
		for (const auto& member : object) {
			const std::string_view key(member.key().data(), member.key().size());
			if (key.starts_with("__") || std::ranges::find(blob_keys, key) != blob_keys.end()) continue;
			if (texture && key == "pixels") continue;
			self(self, member.value(), pointer + "/" + res::json_pointer_token(key));
		}
	};

	if (!root.is_object()) {
		add(std::string(res::diagnostic_kind::unknown_type), "", "the file must be a JSON object with a `__type`");
		return checked;
	}
	if (root_type == rnd::pipeline_desc::__type) {
		check_pipeline_links(root.as_object());
	}
	walk(walk, root, std::string{});
	return checked;
}

std::vector<edt::registration> edt::register_desc_file_commands(cmd::command_registry& commands, desc_file_deps deps)
{
	auto impl = std::make_shared<desc_commands>(std::move(deps));
	std::vector<registration> out;
	const auto add = [&](std::string id, std::string summary, std::string_view args, std::string_view result, bool mutates,
		bool destructive, cmd::agent_category category, cmd::danger risk, cmd::result (desc_commands::*body)(const cmd::call&) const) {
		cmd::command_desc desc;
		desc.id = std::move(id);
		desc.summary = std::move(summary);
		desc.args_schema = parse_schema(args);
		desc.result_schema = parse_schema(result);
		desc.mutates = mutates;
		desc.destructive = destructive;
		desc.category = category;
		desc.risk = risk;
		desc.invoke = [impl, body](const cmd::call& call) { return ((*impl).*body)(call); };
		if (risk != cmd::danger::none) desc.describe = [impl](const cmd::call& call) { return impl->describe_write(call); };
		registration added = commands.add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};

	constexpr std::string_view version_result = R"json({"type":"object","properties":{
		"version":{"type":"string"},"bytes":{"type":"integer"},
		"warnings":{"type":"array","description":"what could not be checked, e.g. a type without a schema: its fields are written as given","items":{"type":"object"}}},
		"required":["version","bytes","warnings"]})json";
	add("desc.read", "Read a desc file (*.desc) of the project's res/ folder; `version` is what desc.write takes back",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1,"description":"res://materials/a.mat.desc or materials/a.mat.desc: inside the project, *.desc only"}},
			"required":["path"],"additionalProperties":false})json",
		R"json({"type":"object","properties":{
			"text":{"type":"string"},"type":{"type":"string","description":"the file's __type, empty when it has none"},
			"version":{"type":"string"},"bytes":{"type":"integer"}},"required":["text","type","version","bytes"]})json",
		false, false, cmd::agent_category::read, cmd::danger::none, &desc_commands::read);
	add("desc.create", "Create a desc file (*.desc) in the project's res/ folder from a JSON object with a `__type`; never replaces a file. "
			"Every object with a `__type` must fit its schema (unknown fields are refused), else nothing is written and the errors name the JSON pointer. "
			"A reference is a res:// string or a {\"guid\", \"path\"} object (desc.read may show one); a string is enough. "
			"Content with a guid is answered `busy` while the editor's asset index is still being built. "
			"A material_desc is named <name>.mat.desc (another name is refused, naming the one to use) and gets `__parent` res://base_material.desc "
			"when the content names no `__parent`, and then `defines` [\"LIGHTS_ENABLED\"] unless it names its own, as the editor's New Material makes it. "
			"*.geom.desc and *.poly.desc files (and content whose `__type` is geometry_desc or poly_mesh_desc) are refused: mesh data is written only by the editor, "
			"a geometry's vertices living in a binary file next to the desc (EPIC-79); a geometry comes from a model import (file.import_model), "
			"an editable mesh from the editor's mesh editing (no tool)",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1,"description":"res://levels/a.desc or levels/a.desc: inside the project, *.desc only"},
			"desc":{"type":"object","description":"the file's content; the editor writes __version and the header order"}},
			"required":["path","desc"],"additionalProperties":false})json",
		version_result, true, false, cmd::agent_category::scene_edit, cmd::danger::none, &desc_commands::create);
	add("desc.write", "Replace an existing desc file of the project's res/ folder (a person confirms each time). `version` must be the one desc.read gave, "
			"else `stale`; the content is checked against the schemas like desc.create. The file of the open level is refused (`busy`), "
			"and so is content with a guid while the asset index is still being built. "
			"*.geom.desc and *.poly.desc files (and content whose `__type` is geometry_desc or poly_mesh_desc) are refused as in desc.create: mesh data is written "
			"only by the editor, a geometry's vertices living in a binary file next to the desc (EPIC-79); a new geometry comes from a model import (file.import_model)",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1},"version":{"type":"string","minLength":1},
			"desc":{"type":"object","description":"the whole new content"}},
			"required":["path","version","desc"],"additionalProperties":false})json",
		version_result, true, true, cmd::agent_category::scene_edit, cmd::danger::confirm, &desc_commands::write);
	return out;
}

edt::desc_file_read edt::read_desc_file(res::resource_system& resources, const desc::desc_system& descriptions, const desc_file_layout& layout, const res::tag& tag)
{
	desc_file_read out;
	if (tag.protocol() != res::tag::default_protocol()) {
		out.error = std::format("'{}': only res:// files of the project are data documents", tag.view());
		return out;
	}
	const agent_level_path named = check_agent_level_path(tag.view());
	if (!named.ok()) {
		out.error = std::format("'{}': {}", tag.view(), named.error);
		return out;
	}
	desc_file_deps deps{ resources, descriptions };
	deps.top_layer = layout.top_layer;
	deps.layers = layout.layers;
	deps.open_level_files = layout.open_level_files;
	const desc_files files{ std::move(deps) };
	const located_file found = files.locate(named.path);
	if (!found.error.empty()) {
		out.error = found.error;
		return out;
	}
	out.located = true;
	if (!found.found) {
		out.error = std::format("no file '{}'", tag.view());
		out.missing = true;
		// A new file lands in the top layer; it is the open level's only when it has the level's own name.
		out.top_layer = true;
		const level_answer claim = files.names_open_level(named.path);
		out.in_open_level = claim.claim == level_claim::this_file;
		if (out.in_open_level) {
			out.level_refusal = std::format("'res://{}' is a name of the open level (its file or one of its worlds): change the level with the scene commands and save it with file.save", named.path);
		} else if (claim.claim == level_claim::unreadable_entry) {
			out.level_refusal = unreadable_entry_text(claim);
			out.level_unreadable = true;
		}
		return out;
	}
	out.top_layer = files.is_top_layer(found);
	out.engine_layer = !out.top_layer && layout.engine_base && layout.layers && is_engine_layer(layout.layers(), found.layer, layout.engine_base());
	// A person's document: an entry the path rules reject was compared by file, so unreadable_entry is not this file (#966).
	out.in_open_level = files.belongs_to_open_level(found).claim == level_claim::this_file;
	desc_files::read_result read = files.read_fresh(named.path, found, document_size_limit(named.path));
	if (!read.ok()) {
		out.located = false;
		out.error = std::move(read.error);
		return out;
	}
	out.bytes = std::move(read.bytes);
	out.version = edt::code_version_of(out.bytes);
	return out;
}

std::size_t edt::document_size_limit(std::string_view name)
{
	return name.ends_with(".anim.desc") ? res::json_byte_limit(name) : k_desc_file_limit;
}

std::string edt::desc_root_guid(std::span<const std::byte> bytes)
{
	boost::system::error_code ec;
	const json::value parsed = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec);
	if (ec || !parsed.is_object()) return {};
	const json::value* guid = parsed.as_object().if_contains("__guid");
	return guid && guid->is_string() ? std::string(guid->as_string().data(), guid->as_string().size()) : std::string{};
}

int edt::desc_root_version(std::span<const std::byte> bytes)
{
	boost::system::error_code ec;
	const json::value parsed = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec);
	if (ec || !parsed.is_object()) return 0;
	const json::value* version = parsed.as_object().if_contains("__version");
	if (version == nullptr) return 1;
	if (version->is_int64()) {
		const std::int64_t value = version->as_int64();
		return value >= 1 && value <= std::numeric_limits<int>::max() ? static_cast<int>(value) : 0;
	}
	if (version->is_uint64()) {
		const std::uint64_t value = version->as_uint64();
		return value >= 1 && value <= static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ? static_cast<int>(value) : 0;
	}
	return 0;
}
