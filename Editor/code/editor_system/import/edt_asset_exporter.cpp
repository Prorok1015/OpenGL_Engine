#include "edt_asset_exporter.h"
#include "edt_process_decoder.h"
#include "edt_file_menu.h"
#include "edt_mesh_io.h"
#include "edt_model_import_meta.h"
#include "edt_version_notice.h"
#include <snk/common/fs_paths.h>
#include <snk/platform/plt_beneath.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/render/geom/rnd_geometry_files.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_pretty_json.h>
#include <snk/desc/desc_node_id.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string_view>

namespace json = boost::json;

namespace {

// A file that had to be new is there: something made it after the check, and it is left as it is.
std::string appeared_text(const res::tag& tag)
{
	return std::format("'{}' appeared after the check: nothing more was written", tag.view());
}

// Every {guid, path} under `value` as its path alone: an old import's string and the new form name a slot alike.
void paths_for_references(json::value& value, int depth = 0)
{
	if (depth > 128) return;
	if (json::object* object = value.if_object()) {
		if (const json::value* path = object->if_contains("path");
			object->size() == 2 && object->contains("guid") && path && path->is_string()) {
			value = json::value(json::string(path->as_string()));
			return;
		}
		for (auto& member : *object) paths_for_references(member.value(), depth + 1);
	} else if (json::array* array = value.if_array()) {
		for (json::value& item : *array) paths_for_references(item, depth + 1);
	}
}

std::string meta_path_of(const res::tag& file)
{
	return std::string(file.view()) + std::string(res::asset_meta_suffix);
}

// Removes the `.resource` this export made when its file is not written after all.
class sidecar_guard
{
public:
	sidecar_guard(const res::resource_system& res, std::filesystem::path top, std::vector<res::tag>* written)
		: m_res(res), m_top(std::move(top)), m_written(written) {}
	sidecar_guard(const sidecar_guard&) = delete;
	sidecar_guard& operator=(const sidecar_guard&) = delete;

	void arm(const res::tag& file, const res::tag& meta)
	{
		m_file = file;
		m_meta = meta;
		m_meta_path = fs_paths::path_from_utf8(std::string(meta.relative()));
	}

	void file_is_written() { m_meta = res::tag{}; }

	~sidecar_guard()
	{
		if (!m_meta.is_valid() || m_res.exists_in_top(m_file)) return;
		platform::beneath::pinned_root pinned{ m_top };
		if (const std::string error = platform::beneath::remove_beneath(pinned, m_meta_path.parent_path(), m_meta_path.filename(), true);
			!error.empty()) {
			egLOG_WARN("edt/export", "{} is left without its file", m_meta.view());
			return;
		}
		if (m_written) std::erase(*m_written, m_meta);
	}

private:
	const res::resource_system& m_res;
	std::filesystem::path m_top;
	std::vector<res::tag>* m_written;
	res::tag m_file{};
	res::tag m_meta{};
	std::filesystem::path m_meta_path;
};

struct sidecar_read
{
	std::optional<res::asset_id> id;
	// Why a `.resource` that is there gives no ID; empty for one that is not there.
	std::string problem;
};

sidecar_read read_sidecar_id(res::resource_system& res, const res::tag& file)
{
	const res::tag meta{ meta_path_of(file) };
	if (!res.exists(meta)) return {};
	const auto data = res.fetch_data(meta);
	if (!data) return { {}, "the file cannot be read" };
	const std::vector<std::byte>& bytes = data->get();
	if (data->has_error()) return { {}, "the file cannot be read" };
	const res::asset_meta_result read = res::read_asset_meta(
		std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	if (!read) return { {}, read.error.message };
	return { read.meta->guid, {} };
}

// `own` holds the files of this export, whose sidecars the asset database may not have indexed yet.
desc::reference_ids export_ids(const res::resource_system& res, const std::unordered_map<res::tag, res::asset_id>& own)
{
	desc::reference_ids ids;
	ids.id_of = [&res, &own](const res::tag& tag) -> std::optional<res::asset_id> {
		const auto found = own.find(tag);
		if (found == own.end()) return res.asset_id_of(tag);
		// A `.resource` copied with its file: the ID would load the file that holds it, so the reference stays a path.
		if (const std::optional<res::tag> holder = res.asset_path_of(found->second); holder && *holder != tag) return std::nullopt;
		return found->second;
	};
	return ids;
}

// Every string of `value` that names a file of an embedded texture, by its JSON pointer.
void embedded_texture_slots(const json::value& value, const std::string& pointer, std::map<std::string, std::string>& out, int depth = 0)
{
	if (depth > 64) return;
	if (value.is_string()) {
		const std::string_view text(value.as_string().data(), value.as_string().size());
		if (text.find("/__embedded_txm/") != std::string_view::npos) out.emplace(pointer, std::string(text));
	} else if (value.is_object()) {
		for (const auto& member : value.as_object()) {
			embedded_texture_slots(member.value(), pointer + "/" + std::string(member.key()), out, depth + 1);
		}
	} else if (value.is_array()) {
		const json::array& array = value.as_array();
		for (std::size_t i = 0; i < array.size(); ++i) embedded_texture_slots(array[i], pointer + "/" + std::to_string(i), out, depth + 1);
	}
}
	// Written with its binary file (EPIC-79), the desc on one line (#559).
	bool is_geometry_desc(std::string_view path)
	{
		return path.ends_with(".geom.desc");
	}

	// An empty folder is the root of res://.
	std::string folder_prefix(std::string_view target_folder)
	{
		return target_folder.empty() ? std::string{} : std::string(target_folder) + "/";
	}
}

edt::asset_exporter::asset_exporter(res::resource_system& res, const desc::desc_system* descs)
	: m_res(res)
	, m_descs(descs)
{
}

std::unordered_map<res::tag, res::tag> edt::asset_exporter::build_remap(
	const import_result& result,
	const std::string& asset_name,
	const std::string& target_folder) const
{
	std::unordered_map<res::tag, res::tag> remap;
	std::string model_name = result.source_path.stem().string();
	// Every file of an import lies under the folder of its prefab: "<model>/" for an agent's, a folder of the run below
	// "__imports/" for a person's (#987, its name sanitized); the export keeps only what lies below that folder.
	std::string prefix = model_name + "/";
	if (const std::string_view root = result.root_tag.relative(); root.find('/') != std::string_view::npos) {
		const std::string_view folder = root.substr(0, root.rfind('/') + 1);
		if (folder == prefix || folder.starts_with("__imports/")) prefix = std::string(folder);
	}

	for (const auto& mem_tag : result.all_tags) {
		std::string rel = std::string(mem_tag.relative());

		// A person's run folder goes whatever the model's name (#1466): an empty stem leaves it in place otherwise.
		if ((!model_name.empty() || prefix.starts_with("__imports/")) && rel.starts_with(prefix))
			rel = rel.substr(prefix.size());

		// Replace the model name with the asset name where the importer put it: at the start of the file name, followed by a dot
		// (<model>.prefab.desc, <model>.geom.desc). Never inside a folder name or after the first dot: the name is the agent's
		// to choose, and a replacement in "x.raw" or "x.tga" could turn a texture into a file with a model's extension.
		auto replace_stem = [&](std::string& path, const std::string& old_name, const std::string& new_name) {
			if (old_name.empty())
				return;
			const size_t slash = path.rfind('/');
			const size_t file_start = slash == std::string::npos ? 0 : slash + 1;
			if (path.compare(file_start, old_name.size() + 1, old_name + ".") == 0)
				path.replace(file_start, old_name.size(), new_name);
		};

		if (asset_name != model_name)
			replace_stem(rel, model_name, asset_name);

		std::string res_path = folder_prefix(target_folder) + rel;
		res::tag res_tag = res::tag::make(res_path);
		remap[mem_tag] = res_tag;
	}

	return remap;
}

namespace {

void references_below(const json::value& value, std::string_view prefix, std::set<std::string>& out, int depth = 0)
{
	if (depth > 128) return;
	if (value.is_string()) {
		const std::string_view text(value.as_string().data(), value.as_string().size());
		if (text.starts_with(prefix)) out.emplace(text);
	} else if (value.is_object()) {
		for (const auto& member : value.as_object()) references_below(member.value(), prefix, out, depth + 1);
	} else if (value.is_array()) {
		for (const json::value& item : value.as_array()) references_below(item, prefix, out, depth + 1);
	}
}

}

edt::no_longer_made_list edt::asset_exporter::no_longer_made(const std::optional<made_files>& made,
	const std::optional<std::string>& old_prefab, std::string_view target_folder,
	const std::unordered_map<res::tag, res::tag>& remap)
{
	no_longer_made_list out;
	std::set<std::string> targets;
	for (const auto& [from, to] : remap) {
		targets.emplace(to.view());
		if (is_geometry_desc(to.relative())) {
			if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(to)) {
				targets.emplace(binary->view());
			}
		}
	}
	const std::string prefix =
		std::format("{}://{}", res::tag::default_protocol(), folder_prefix(target_folder));
	std::set<std::string> left;
	if (made) {
		for (const auto& [path, sha256] : *made) left.emplace(prefix + path);
	} else if (!old_prefab) {
		out.note = "the earlier prefab could not be read: files it made are not listed";
		return out;
	} else if (target_folder.empty()) {
		out.note = "the files of the earlier import are not known (old record)";
		return out;
	} else {
		json::parse_options opts;
		opts.max_depth = 128;
		boost::system::error_code ec;
		const json::value old = json::parse(*old_prefab, ec, {}, opts);
		if (ec) {
			out.note = "the earlier prefab could not be read: files it made are not listed";
			return out;
		}
		references_below(old, prefix, left);
	}
	for (const std::string& target : targets) left.erase(target);
	out.tags.reserve(left.size());
	for (const std::string& text : left) out.tags.emplace_back(text);
	return out;
}

std::string edt::asset_exporter::folder_problem(std::string_view target_folder)
{
	if (target_folder.empty()) return {};
	if (target_folder.find("://") != std::string_view::npos) {
		return std::format("'{}': write the folder as a path inside res:// (\"assets/tree\"), without a protocol", target_folder);
	}
	if (agent_level_path checked = check_agent_folder(target_folder); !checked.ok()) {
		return std::format("target folder: {}", checked.error);
	}
	return {};
}

std::string edt::asset_exporter::asset_name_problem(std::string_view asset_name)
{
	if (asset_name.empty()) return "enter an asset name";
	if (agent_level_path checked = check_agent_name(asset_name); !checked.ok()) {
		return std::format("asset name: {}", checked.error);
	}
	return {};
}

std::string edt::asset_exporter::destination_problem(const std::unordered_map<res::tag, res::tag>& remap, std::string_view asset_name, std::string_view target_folder)
{
	if (std::string name = asset_name_problem(asset_name); !name.empty()) {
		return name;
	}
	if (std::string folder = folder_problem(target_folder); !folder.empty()) {
		return folder;
	}
	const std::string prefix = folder_prefix(target_folder);
	for (const auto& [from, to] : remap) {
		if (to.protocol() != res::tag::default_protocol() || !to.relative().starts_with(prefix)) {
			return std::format("'{}' would be written outside the folder of the import", to.view());
		}
		// The names inside the folder come from the model file: they are held to the same rules as the folder.
		if (agent_level_path checked = check_agent_folder(to.relative()); !checked.ok()) {
			return std::format("'{}': {}", to.view(), checked.error);
		}
	}
	return {};
}

std::string edt::asset_exporter::remap_problem(const std::unordered_map<res::tag, res::tag>& remap, std::string_view asset_name, std::string_view target_folder)
{
	if (std::string destination = destination_problem(remap, asset_name, target_folder); !destination.empty()) {
		return destination;
	}
	const std::string prefix = folder_prefix(target_folder);
	for (const auto& [from, to] : remap) {
		const std::string_view final_path = to.relative();
		const std::string_view relative = final_path.substr(prefix.size());
		// What lands in the project is what an import makes, under the names the importer would give it, and the remap changed
		// no extension: the adapter reads a file by its extension.
		if (!is_import_resource_name(relative, asset_name)) {
			return std::format("'{}' is not a name an import gives a resource", to.view());
		}
		const std::string_view before = from.relative();
		if (file_extension_lowercase(before) != file_extension_lowercase(final_path)) {
			return std::format("the export would change the extension of '{}'", from.view());
		}
	}
	return {};
}

std::string edt::asset_exporter::export_geometry(const res::tag& from, const res::tag& to, const json::object& desc,
	std::vector<res::tag>* written, bool& wrote, std::vector<res::tag>& on_disk,
	const std::function<void()>& begin_write, bool must_be_new) const
{
	wrote = false;
	on_disk.clear();
	rnd::geometry_file_options options;
	options.topology = rnd::topology_of(desc);
	if (options.topology != rnd::geometry_topology::triangles) {
		// Lines and points have no binary file: their arrays go as they are, on one line (#559), as before EPIC-79.
		const std::string text = json::serialize(desc);
		std::vector<std::byte> bytes(text.size());
		std::memcpy(bytes.data(), text.data(), text.size());
		if (!must_be_new && unchanged_on_disk(to, bytes)) {
			on_disk.push_back(to);
			return {};
		}
		begin_write();
		if (must_be_new) {
			if (const res::file_operation created = m_res.create_in_top_sync(to, bytes); !created) {
				return m_res.exists_in_top(to) ? appeared_text(to) : created.error;
			}
		} else if (!m_res.store_sync(to, bytes)) {
			return std::format("'{}' could not be written (see the log)", to.view());
		}
		if (written) written->push_back(to);
		on_disk.push_back(to);
		wrote = true;
		return {};
	}

	rnd::geometry_desc geometry;
	if (std::string problem = rnd::read_geometry_file(m_res, from, desc, geometry); !problem.empty()) {
		return std::format("'{}' could not be read: {}", from.view(), problem);
	}
	for (const auto& member : desc) {
		options.header[member.key()] = member.value();
	}
	options.bounds = !geometry.bounds.empty();
	// Refused data (an index past the vertices, a position that is not finite, ...) ends the export, naming the check.
	const rnd::geometry_files files = rnd::encode_geometry_files(to, geometry, options);
	if (!files) {
		return std::format("'{}' cannot be written: {}", to.view(), files.error);
	}
	const res::tag binary = *res::desc_binary::binary_tag(to);
	if (!must_be_new && unchanged_on_disk(to, files.desc) && unchanged_on_disk(binary, files.binary)) {
		on_disk = { to, binary };
		return {};
	}

	// An old project's mesh in JSON arrays is converted at this save (owner decision, #1068).
	const bool had_arrays = !must_be_new && mesh::file_holds_geometry_arrays(m_res, to);
	// A failed write names what it left (the staged file, or the desc with it), so whoever takes the export back takes
	// exactly that; a desc never goes without the staged file it needs.
	begin_write();
	if (must_be_new) {
		std::vector<res::tag> left;
		std::string problem = rnd::write_new_geometry_files(m_res, to, geometry, options, &left);
		if (written) written->insert(written->end(), left.begin(), left.end());
		if (!problem.empty()) {
			// What is there and was not left by this write is what appeared.
			for (const res::tag& taken : { binary, to }) {
				if (m_res.exists_in_top(taken) && std::ranges::count(left, taken) == 0) return appeared_text(taken);
			}
			return problem;
		}
	} else if (std::string problem = rnd::write_geometry_files(m_res, to, geometry, options, written);
		!problem.empty()) {
		return problem;
	}
	if (had_arrays) {
		egLOG_WARN("Editor/Save", "{}", geometry_conversion_text(to.view(), binary.view()));
	}
	if (written) {
		written->push_back(to);
		written->push_back(binary);
	}
	on_disk = { to, binary };
	wrote = true;
	return {};
}

std::unordered_set<res::tag> edt::asset_exporter::files_of(const std::unordered_map<res::tag, res::tag>& remap)
{
	std::unordered_set<res::tag> out;
	for (const auto& [from, to] : remap) {
		out.insert(to);
		if (!is_geometry_desc(to.relative())) continue;
		if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(to)) out.insert(*binary);
	}
	return out;
}

bool edt::asset_exporter::unchanged_on_disk(const res::tag& tag, const std::vector<std::byte>& bytes) const
{
	if (!m_res.exists(tag)) return false;
	const auto current = m_res.fetch_data(tag);
	if (!current) return false;
	const std::vector<std::byte>& on_disk = current->get();
	return !current->has_error() && on_disk == bytes;
}

std::vector<std::string> edt::asset_exporter::replaced_embedded_textures(const res::tag& to, const json::value& desc) const
{
	if (!to.relative().ends_with(".mat.desc") || !m_res.exists(to)) return {};
	const auto current = m_res.fetch_data(to);
	if (!current || current->has_error()) return {};
	const std::vector<std::byte>& bytes = current->get();
	json::value old;
	try {
		json::parse_options opts;
		opts.max_depth = 128;
		old = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), {}, opts);
	} catch (const std::exception&) {
		return {};
	}
	paths_for_references(old);
	json::value now_written = desc;
	paths_for_references(now_written);
	std::map<std::string, std::string> before;
	std::map<std::string, std::string> after;
	embedded_texture_slots(old, "", before);
	embedded_texture_slots(now_written, "", after);
	std::vector<std::string> out;
	for (const auto& [slot, name] : before) {
		const auto now = after.find(slot);
		if (now != after.end() && now->second == name) continue;
		out.push_back(std::format("{} {}: {} -> {}", to.view(), slot, name, now == after.end() ? std::string("(none)") : now->second));
	}
	return out;
}

void edt::asset_exporter::remap_json_strings(
	json::value& val,
	const std::unordered_map<res::tag, res::tag>& remap)
{
	if (val.is_string()) {
		std::string s(val.as_string().c_str(), val.as_string().size());
		// Check if this string looks like a memory:// tag
		if (s.starts_with("memory://")) {
			res::tag mem_tag{ s };
			if (auto it = remap.find(mem_tag); it != remap.end()) {
				val = std::string(it->second.view());
			}
		}
	} else if (val.is_object()) {
		for (auto& kv : val.as_object()) {
			remap_json_strings(kv.value(), remap);
		}
	} else if (val.is_array()) {
		for (auto& elem : val.as_array()) {
			remap_json_strings(elem, remap);
		}
	}
}

std::optional<std::vector<std::byte>> edt::asset_exporter::planned_bytes(const res::tag& mem_tag,
	const std::unordered_map<res::tag, res::tag>& remap, std::string& error,
	const std::unordered_map<res::tag, res::asset_id>& ids) const
{
	error.clear();
	const std::string_view rel = mem_tag.relative();
	if (is_geometry_desc(rel)) return std::nullopt;
	auto data_block = m_res.fetch_data(mem_tag);
	if (!data_block) {
		error = std::format("'{}' could not be read", mem_tag.view());
		return std::nullopt;
	}
	const std::vector<std::byte>& bytes = data_block->get();
	if (data_block->has_error()) {
		error = std::format("'{}' could not be read", mem_tag.view());
		return std::nullopt;
	}
	if (rel.find(".desc") == std::string_view::npos) return bytes;
	try {
		json::parse_options opts;
		opts.max_depth = 128;
		const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		json::value val = json::parse(text, {}, opts);
		remap_json_strings(val, remap);
		if (m_descs) {
			m_descs->stamp_tree(val);
			m_descs->write_references_with(val, export_ids(m_res, ids));
		}
		return desc::pretty_json_bytes(val);
	} catch (const res::non_finite_number& e) {
		error = std::format("'{}' cannot be exported: {}", mem_tag.view(), e.what());
		return std::nullopt;
	} catch (const std::exception& e) {
		// Written as they are, its memory:// references would point at nothing once the editor closes.
		error = std::format("'{}' is not valid JSON: {}", mem_tag.view(), e.what());
		return std::nullopt;
	}
}

namespace {

edt::edit_state worse(edt::edit_state a, edt::edit_state b)
{
	const auto rank = [](edt::edit_state state) {
		return state == edt::edit_state::changed ? 2 : state == edt::edit_state::unknown ? 1 : 0;
	};
	return rank(a) >= rank(b) ? a : b;
}

}

namespace {

// Where the import keeps an animated root of the model (#2107).
struct animated_root
{
	// The node below the prefab's root, with the id the importer makes of its name; empty when there is none.
	std::string name;
	// The rest pose is on that node, not on the prefab's root.
	bool posed_below = false;
	json::value rest{};
};

animated_root animated_root_of(const json::value& prefab)
{
	const json::object* root = prefab.if_object();
	const json::value* children = root ? root->if_contains("children") : nullptr;
	if (!children || !children->is_array() || children->as_array().size() != 1) return {};
	const json::object* child = children->as_array().front().if_object();
	const json::value* name = child ? child->if_contains("name") : nullptr;
	const json::value* id = child ? child->if_contains("__id") : nullptr;
	if (!name || !name->is_string() || !id || !id->is_string()) return {};
	const auto is_id_of = [id](std::string_view of_name) {
		return id->as_string() == desc::format_node_id(desc::derive_node_id(std::string(of_name) + "/#animated"));
	};
	// A root of the file without a name is called "root", and its id is made of the empty name.
	if (!is_id_of(name->as_string()) && !(name->as_string() == "root" && is_id_of(""))) return {};
	const bool posed_below = child->contains("transform");
	const json::value* rest = posed_below ? child->if_contains("transform") : root->if_contains("transform");
	return { std::string(name->as_string()), posed_below, rest ? *rest : json::value{} };
}

std::string root_layout_note(const std::filesystem::path& file, const std::vector<std::byte>& planned, bool& moved)
{
	// A skeleton is deeper than Boost.JSON reads by default; the loader's own limit (#2107).
	json::parse_options options;
	options.max_depth = 128;
	std::ifstream in(file, std::ios::binary);
	const std::string before{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	boost::system::error_code ec;
	const json::value was = json::parse(before, ec, {}, options);
	const json::value now = ec ? json::value{}
		: json::parse(std::string_view(reinterpret_cast<const char*>(planned.data()), planned.size()), ec, {}, options);
	if (ec) {
		return "The prefab there cannot be compared with the new one: check the overrides of levels on nodes inside the model.";
	}
	const animated_root had = animated_root_of(was);
	const animated_root has = animated_root_of(now);
	constexpr std::string_view copies = " Your copies of its clips do not follow: check them.";
	moved = had.name.empty() != has.name.empty();
	if (moved) {
		return std::format("This import {} the movement of the model's root in a node '{}' below the prefab's root.{}",
			has.name.empty() ? "no longer puts" : "puts", has.name.empty() ? had.name : has.name, copies);
	}
	if (has.name.empty() || (had.posed_below == has.posed_below && had.rest == has.rest)) return {};
	return std::format("The rest pose of the model's animated root changed.{}", copies);
}

}

edt::reimport_scan edt::asset_exporter::scan_reimport(const std::unordered_map<res::tag, res::tag>& remap,
	const std::filesystem::path& top, std::string_view target_folder, const std::optional<made_files>& made,
	ds::task_context* ctx) const
{
	reimport_scan out;
	const std::string prefix = folder_prefix(target_folder);
	const auto recorded = [&](const res::tag& tag) -> const std::string* {
		const std::string_view rel = tag.relative();
		if (!made || tag.protocol() != res::tag::default_protocol() || !rel.starts_with(prefix)) return nullptr;
		const auto found = made->find(std::string(rel.substr(prefix.size())));
		return found == made->end() ? nullptr : &found->second;
	};
	std::vector<std::pair<res::tag, res::tag>> sorted(remap.begin(), remap.end());
	std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second.view() < b.second.view(); });
	out.files.reserve(sorted.size());
	std::unordered_map<res::tag, res::asset_id> ids;
	for (const auto& [from, to] : sorted) {
		if (const sidecar_read sidecar = read_sidecar_id(m_res, to); sidecar.id) ids.emplace(to, *sidecar.id);
	}
	for (const auto& [from, to] : sorted) {
		if (ctx) ctx->throw_if_stopped();
		reimport_file_check check;
		check.tag = to;
		check.state = edit_state::unchanged;
		std::vector<res::tag> files{ to };
		if (is_geometry_desc(to.relative())) {
			if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(to)) files.push_back(*binary);
		}
		std::string sha256;
		for (const res::tag& file : files) {
			const project_file_hash hash = hash_project_file(top, file);
			if (hash.status == project_file_hash::state::missing) {
				out.seen[file] = {};
				continue;
			}
			if (hash.status != project_file_hash::state::ok) {
				if (out.error.empty()) out.error = hash.error;
				check.exists = true;
				check.state = edit_state::unknown;
				continue;
			}
			out.seen[file] = hash.sha256;
			check.exists = true;
			if (file == to) sha256 = hash.sha256;
			const std::string* was = recorded(file);
			check.state = worse(check.state, !was ? edit_state::unknown
				: *was == hash.sha256 ? edit_state::unchanged : edit_state::changed);
		}
		if (check.exists && !sha256.empty()) {
			std::string why;
			// A geometry pair is written by rnd::write_geometry_files: its bytes are not compared here.
			if (const std::optional<std::vector<std::byte>> planned = planned_bytes(from, remap, why, ids)) {
				check.same_as_new = sha256_hex(*planned) == sha256;
				if (to.relative().ends_with(".prefab.desc")) {
					bool moved = false;
					out.note = root_layout_note(top / fs_paths::path_from_utf8(to.relative()), *planned, moved);
					if (moved) out.moved_root_prefab = *planned;
				}
			}
		}
		if (!check.exists) check.state = edit_state::unchanged;
		out.files.push_back(std::move(check));
	}
	return out;
}

bool edt::asset_exporter::export_to_project(
	const import_result& result,
	const std::unordered_map<res::tag, res::tag>& remap,
	export_progress* progress,
	ds::task_context* ctx,
	std::vector<res::tag>* written,
	bool wait_for_writes,
	const std::function<void(int, int)>& on_file,
	const std::filesystem::path& meta_top,
	bool may_replace_meta,
	const std::unordered_map<res::tag, std::string>* seen,
	bool finish_once_writing,
	const std::vector<std::filesystem::path>& meta_layers,
	const paths_of_guid_fn& paths_of_guid,
	const std::unordered_set<res::tag>* create_only) const
{
	// Process tags in order: leaves first (textures, geometry), then prefab (root) last.
	// root_tag is already known from import_result — no filename guessing needed.
	std::vector<res::tag> ordered_tags;

	for (const auto& tag : result.all_tags) {
		if (tag == result.root_tag)
			continue; // add last
		ordered_tags.push_back(tag);
	}
	if (result.root_tag.is_valid())
		ordered_tags.push_back(result.root_tag);

	if (progress) {
		progress->total.store(static_cast<int>(ordered_tags.size()));
		progress->done.store(0);
	}

	// A file left out would leave a reference to it in the prefab: the export stops there instead of reporting success.
	const auto fail = [progress](std::string why) {
		egLOG_ERROR("edt/export", "{}", why);
		if (progress) {
			progress->error = std::move(why);
			progress->finished.store(true);
		}
		return false;
	};

	// The prefab's `.resource` (#1195) is checked before any file is written: a refusal leaves the project as it was.
	std::optional<model_meta_plan> meta;
	const std::filesystem::path top = meta_top.empty() ? m_res.get_resources_path() : meta_top;
	std::string made_prefix;
	if (!result.source_sha256.empty() && result.root_tag.is_valid()) {
		const auto root = remap.find(result.root_tag);
		if (root == remap.end()) {
			return fail(std::format("'{}' has no place in the project", result.root_tag.view()));
		}
		const model_source_record source =
			model_source_of(fs_paths::utf8_of(result.source_path.filename()), result.source_sha256);
		std::vector<std::filesystem::path> layers = !meta_layers.empty() ? meta_layers
			: meta_top.empty() ? m_res.get_resource_layers() : std::vector<std::filesystem::path>{ meta_top };
		if (layers.empty() || layers.back() != top) layers.push_back(top);
		meta = plan_model_meta(layers, root->second, result.settings, source, may_replace_meta, paths_of_guid);
		if (!meta->ok()) return fail(meta->error);
		const std::string_view prefab = root->second.relative();
		made_prefix = std::string(prefab.substr(0, prefab.rfind('/') + 1));
	}

	// What the export leaves on the disk, for the record of the prefab (#1194).
	made_files made;
	const auto made_key = [&](const res::tag& tag) -> std::optional<std::string> {
		const std::string_view rel = tag.relative();
		if (!meta || tag.protocol() != res::tag::default_protocol() || !rel.starts_with(made_prefix)) {
			return std::nullopt;
		}
		return std::string(rel.substr(made_prefix.size()));
	};
	// A re-import overwrites only bytes its check showed the person.
	const auto changed_since_seen = [&](const res::tag& tag) -> std::string {
		if (!seen) return {};
		const auto was = seen->find(tag);
		if (was == seen->end()) return {};
		const project_file_hash now = hash_project_file(top, tag);
		if (now.status == project_file_hash::state::missing) return {};
		if (now.status == project_file_hash::state::ok && now.sha256 == was->second) return {};
		// Not there when the dialog looked: it was made since.
		if (was->second.empty()) return appeared_text(tag);
		return std::format("{} changed after the dialog looked at it: nothing more was written", tag.view());
	};

	const auto must_be_new = [create_only](const res::tag& tag) { return create_only && create_only->contains(tag); };

	// A reference is written as {guid, path}, so a file another one names has its ID before either is written.
	std::unordered_map<res::tag, res::asset_id> ids;
	std::unordered_set<res::tag> new_sidecars;
	if (m_descs) {
		std::set<std::string> named;
		for (const res::tag& tag : ordered_tags) {
			if (!tag.relative().ends_with(".desc") || !m_res.exists(tag)) continue;
			const auto data = m_res.fetch_data(tag);
			if (!data) continue;
			const std::vector<std::byte>& bytes = data->get();
			if (data->has_error()) continue;
			json::parse_options opts;
			opts.max_depth = 128;
			boost::system::error_code ec;
			const json::value val = json::parse(
				std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec, {}, opts);
			if (!ec) references_below(val, "memory://", named);
		}
		for (const auto& [from, to] : remap) {
			if (from == result.root_tag || !named.contains(std::string(from.view())) || !m_res.exists(from)) continue;
			const sidecar_read sidecar = read_sidecar_id(m_res, to);
			if (!sidecar.problem.empty()) {
				return fail(std::format("'{}' cannot be read ({}): nothing was written; fix or remove it", meta_path_of(to),
					sidecar.problem));
			}
			if (sidecar.id) {
				ids.emplace(to, *sidecar.id);
			} else {
				ids.emplace(to, res::generate_asset_id());
				new_sidecars.insert(to);
			}
		}
	}

	// Once a re-import writes, a stop would leave a half-new asset: it is heeded only before (finish_once_writing).
	bool writing = false;
	const std::function<void()> begin_write = [&writing, progress] {
		writing = true;
		if (progress) progress->writing.store(true);
	};

	int files_done = 0;
	int files_written = 0;
	for (const auto& mem_tag : ordered_tags) {
		if (ctx && !(finish_once_writing && writing)) ctx->throw_if_stopped();
		auto remap_it = remap.find(mem_tag);
		if (remap_it == remap.end()) {
			return fail(std::format("'{}' has no place in the project", mem_tag.view()));
		}

		const res::tag& res_tag = remap_it->second;

		// Before the file: the asset database, seeing it, finds the ID and makes none. A crash in between leaves a
		// `.resource` alone: an import of that name is refused (the name is held), a re-import takes its ID.
		sidecar_guard made_sidecar{ m_res, top, written };
		if (new_sidecars.contains(res_tag)) {
			const res::tag meta_tag{ meta_path_of(res_tag) };
			const res::asset_meta sidecar{ ids.at(res_tag), {}, {}, {} };
			const std::string text = res::write_asset_meta(sidecar);
			begin_write();
			const std::span<const std::byte> data = std::as_bytes(std::span(text));
			if (const res::file_operation created = m_res.create_in_top_sync(meta_tag, { data.begin(), data.end() }); !created) {
				return fail(m_res.exists_in_top(meta_tag) ? appeared_text(meta_tag) : created.error);
			}
			if (written) written->push_back(meta_tag);
			made_sidecar.arm(res_tag, meta_tag);
		}

		if (mem_tag != result.root_tag && !m_res.exists(mem_tag)) {
			egLOG_WARN("edt/export", "'{}' is not in the import (the importer did not find it): left out", mem_tag.view());
			if (progress) {
				progress->skipped.push_back(res_tag);
				progress->done.fetch_add(1);
			}
			continue;
		}

		std::string rel(mem_tag.relative());

		if (is_geometry_desc(rel)) {
			auto data_block = m_res.fetch_data(mem_tag);
			if (!data_block) {
				return fail(std::format("'{}' could not be read", mem_tag.view()));
			}
			auto& bytes = data_block->get();
			if (data_block->has_error()) {
				return fail(std::format("'{}' could not be read", mem_tag.view()));
			}
			json::value val;
			try {
				json::parse_options opts;
				opts.max_depth = 128;
				val = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), {}, opts);
				remap_json_strings(val, remap);
				if (m_descs) {
					m_descs->stamp_tree(val);
					m_descs->write_references_with(val, export_ids(m_res, ids));
				}
			} catch (const std::exception& e) {
				return fail(std::format("'{}' is not valid JSON: {}", mem_tag.view(), e.what()));
			}
			if (!val.is_object()) {
				return fail(std::format("'{}' is not a JSON object", mem_tag.view()));
			}
			if (std::string why = changed_since_seen(res_tag); !why.empty()) return fail(std::move(why));
			if (const std::optional<res::tag> binary = res::desc_binary::binary_tag(res_tag)) {
				if (std::string why = changed_since_seen(*binary); !why.empty()) return fail(std::move(why));
			}
			bool wrote = false;
			std::vector<res::tag> on_disk;
			const std::optional<res::tag> binary = res::desc_binary::binary_tag(res_tag);
			const bool new_pair = must_be_new(res_tag) || (binary && must_be_new(*binary));
			if (std::string problem = export_geometry(mem_tag, res_tag, val.as_object(), written, wrote, on_disk,
				begin_write, new_pair);
				!problem.empty()) {
				return fail(std::move(problem));
			}
			made_sidecar.file_is_written();
			for (const res::tag& file : on_disk) {
				const std::optional<std::string> key = made_key(file);
				if (!key) continue;
				const project_file_hash hash = hash_project_file(top, file);
				if (hash.status == project_file_hash::state::ok) {
					made[*key] = hash.sha256;
				} else {
					egLOG_WARN("edt/export", "{} is not recorded as made by the import: {}", file.view(),
						hash.error.empty() ? std::string("it is not on the disk") : hash.error);
				}
			}
			if (wrote) {
				++files_written;
			} else {
				egLOG_INFO("edt/export", "Unchanged: {}", res_tag.view());
			}
			if (progress) progress->done.fetch_add(1);
			++files_done;
			if (on_file) on_file(files_done, static_cast<int>(ordered_tags.size()));
			egLOG_INFO("edt/export", "Exported: {} → {} (with its binary file)", mem_tag.view(), res_tag.view());
			continue;
		}

		std::string unreadable;
		std::optional<std::vector<std::byte>> planned = planned_bytes(mem_tag, remap, unreadable, ids);
		if (!planned) return fail(std::move(unreadable));
		const std::vector<std::byte>& output_bytes = *planned;
		if (res_tag.relative().ends_with(".mat.desc")) {
			json::parse_options opts;
			opts.max_depth = 128;
			boost::system::error_code ec;
			const std::string_view text(reinterpret_cast<const char*>(output_bytes.data()), output_bytes.size());
			const json::value val = json::parse(text, ec, {}, opts);
			for (std::string& line : ec ? std::vector<std::string>{} : replaced_embedded_textures(res_tag, val)) {
				egLOG_WARN("edt/export", "the material slot {} now names another embedded texture; the old file stays "
					"in the project (point other references at the new one, then remove the old with "
					"asset.delete)", line);
				if (progress) progress->replaced_textures.push_back(std::move(line));
			}
		}
		if (std::string why = changed_since_seen(res_tag); !why.empty()) return fail(std::move(why));
		if (const std::optional<std::string> key = made_key(res_tag)) made[*key] = sha256_hex(output_bytes);

		// A new sidecar goes before the prefab, so the database adopts its guid; one being replaced already holds the
		// guid, so it follows the prefab it describes (re-import, #1194).
		const bool with_meta = meta && mem_tag == result.root_tag;
		const bool meta_first = with_meta && !meta->before.has_value();
		if (with_meta) {
			if (std::string why = set_made(*meta, made); !why.empty()) {
				egLOG_WARN("edt/export", "{} records no files of the import: {}", meta->tag.view(), why);
			}
		}
		if (meta_first) {
			begin_write();
			if (std::string error = write_model_meta(top, *meta); !error.empty()) return fail(std::move(error));
			if (written) written->push_back(meta->tag);
		}
		const auto prefab_failed = [&](std::string why) {
			if (meta_first) {
				if (std::string left = take_back_model_meta(top, *meta); !left.empty()) {
					why += "; " + left;
				} else if (written && !written->empty() && written->back() == meta->tag) {
					written->pop_back();
				}
			}
			return fail(std::move(why));
		};

		const bool new_file = must_be_new(res_tag);
		if (!new_file && unchanged_on_disk(res_tag, output_bytes)) {
			egLOG_INFO("edt/export", "Unchanged: {}", res_tag.view());
		} else {
			// Write via VFS — store() handles disk write + mark_written to suppress file_watcher.
			begin_write();
			if (new_file) {
				if (const res::file_operation created = m_res.create_in_top_sync(res_tag, output_bytes); !created) {
					return prefab_failed(m_res.exists_in_top(res_tag) ? appeared_text(res_tag) : created.error);
				}
			} else if (wait_for_writes) {
				if (!m_res.store_sync(res_tag, output_bytes)) {
					return prefab_failed(std::format("'{}' could not be written (see the log)", res_tag.view()));
				}
			} else {
				m_res.store(res_tag, output_bytes);
			}
			if (written) written->push_back(res_tag);
			++files_written;
		}

		made_sidecar.file_is_written();

		// A replaced sidecar that would come out as it is (an unchanged re-import) is left alone.
		if (with_meta && !meta_first && meta->text != *meta->before) {
			begin_write();
			if (std::string error = write_model_meta(top, *meta); !error.empty()) {
				return fail(std::format("{}; the prefab is written, its .resource still records the earlier "
					"settings", error));
			}
			if (written) written->push_back(meta->tag);
		}

		if (progress) progress->done.fetch_add(1);
		++files_done;
		if (on_file) on_file(files_done, static_cast<int>(ordered_tags.size()));

		egLOG_INFO("edt/export", "Exported: {} → {}", mem_tag.view(), res_tag.view());
	}

	// Store the exported root tag
	if (progress) {
		if (auto it = remap.find(result.root_tag); it != remap.end())
			progress->exported_tag = it->second;
		progress->success.store(true);
		progress->finished.store(true);
	}

	egLOG_INFO("edt/export", "Export complete: {} files written, {} unchanged", files_written, files_done - files_written);
	return true;
}
