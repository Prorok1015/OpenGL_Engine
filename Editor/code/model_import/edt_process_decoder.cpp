#include "edt_process_decoder.h"
#include "edt_tag_text.h"
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/command/cmd_base64.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/desc/desc_system.h>
#include <snk/platform/plt_app_container_setup.h>
#include <snk/platform/plt_process.h>
#include <snk/render/geom/rnd_geometry_files.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_image_format.h>
#include <snk/resource/res_image_header.h>
#include <snk/resource/res_json_body.h>
#include <snk/resource/res_path_sanitize.h>
#include <boost/json/parse_options.hpp>
#include <boost/json/stream_parser.hpp>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <initializer_list>

namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t k_mib = 1024ull * 1024ull;
constexpr std::size_t k_max_error_bytes = 300;

// What the child says about itself goes to an agent and into a log: cut on a code point boundary, and escaped like the
// rest of what it prints (control characters, bidi marks, separators).
std::string cleaned(std::string_view text)
{
	std::string_view cut = text.substr(0, k_max_error_bytes);
	if (cut.size() < text.size()) {
		while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.remove_suffix(1);
		if (!cut.empty() && static_cast<unsigned char>(cut.back()) >= 0xC0) cut.remove_suffix(1);
	}
	const std::string out = edt::decode_log_text(cut);
	if (out == "std::bad_alloc") return "the decoder ran out of memory";
	return out;
}

edt::model_file_scan failed_scan(std::string error)
{
	edt::model_file_scan scan;
	scan.error = std::move(error);
	return scan;
}

std::string shown_name(const fs::path& path)
{
	return text_escape::escaped_text(fs_paths::utf8_of(path.filename()), 256);
}

std::string too_many_names(std::string_view name)
{
	return std::format("the model names '{}' in more than {} ways ({})", text_escape::escaped_text(name, 256), edt::k_max_names_per_file, edt::k_step_side_files);
}

const boost::json::string* string_of(const boost::json::object& object, const char* key)
{
	const boost::json::value* value = object.if_contains(key);
	return value != nullptr && value->is_string() ? &value->as_string() : nullptr;
}

// A decoder that ran without all of its sandbox: one WARN per editor run. What it says comes from the child's status line,
// written before it read the request (decoder_sandbox_status), never from its answer.
void warn_once_without_sandbox(const edt::decoder_sandbox_status& sandbox)
{
	const std::string warning = edt::decoder_sandbox_warning(sandbox);
	if (warning.empty()) return;
	static std::once_flag once;
	std::call_once(once, [&] { egLOG_WARN("edt/decoder", "{}", warning); });
}

} // namespace

std::vector<edt::provided_entry> edt::provided_entries(const std::vector<provided_file>& files, std::uintmax_t max_total_bytes,
	std::vector<bundle_blob>& blobs)
{
	std::vector<provided_entry> entries;
	entries.reserve(files.size());
	std::unordered_map<const std::vector<std::byte>*, std::uint32_t> blob_of;
	std::vector<std::size_t> names_of;
	std::uintmax_t total = 0;
	for (const provided_file& file : files) {
		provided_entry entry{ file.name, file.relative, file.kind, file.bytes != nullptr };
		if (file.bytes) {
			const auto [found, added] = blob_of.try_emplace(file.bytes.get(), static_cast<std::uint32_t>(blob_of.size()));
			if (added) {
				total += file.bytes->size();
				if (total > max_total_bytes) {
					throw std::runtime_error(std::format("the side files exceed {} in total ({})", limit_text(max_total_bytes), k_step_side_files));
				}
				names_of.push_back(0);
			}
			entry.blob = found->second;
			if (++names_of[entry.blob] > k_max_names_per_file) throw std::runtime_error(too_many_names(file.relative));
		}
		entries.push_back(std::move(entry));
	}
	blobs.reserve(blobs.size() + blob_of.size());
	std::vector<const std::vector<std::byte>*> in_order(blob_of.size(), nullptr);
	for (const auto& [bytes, index] : blob_of) in_order[index] = bytes;
	for (std::size_t i = 0; i < in_order.size(); ++i) blobs.push_back({ provided_blob_tag(i), *in_order[i] });
	return entries;
}

edt::model_file_scan edt::broker_scan(const import_source& source, const std::function<scan_requests(const std::vector<provided_file>&)>& run_round,
	ds::task_context* task)
{
	const bool has_deadline = source.deadline != std::chrono::steady_clock::time_point{};
	const auto past_deadline = [&] { return has_deadline && std::chrono::steady_clock::now() >= source.deadline; };
	const std::string too_long = time_limit_refusal("reading the model", source.time_limit);

	// One access for every round: what the model may read, and how much, is counted over the whole scan.
	model_file_access access(source.path, source.limits, nullptr, source.boundary, source.on_disk, source.may_read,
		source.read_file);
	std::vector<provided_file> provided;
	std::set<std::pair<std::string, model_file_kind>> asked;
	// One shared_ptr per side file: each name of it carries the same bytes, so the request holds them once.
	std::map<fs::path, std::shared_ptr<const std::vector<std::byte>>> side_bytes;
	std::map<fs::path, std::size_t> side_names;
	for (int round_index = 0;; ++round_index) {
		if (past_deadline()) return failed_scan(too_long);
		scan_requests answer = run_round(provided);
		if (!answer.error.empty()) return failed_scan(std::move(answer.error));

		bool new_side_file = false;
		for (const requested_file& wanted : answer.requested) {
			// Asked again in a later round (the child reports every name it was not given): already answered.
			if (!asked.emplace(wanted.name, wanted.kind).second) continue;
			const resolved_reference resolved = access.resolve(wanted.name, wanted.kind);
			if (!resolved.error.empty()) {
				// The parser also asks for names of its own: Assimp's OBJ loader, missing the .mtl, falls back to one built
				// from the model's path. A side file the rule refuses is missing to the child, like one not on the disk;
				// a limit, a file that cannot be trusted, and any name of a model that is no file on the disk (#925) fail.
				const bool missing_by_rule = resolved.refusal == refusal_kind::rule && source.on_disk && wanted.kind == model_file_kind::side_file;
				if (!missing_by_rule) return failed_scan(resolved.error);
				egLOG_WARN("edt/decoder", "{}: the side-file rule refuses it, so the model is read without it", resolved.error);
				new_side_file = true;
				provided.push_back({ wanted.name, {}, model_file_kind::side_file, nullptr });
				continue;
			}
			if (past_deadline()) return failed_scan(too_long);
			try {
				// A texture changes nothing in the parse: the editor only reads and hashes it for the import.
				if (wanted.kind == model_file_kind::texture) {
					access.hash_listed(resolved);
					continue;
				}
				new_side_file = true;
				provided_file file{ wanted.name, {}, model_file_kind::side_file, nullptr };
				if (resolved.found()) {
					file.relative = access.relative_name(resolved);
					if (++side_names[resolved.path] > k_max_names_per_file) return failed_scan(too_many_names(file.relative));
					std::shared_ptr<const std::vector<std::byte>>& bytes = side_bytes[resolved.path];
					if (!bytes) {
						std::optional<std::vector<std::byte>> read = access.read(resolved);
						if (!read) return failed_scan(std::format("'{}' cannot be read", shown_name(resolved.path)));
						bytes = std::make_shared<const std::vector<std::byte>>(std::move(*read));
					}
					file.bytes = bytes;
				}
				provided.push_back(std::move(file));
			} catch (const std::runtime_error& e) {
				// Not an image, changed while it was read, over the budget.
				return failed_scan(e.what());
			}
		}
		if (!new_side_file) break;
		if (round_index + 1 == k_max_scan_rounds) return failed_scan(std::format("the model asks for its files in more than {} rounds ({})", k_max_scan_rounds, k_step_side_files));
		if (task != nullptr) task->throw_if_stopped();
	}
	model_file_scan out;
	out.files = access.files();
	out.total_bytes = access.listed_bytes();
	return out;
}

std::optional<edt::scan_requests> edt::accept_scan_answer(const decode_bundle& bundle, std::string& problem)
{
	const boost::json::object& manifest = bundle.manifest;
	const boost::json::string* kind = string_of(manifest, "kind");
	if (kind == nullptr || *kind != "scan") {
		problem = "the answer is not the answer to a scan";
		return std::nullopt;
	}
	if (!bundle.blobs.empty()) {
		problem = "a scan came with resources";
		return std::nullopt;
	}
	if (const boost::json::string* error = string_of(manifest, "error")) {
		scan_requests failed;
		failed.error = cleaned(*error);
		if (failed.error.empty()) failed.error = "the model could not be read";
		return failed;
	}
	const boost::json::value* list = manifest.if_contains("requests");
	if (list == nullptr) {
		problem = "the answer to a scan holds no requests";
		return std::nullopt;
	}
	if (list->is_array() && list->as_array().size() > k_max_scan_requests) {
		problem = std::format("the scan asks for more than {} files ({})", k_max_scan_requests, k_step_decoder_answer);
		return std::nullopt;
	}
	std::optional<scan_requests> scan = scan_requests_from_json(manifest);
	if (!scan || !scan->error.empty()) {
		problem = "the answer to a scan cannot be read";
		return std::nullopt;
	}
	for (const requested_file& file : scan->requested) {
		const bool readable = !file.name.empty() && file.name.size() <= k_max_scan_request_name_bytes
			&& std::none_of(file.name.begin(), file.name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
		if (!readable) {
			problem = "the scan asks for a file by a name that cannot be one";
			return std::nullopt;
		}
	}
	return scan;
}

namespace {

// The tags a model import makes below its folder, by what they hold; anything else is refused. In particular no model
// file (.fbx, .glb, .gltf, .obj and the rest the importer's adapter reads) can come back as a resource: the exporter copies
// every resource into the project, and a model there is parsed inside the editor when something refers to it.
// geom_bin: the binary file of the geometry (EPIC-79, #1068 PR3b), decoded and checked as the loader reads it.
enum class blob_kind { desc, image, embedded_raw, embedded_image, geom_bin };

std::string lower(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return text;
}

bool ends_with_text(std::string_view text, std::string_view suffix)
{
	return text.size() > suffix.size() && lower(std::string(text.substr(text.size() - suffix.size()))) == suffix;
}

std::string_view extension_of(std::string_view name)
{
	const std::size_t dot = name.rfind('.');
	return dot == std::string_view::npos ? std::string_view{} : name.substr(dot + 1);
}

// An embedded texture is named only by its place in the model (#1206): "<stem>.texture_<index>" and .txm.desc, .raw or
// .pct, the index in decimal without leading zeros and below the import's limit (it stores no other).
std::optional<blob_kind> embedded_kind(std::string_view name, std::string_view stem)
{
	const std::string head = std::string(stem) + ".texture_";
	if (!name.starts_with(head)) return std::nullopt;
	name.remove_prefix(head.size());
	std::size_t digits = 0;
	while (digits < name.size() && name[digits] >= '0' && name[digits] <= '9') ++digits;
	if (digits == 0 || (digits > 1 && name[0] == '0')) return std::nullopt;
	std::size_t index = 0;
	const auto [end, error] = std::from_chars(name.data(), name.data() + digits, index);
	if (error != std::errc{} || end != name.data() + digits || index >= res::image_format::max_embedded_textures) return std::nullopt;
	const std::string_view rest = name.substr(digits);
	if (rest == ".txm.desc") return blob_kind::desc;
	if (rest == ".raw") return blob_kind::embedded_raw;
	if (rest == ".pct") return blob_kind::embedded_image;
	return std::nullopt;
}

constexpr std::string_view k_clip_timeline_suffix = ".anim.desc";

// The timeline of an animation clip (#1474) as mdl_import names it: "<stem>.<clip>.anim.desc" beside the prefab, the clip
// part only of [A-Za-z0-9_-], the file name within the importer's limit.
bool is_clip_timeline_name(std::string_view relative, std::string_view stem)
{
	constexpr std::string_view suffix = k_clip_timeline_suffix;
	// Before the cuts: a stem that ends like the suffix ("m.anim") would make them overlap.
	if (relative.size() < stem.size() + 2 + suffix.size() || relative.size() > res::max_sanitized_part_length) return false;
	if (!relative.starts_with(stem) || !relative.ends_with(suffix)) return false;
	relative.remove_prefix(stem.size());
	relative.remove_suffix(suffix.size());
	if (relative.size() < 2 || relative.front() != '.') return false;
	relative.remove_prefix(1);
	return std::ranges::all_of(relative, [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
	});
}

std::optional<blob_kind> classify(std::string_view relative, std::string_view stem)
{
	if (relative == std::string(stem) + ".prefab.desc" || relative == std::string(stem) + ".geom.desc") return blob_kind::desc;
	if (relative == std::string(stem) + ".geom.bin") return blob_kind::geom_bin;
	if (is_clip_timeline_name(relative, stem)) return blob_kind::desc;
	const auto in_folder = [&relative](std::string_view folder) { return relative.starts_with(folder) && relative.size() > folder.size(); };
	if (in_folder("materials/")) {
		return ends_with_text(relative, ".mat.desc") ? std::optional(blob_kind::desc) : std::nullopt;
	}
	if (in_folder("textures/")) {
		if (ends_with_text(relative, ".txm.desc")) return blob_kind::desc;
		const std::string extension = lower(std::string(extension_of(relative)));
		if (extension == "png" || extension == "jpg" || extension == "jpeg" || extension == "tga" || extension == "bmp") return blob_kind::image;
		return std::nullopt;
	}
	if (in_folder("__embedded_txm/")) return embedded_kind(relative.substr(std::string_view("__embedded_txm/").size()), stem);
	return std::nullopt;
}

bool starts_with_bytes(const std::vector<std::byte>& bytes, std::initializer_list<unsigned> head)
{
	if (bytes.size() < head.size()) return false;
	std::size_t i = 0;
	for (const unsigned expected : head) {
		if (std::to_integer<unsigned>(bytes[i++]) != expected) return false;
	}
	return true;
}

bool is_png(const std::vector<std::byte>& bytes) { return starts_with_bytes(bytes, { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A }); }
bool is_jpeg(const std::vector<std::byte>& bytes) { return starts_with_bytes(bytes, { 0xFF, 0xD8, 0xFF }); }
bool is_bmp(const std::vector<std::byte>& bytes) { return starts_with_bytes(bytes, { 'B', 'M' }); }

// The importer writes a .raw of RGBA pixels and nothing else: its header, then exactly the pixels it names.
bool embedded_raw_matches(const std::vector<std::byte>& bytes)
{
	if (bytes.size() < res::image_format::raw_header_size) return false;
	res::image_format::raw_header header;
	std::memcpy(&header, bytes.data(), res::image_format::raw_header_size);
	if (header.channels != 4 || header.size.x <= 0 || header.size.y <= 0) return false;
	if (header.size.x > res::image_format::max_picture_side || header.size.y > res::image_format::max_picture_side) return false;
	const std::uint64_t pixels = std::uint64_t(header.size.x) * std::uint64_t(header.size.y) * 4;
	return pixels <= res::image_format::max_picture_decoded_bytes && bytes.size() - res::image_format::raw_header_size == pixels;
}

// A picture the pct adapter decodes, of a size it takes, by its header alone (the editor decodes nothing it was handed).
bool embedded_picture_matches(const std::vector<std::byte>& bytes)
{
	const std::optional<res::image_header::picture_size> size = res::image_header::read_picture_size(bytes);
	if (!size) return false;
	const std::uint64_t side = res::image_format::max_picture_side;
	return size->width <= side && size->height <= side
		&& std::uint64_t{ size->width } * size->height * 4 <= res::image_format::max_picture_decoded_bytes;
}

// What the exporter will copy under this name must be what the name says.
bool content_matches(blob_kind kind, std::string_view relative, const std::vector<std::byte>& bytes)
{
	switch (kind) {
	case blob_kind::desc: return true;	// checked as JSON by the caller
	case blob_kind::geom_bin: return true;	// decoded with its desc by geometry_problem
	case blob_kind::image: {
		const std::string extension = lower(std::string(extension_of(relative)));
		if (extension == "png") return is_png(bytes);
		if (extension == "jpg" || extension == "jpeg") return is_jpeg(bytes);
		if (extension == "bmp") return is_bmp(bytes);
		return bytes.size() >= 18;	// .tga has no magic: its header is 18 bytes
	}
	case blob_kind::embedded_raw: return embedded_raw_matches(bytes);
	case blob_kind::embedded_image: return embedded_picture_matches(bytes);
	}
	return false;
}

// What a desc of an import may point at: the base descs and the shader the importer names, and the resources of this very
// bundle. Every other string that reads as a tag (a protocol, or a "://" in it) is refused, so a desc cannot send hot
// reload, the exporter or an agent's node.get to edt://, user://, cache://, engine://, code:// or a file of the project.
const std::unordered_set<std::string_view> k_res_references = {
	"res://base_geometry.desc", "res://base_material.desc", "res://base_texture.desc", "res://shaders/mix_opaque_trans_scene.shader.desc" };
const std::unordered_set<std::string_view> k_parent_references = { "res://base_geometry.desc", "res://base_material.desc", "res://base_texture.desc" };
// No __guid: the ID of an imported file is the .resource the editor gives it (EPIC-57, #772).
const std::unordered_set<std::string_view> k_header_keys = { "__type", "__version", "__id", "__parent" };

// Read as res::tag reads it (edt_tag_text.h, the same functions the desc files an agent writes are checked with): "res:\\x\\y.fbx"
// is the tag res://x/y.fbx. Stricter than res::tag: any "://", and a text that only begins like a protocol ("user/x"), in
// any letter case, count too.
bool reads_as_tag(std::string_view text)
{
	const std::string normal = edt::tag_text_normalized(text);
	if (normal.find("://") != std::string::npos) return true;
	const std::string prefix = lower(std::string(edt::protocol_like_prefix(normal)));
	return prefix == "res" || edt::is_other_tag_protocol(prefix);
}

// A name that is one file on Windows or cannot be made there (a trailing dot or space, a device name, the characters
// Windows refuses), so two resources of an import cannot collide there and none is a device.
bool windows_segment_problem(std::string_view segment)
{
	if (segment.empty() || segment.back() == '.' || segment.back() == ' ') return true;
	if (segment.find_first_of("<>\"|?*") != std::string_view::npos) return true;
	const std::string stem = lower(std::string(segment.substr(0, segment.find('.'))));
	if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return true;
	return stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '1' && stem[3] <= '9';
}

bool windows_path_problem(std::string_view path)
{
	while (!path.empty()) {
		const std::size_t slash = path.find('/');
		if (windows_segment_problem(path.substr(0, slash))) return true;
		if (slash == std::string_view::npos) break;
		path.remove_prefix(slash + 1);
	}
	return false;
}

std::optional<std::uint64_t> pixel_side(const boost::json::value* value)
{
	if (value == nullptr) return std::nullopt;
	std::uint64_t side = 0;
	if (value->is_int64() && value->as_int64() > 0) side = static_cast<std::uint64_t>(value->as_int64());
	else if (value->is_uint64()) side = value->as_uint64();
	if (side == 0 || side > res::image_format::max_inline_pixel_side) return std::nullopt;
	return side;
}

// The inline pixels of a texture desc (#1204) as texture_2d_desc reads them: {width, height, format, base64} and nothing
// else, the base64 canonical and exactly the pixels. Their text is data, never a tag, so it is not read as one.
std::string pixels_problem(const boost::json::value& value)
{
	const std::string problem = "a desc of the import has inline pixels that are not {width, height, format, base64} of at most "
		+ std::to_string(res::image_format::max_inline_pixel_bytes) + " bytes";
	if (!value.is_object()) return problem;
	const boost::json::object& pixels = value.as_object();
	if (pixels.size() != 4) return problem;
	const std::optional<std::uint64_t> width = pixel_side(pixels.if_contains("width"));
	const std::optional<std::uint64_t> height = pixel_side(pixels.if_contains("height"));
	const boost::json::value* format = pixels.if_contains("format");
	const boost::json::value* text = pixels.if_contains("base64");
	if (!width || !height || format == nullptr || !format->is_string() || text == nullptr || !text->is_string()) return problem;
	std::uint64_t channels = 0;
	if (format->as_string() == "R8") channels = 1;
	else if (format->as_string() == "RGB8") channels = 3;
	else if (format->as_string() == "RGBA8") channels = 4;
	else return problem;
	const std::uint64_t bytes = *width * *height * channels;
	const std::string_view encoded(text->as_string().data(), text->as_string().size());
	if (bytes > res::image_format::max_inline_pixel_bytes || encoded.size() != (bytes + 2) / 3 * 4) return problem;
	const std::optional<std::vector<std::byte>> decoded = cmd::base64::decode(encoded);
	if (!decoded || decoded->size() != bytes || cmd::base64::encode(*decoded) != encoded) return problem;
	return {};
}

std::string json_problem(const boost::json::value& value, const std::unordered_set<std::string>& bundle_tags, std::size_t depth = 0)
{
	if (depth > 64) return "a desc of the import is nested too deep";
	if (value.is_string()) {
		const std::string_view text(value.as_string().data(), value.as_string().size());
		if (reads_as_tag(text) && !bundle_tags.contains(std::string(text)) && !k_res_references.contains(text)) {
			return "a desc of the import refers to '" + cleaned(text) + "', which is neither a resource of the import nor a base resource";
		}
		return {};
	}
	if (value.is_array()) {
		for (const boost::json::value& element : value.as_array()) {
			if (std::string why = json_problem(element, bundle_tags, depth + 1); !why.empty()) return why;
		}
		return {};
	}
	if (!value.is_object()) return {};
	for (const auto& member : value.as_object()) {
		const std::string_view key(member.key().data(), member.key().size());
		if (key == "__guid") return "a desc of the import has the key '__guid': the editor gives each imported file its ID (.resource)";
		if (key.starts_with("__") && !k_header_keys.contains(key)) return "a desc of the import has the key '" + cleaned(key) + "'";
		if (reads_as_tag(key) && !bundle_tags.contains(std::string(key)) && !k_res_references.contains(key)) {
			return "a desc of the import has the key '" + cleaned(key) + "', which reads as a tag";
		}
		if (depth == 0 && key == "pixels") {
			if (std::string why = pixels_problem(member.value()); !why.empty()) return why;
			continue;
		}
		if (key == "__parent") {
			const boost::json::value& parent = member.value();
			const std::string_view text = parent.is_string() ? std::string_view(parent.as_string().data(), parent.as_string().size()) : std::string_view{};
			if (!k_parent_references.contains(text)) return "a desc of the import has a __parent that is not a base resource";
		}
		if (std::string why = json_problem(member.value(), bundle_tags, depth + 1); !why.empty()) return why;
	}
	return {};
}

// A desc of the bundle as JSON, within the depth the checks allow; nullopt when it is not valid JSON within it.
std::optional<boost::json::value> parse_desc_blob(const edt::bundle_blob& blob)
{
	boost::json::parse_options options;
	options.max_depth = 64;
	boost::json::stream_parser parser(boost::json::storage_ptr{}, options);
	boost::system::error_code error;
	parser.write(reinterpret_cast<const char*>(blob.bytes.data()), blob.bytes.size(), error);
	if (!error) parser.finish(error);
	if (error) return std::nullopt;
	return parser.release();
}

std::string desc_blob_problem(const edt::bundle_blob& blob, const std::unordered_set<std::string>& bundle_tags)
{
	const std::optional<boost::json::value> value = parse_desc_blob(blob);
	if (!value) return "a desc of the import is not valid JSON within the limits";
	if (!value->is_object()) return "a desc of the import is not a JSON object";
	return json_problem(*value, bundle_tags);
}

const edt::bundle_blob* blob_named(const edt::decode_bundle& bundle, std::string_view tag)
{
	for (const edt::bundle_blob& blob : bundle.blobs) {
		if (blob.tag == tag) return &blob;
	}
	return nullptr;
}

// The geometry of an import (#1068 PR3b): its desc and, for triangles, its binary file are decoded here exactly as the
// loader decodes them (desc_binary::parse: header, layouts, ranges inside the file and apart; every SHA-256 computed here;
// then the loader's data checks). Triangles always come as the pair, lines and points (and a model without meshes) as
// arrays. With `rewritten`, a pair is encoded again by the editor's own writer from the decoded data: no offset, hash or
// header field of the child's is stored.
std::string geometry_problem(const edt::decode_bundle& bundle, const res::tag& geom_tag, std::string_view binary_tag,
	rnd::geometry_files* rewritten)
{
	const edt::bundle_blob* desc_blob = blob_named(bundle, geom_tag.view());
	if (desc_blob == nullptr) return "the geometry desc did not come with the answer";
	const edt::bundle_blob* binary_blob = blob_named(bundle, binary_tag);

	boost::json::parse_options options;
	options.max_depth = 64;
	boost::json::stream_parser parser(boost::json::storage_ptr{}, options);
	boost::system::error_code error;
	parser.write(reinterpret_cast<const char*>(desc_blob->bytes.data()), desc_blob->bytes.size(), error);
	if (!error) parser.finish(error);
	if (error) return "the geometry desc is not valid JSON within the limits";
	const boost::json::value value = parser.release();
	if (!value.is_object()) return "the geometry desc is not a JSON object";
	const boost::json::object& desc = value.as_object();

	// Ranges are objects ({offset, size, sha256, layout}); a desc without "vertices" holds no data (a model without meshes).
	const auto is_range = [&desc](std::string_view key) {
		const boost::json::value* found = desc.if_contains(key);
		return found != nullptr && found->is_object();
	};
	const bool ranges = is_range("vertices") || is_range("indices");
	const rnd::geometry_topology topology = rnd::topology_of(desc);
	const auto holds = [&desc](std::string_view key) {
		const boost::json::value* found = desc.if_contains(key);
		return found != nullptr && (!found->is_array() || !found->as_array().empty());
	};
	const bool lines_or_points = topology == rnd::geometry_topology::lines || topology == rnd::geometry_topology::points;
	if (!ranges) {
		if (binary_blob != nullptr) return "a binary file came with a geometry that does not refer to one";
		// Arrays are only lines or points named as such: triangles, a mixed or unknown topology would be stored as the
		// child wrote them.
		if (!holds("vertices") && !holds("indices")) {
			return {};	// no data (a model without meshes): the loader takes the layout from its parent
		}
		if (!lines_or_points) {
			return "a geometry in arrays that is not lines or points";
		}
	} else {
		if (binary_blob == nullptr) return "the geometry refers to a binary file that did not come with the answer";
		if (topology != rnd::geometry_topology::triangles) return "a geometry of lines or points came with a binary file";
	}

	rnd::geometry_desc data;
	const std::span<const std::byte> binary = binary_blob != nullptr ? std::span<const std::byte>(binary_blob->bytes) : std::span<const std::byte>{};
	if (std::string why = rnd::decode_geometry_files(geom_tag, desc, binary, data); !why.empty()) return why;
	// The loader lets indices over no vertex load (they draw nothing); the child's answer has no such geometry.
	if (!data.indices.empty() && (data.vertices.empty() || data.layout.get_stride() == 0)) {
		return "indices with no vertex to index";
	}
	if (topology == rnd::geometry_topology::lines && data.indices.size() % 2 != 0) {
		return std::format("{} indices are not whole lines", data.indices.size());
	}

	if (binary_blob != nullptr && rewritten != nullptr) {
		rnd::geometry_file_options encode;
		// desc_blob_problem allowed only a base resource as the parent; nothing else of the child's header is kept.
		if (const boost::json::value* parent = desc.if_contains("__parent"); parent != nullptr && parent->is_string()) {
			encode.header["__parent"] = *parent;
		}
		encode.bounds = desc.contains("bounds");
		try {
			*rewritten = rnd::encode_geometry_files(geom_tag, data, encode);
		} catch (const std::bad_alloc&) {
			return "the geometry is too big to be written again";
		} catch (const std::exception& e) {
			return std::string("the geometry cannot be written again: ") + e.what();
		}
		if (!*rewritten) return rewritten->error;
	}
	return {};
}

}

bool edt::is_import_resource_name(std::string_view relative, std::string_view stem)
{
	return classify(relative, stem).has_value();
}

std::string edt::file_extension_lowercase(std::string_view path)
{
	const std::size_t slash = path.rfind('/');
	const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
	return lower(std::string(extension_of(name)));
}

std::optional<edt::import_intermediate> edt::accept_import_answer(const decode_bundle& bundle, const decode_request& request, std::string& problem,
	rnd::geometry_files* geometry, const desc::desc_system* descs)
{
	const boost::json::object& manifest = bundle.manifest;
	const boost::json::string* kind = string_of(manifest, "kind");
	if (kind == nullptr || *kind != "import") {
		problem = "the answer is not the answer to an import";
		return std::nullopt;
	}
	if (const boost::json::string* error = string_of(manifest, "error")) {
		if (!bundle.blobs.empty()) {
			problem = "a failed import came with resources";
			return std::nullopt;
		}
		import_intermediate failed;
		failed.error = cleaned(*error);
		if (failed.error.empty()) failed.error = "the model could not be imported";
		failed.source_path = request.source_path;
		return failed;
	}
	const boost::json::value* found = manifest.if_contains("import");
	if (found == nullptr) {
		problem = "the answer to an import holds no import";
		return std::nullopt;
	}
	std::optional<import_intermediate> imported = import_intermediate_from_json(*found);
	if (!imported) {
		problem = "the answer to an import cannot be read";
		return std::nullopt;
	}
	imported->source_path = request.source_path;
	imported->error = cleaned(imported->error);
	if (!imported->error.empty()) {
		if (!bundle.blobs.empty()) {
			problem = "a failed import came with resources";
			return std::nullopt;
		}
		return imported;
	}

	// The folder of the import is the stem of the model (or the folder the request named), as the importer makes it; it is
	// the editor's, not the child's.
	const std::string stem = request.source_path.stem().string();
	const std::string folder = request.memory_folder.empty() ? stem + "/" : request.memory_folder;
	const std::string prefix = "memory://" + folder;
	if (stem.empty() || windows_segment_problem(stem) || !folder.ends_with('/') || windows_path_problem(std::string_view(folder).substr(0, folder.size() - 1))
		|| !is_bundle_tag(prefix + "x", bundle_limits{}.max_tag_bytes)) {
		problem = "the name of the model cannot be the folder of an import";
		return std::nullopt;
	}
	if (std::string(imported->prefab_tag.view()) != prefix + stem + ".prefab.desc" || std::string(imported->geom_tag.view()) != prefix + stem + ".geom.desc") {
		problem = "the prefab or the geometry of the import is not where the model's import puts it";
		return std::nullopt;
	}

	// An import made in an empty memory:// lists exactly what it created: a tag it only lists would be copied into the
	// project by the exporter although this import never made it.
	std::unordered_set<std::string> created;
	std::unordered_set<std::string> created_folded;
	for (const res::tag& tag : imported->created_tags) {
		// Two tags that differ only by case are one file on Windows (and on a case-insensitive disk): refused as a repeat.
		if (!created.insert(std::string(tag.view())).second || !created_folded.insert(lower(std::string(tag.view()))).second) {
			problem = "the import created a resource twice";
			return std::nullopt;
		}
	}
	// The binary file of the geometry is created but not listed (whoever copies the desc carries it along).
	const std::string binary_tag = prefix + stem + ".geom.bin";
	std::unordered_set<std::string> listed;
	for (const res::tag& tag : imported->all_tags) listed.insert(std::string(tag.view()));
	if (listed.contains(binary_tag)) {
		problem = "the import lists the binary file of its geometry";
		return std::nullopt;
	}
	if (created.contains(binary_tag)) listed.insert(binary_tag);
	if (listed != created) {
		problem = "the import lists resources it did not create";
		return std::nullopt;
	}
	if (!created.contains(std::string(imported->prefab_tag.view())) || !created.contains(std::string(imported->geom_tag.view()))) {
		problem = "the prefab or the geometry of the import is not among its resources";
		return std::nullopt;
	}
	// Exactly the created resources came with the answer, each once (the bundle reader refuses a tag twice).
	if (bundle.blobs.size() != created.size()) {
		problem = "the resources of the answer are not the ones the import created";
		return std::nullopt;
	}

	// What the request allows, not only what a bundle can hold: a blob is at most twice the biggest file of a model and the
	// resources together twice what a model may read; one blob cannot take the editor's memory before the exporter copies it.
	const std::uint64_t blob_limit = static_cast<std::uint64_t>(request.limits.max_file_bytes) * k_decoder_answer_factor;
	const std::uint64_t total_limit = static_cast<std::uint64_t>(request.limits.max_total_bytes) * k_decoder_answer_factor;
	std::uint64_t total = 0;
	for (const bundle_blob& blob : bundle.blobs) {
		if (!created.contains(blob.tag) || !blob.tag.starts_with(prefix)) {
			problem = "the answer carries a resource the import did not create";
			return std::nullopt;
		}
		const std::string_view relative = std::string_view(blob.tag).substr(prefix.size());
		if (windows_path_problem(relative)) {
			problem = "the import made a resource with a name that cannot be a file on every system: '" + cleaned(relative) + "'";
			return std::nullopt;
		}
		const std::optional<blob_kind> what = classify(relative, stem);
		if (!what) {
			problem = "the import made a resource of a kind it never makes: '" + cleaned(relative) + "'";
			return std::nullopt;
		}
		// textures/* images are files the model named; a model that is no file on the disk reads none (embedded images
		// are __embedded_txm/*).
		if (!request.on_disk && *what == blob_kind::image) {
			problem = "the import of a model that is not a file on the disk carries the image file '" + cleaned(relative) + "'";
			return std::nullopt;
		}
		// What a load of the .anim.desc reads at most: a bigger one would be written into the project and never load.
		if (*what == blob_kind::desc && is_clip_timeline_name(relative, stem) && blob.bytes.size() > res::max_json_bytes) {
			problem = std::format("the clip timeline '{}' exceeds {} ({})", cleaned(relative), limit_text(res::max_json_bytes),
				k_step_decoder_answer);
			return std::nullopt;
		}
		if (blob.bytes.size() > blob_limit) {
			problem = std::format("a resource of the import exceeds {} per resource ({})", limit_text(blob_limit), k_step_decoder_answer);
			return std::nullopt;
		}
		if ((total += blob.bytes.size()) > total_limit) {
			problem = std::format("the resources of the import exceed {} in total ({})", limit_text(total_limit), k_step_decoder_answer);
			return std::nullopt;
		}
		if (!content_matches(*what, relative, blob.bytes)) {
			problem = "the resource '" + cleaned(relative) + "' is not what its name says";
			return std::nullopt;
		}
		if (*what == blob_kind::desc) {
			if (std::string why = desc_blob_problem(blob, created); !why.empty()) {
				problem = "'" + cleaned(relative) + "': " + why;
				return std::nullopt;
			}
		}
	}
	if (std::string why = geometry_problem(bundle, imported->geom_tag, binary_tag, geometry); !why.empty()) {
		problem = "the geometry of the import is refused: " + cleaned(why);
		return std::nullopt;
	}
	// The decoder has no desc system (#1077): the prefab it stored is stamped here, by the editor's, and becomes the JSON the
	// editor builds from, so what is stored and what is built are the same bytes an import in this process makes.
	if (descs != nullptr) {
		const bundle_blob* prefab_blob = blob_named(bundle, imported->prefab_tag.view());
		std::optional<boost::json::value> prefab = prefab_blob != nullptr ? parse_desc_blob(*prefab_blob) : std::nullopt;
		if (!prefab || !prefab->is_object()) {
			problem = "the prefab of the import is not a JSON object";
			return std::nullopt;
		}
		boost::json::object stamped = std::move(prefab->as_object());
		descs->stamp_tree(stamped);
		imported->prefab_json = std::move(stamped);
	}
	// The prefab the editor builds from this JSON is checked like the descs of the bundle.
	if (std::string why = json_problem(imported->prefab_json, created); !why.empty()) {
		problem = std::move(why);
		return std::nullopt;
	}
	return imported;
}

std::uint64_t edt::decoder_memory_limit(std::int64_t configured_mb, std::string& warning)
{
	warning.clear();
	if (configured_mb <= 0) return k_default_decoder_memory_mb * k_mib;
	std::uint64_t mb = static_cast<std::uint64_t>(configured_mb);
	if (mb < k_min_decoder_memory_mb) {
		warning = std::format("import/decoder_memory_mb {} is below the lowest value, {} MiB is used", configured_mb, k_min_decoder_memory_mb);
		mb = k_min_decoder_memory_mb;
	} else if (mb > k_max_decoder_memory_mb) {
		warning = std::format("import/decoder_memory_mb {} is above the highest value, {} MiB is used", configured_mb, k_max_decoder_memory_mb);
		mb = k_max_decoder_memory_mb;
	}
	return mb * k_mib;
}

edt::sandbox_mode edt::decoder_sandbox_mode(std::string_view configured, std::string& warning)
{
	warning.clear();
	if (configured == "on") return sandbox_mode::best_effort;
	if (const std::optional<sandbox_mode> mode = sandbox_mode_from_name(configured)) return *mode;
	warning = std::format("import/decoder_sandbox '{}' is none of on, off, required: on is used", text_escape::escaped_text(configured, 64));
	return sandbox_mode::best_effort;
}

edt::decoder_steps edt::steps_of(std::shared_ptr<const process_decoder> decoder)
{
	decoder_steps steps;
	steps.scan = [decoder](const import_source& source, ds::task_context* task) { return decoder->scan(source, task); };
	steps.import = [decoder](const import_source& source, ds::task_context* task) { return decoder->import(source, task); };
	steps.unavailable_reason = [decoder] { return decoder->unavailable_reason(); };
	steps.version = [decoder] { return decoder->version(); };
	return steps;
}

std::optional<res::tag> edt::erase_memory_folder(res::resource_system& resources, const std::string& folder,
	const std::vector<res::tag>* known)
{
	std::optional<std::vector<res::tag>> listed = resources.files_under(res::tag::memory, folder);
	if (!listed) {
		egLOG_WARN("edt/decoder", "memory:// cannot list '{}': only what this run made there is erased", folder);
		listed.emplace(known ? *known : std::vector<res::tag>{});
	}
	const std::vector<res::tag>& found = *listed;
	for (const res::tag& tag : found) resources.erase(tag);
	for (const res::tag& tag : found) {
		if (resources.exists(tag)) return tag;
	}
	return std::nullopt;
}

edt::process_decoder::process_decoder(res::resource_system& resources, const desc::desc_system& descs, decode_runner_config config,
	sandbox_listener on_sandbox)
	: m_resources(resources)
	, m_descs(descs)
	, m_config(std::move(config))
	, m_on_sandbox(std::move(on_sandbox))
{
	if (m_config.decoder.empty()) {
		const fs::path self = platform::current_executable();
#if defined(_WIN32)
		m_config.decoder = self.parent_path() / "snk_model_decoder.exe";
#else
		m_config.decoder = self.parent_path() / "snk_model_decoder";
#endif
	}
}

std::string edt::process_decoder::unavailable_reason() const
{
	std::error_code ec;
	if (fs::is_regular_file(m_config.decoder, ec)) return {};
	return std::format("the model decoder '{}' was not found next to the editor (reinstall the editor)",
		text_escape::escaped_text(fs_paths::generic_utf8_of(m_config.decoder), 1024));
}

namespace {

std::mutex g_file_versions_mutex;
std::unordered_map<std::string, std::string> g_file_versions;
std::atomic<std::size_t> g_file_version_hashes{ 0 };

}

std::optional<std::string> edt::file_version(const std::filesystem::path& file)
{
	std::error_code size_error;
	std::error_code time_error;
	const std::uintmax_t size = fs::file_size(file, size_error);
	const auto written = fs::last_write_time(file, time_error);
	if (size_error || time_error) return std::nullopt;
	const std::string key = std::format("{}|{}|{}", fs_paths::generic_utf8_of(file), size,
		written.time_since_epoch().count());

	// Held while hashing: two decoders made at once hash the file once.
	const std::lock_guard guard(g_file_versions_mutex);
	if (const auto found = g_file_versions.find(key); found != g_file_versions.end()) return found->second;
	++g_file_version_hashes;
	std::optional<std::string> hash = cmn::sha256_file_hex(file);
	if (hash) g_file_versions.emplace(key, *hash);
	return hash;
}

std::size_t edt::file_version_hashes()
{
	return g_file_version_hashes.load();
}

std::string edt::process_decoder::version() const
{
	std::call_once(m_version_once, [this] {
		if (std::optional<std::string> hash = edt::file_version(m_config.decoder)) {
			m_version = std::move(*hash);
			return;
		}
		egLOG_WARN("edt/decoder", "the model decoder '{}' cannot be read: every model load runs it, none is reused",
			text_escape::escaped_text(fs_paths::generic_utf8_of(m_config.decoder), 1024));
	});
	return m_version;
}

edt::decode_outcome edt::process_decoder::run(const decode_request& request, const std::vector<bundle_blob>& files, const import_source& source,
	ds::task_context* task) const
{
	if (source.preloaded == nullptr) throw std::runtime_error("the decoder needs the bytes of the model");
	decode_runner_config config = m_config;
	config.time_limit = m_config.timeout;
	if (source.deadline != std::chrono::steady_clock::time_point{}) {
		// The scan's rounds and the editor's reads share the one deadline: no round gets time of its own.
		const auto left = std::chrono::ceil<std::chrono::milliseconds>(source.deadline - std::chrono::steady_clock::now());
		if (left <= std::chrono::milliseconds::zero()) throw std::runtime_error(time_limit_refusal("decoding the model", source.time_limit));
		if (left < m_config.timeout) config.time_limit = source.time_limit;
		config.timeout = std::min(left, m_config.timeout);
	}
	const std::chrono::milliseconds time_limit = config.time_limit;
	config.sandbox = effective_sandbox_mode(m_config.sandbox, source.sandbox);
	const sandbox_mode mode = config.sandbox;
	decode_outcome outcome = launch(std::move(config), request, files, source, task != nullptr ? task->stop : std::stop_token{});
	// Before any check of the answer (#1076): a child that crashed, timed out or answered garbage may have parsed the model
	// without its sandbox all the same. One that ran without saying how it is sandboxed counts as having none; one that
	// refused to run, or was cancelled before it said anything, parsed nothing.
	if (outcome.started && !outcome.cancelled && !outcome.sandbox_refused && !outcome.sandbox.reported) {
		outcome.sandbox = unreported_decoder_sandbox();
	}
	if (outcome.sandbox.reported) {
		warn_once_without_sandbox(outcome.sandbox);
		if (m_on_sandbox) m_on_sandbox(outcome.sandbox);
	}
	if (outcome.cancelled) throw ds::task_cancelled{};
	if (outcome.timed_out) throw std::runtime_error(time_limit_refusal("decoding the model", time_limit));
	if (outcome.sandbox_refused) {
		// Outside `required` the child refuses only when a sandbox the system has failed to set up: a defect, so the person
		// is told how to go on without it.
		if (mode != sandbox_mode::required && !outcome.try_again) outcome.error += "; the sandbox can be turned off in the setting import/decoder_sandbox";
		egLOG_WARN("edt/decoder", "{}", outcome.error);
		throw std::runtime_error(outcome.error);
	}
	if (!outcome.ok()) {
		egLOG_WARN("edt/decoder", "{}", outcome.error);
		throw std::runtime_error(outcome.error.starts_with("the decoder failed") || outcome.error.starts_with(decode_could_not_run)
			? "the decoder failed (more in the editor log)" : "the decoder's answer cannot be used (more in the editor log)");
	}
	return outcome;
}

namespace {

#if defined(_WIN32)
bool wait_unless_stopped(std::chrono::milliseconds pause, const std::stop_token& stop)
{
	std::mutex mutex;
	std::condition_variable_any wake;
	std::unique_lock lock(mutex);
	wake.wait_for(lock, stop, pause, [] { return false; });
	return !stop.stop_requested();
}
#endif

}

edt::decode_outcome edt::process_decoder::launch(decode_runner_config config, const decode_request& request,
	const std::vector<bundle_blob>& files, const import_source& source, std::stop_token stop) const
{
#if defined(_WIN32)
	using clock = std::chrono::steady_clock;
	const clock::time_point deadline = clock::now() + config.timeout;
	const auto left = [deadline] {
		return std::max(std::chrono::ceil<std::chrono::milliseconds>(deadline - clock::now()), std::chrono::milliseconds::zero());
	};
	const auto stopped_short = [&stop] {
		decode_outcome outcome;
		(stop.stop_requested() ? outcome.cancelled : outcome.timed_out) = true;
		outcome.error = outcome.cancelled ? "cancelled" : "the decoder's time ran out before it could start";
		return outcome;
	};
	// All starts of one decode share its time.
	const auto run_once = [&](decode_runner_config with) {
		with.timeout = left();
		if (with.timeout == std::chrono::milliseconds::zero()) return stopped_short();
		return decode_runner(std::move(with)).run(request, *source.preloaded, files, stop);
	};
	if (config.sandbox == sandbox_mode::off) return run_once(config);
	config.confine = true;

	// The child did not start, or could not load its DLLs where it is (a folder no container reads).
	const auto failed_where_it_is = [](const decode_outcome& outcome) {
		return outcome.confinement_failed
			|| (outcome.started && !outcome.cancelled && !outcome.timed_out && !outcome.sandbox.reported && is_loader_failure(outcome.exit_code));
	};
	const auto why_of = [](const decode_outcome& outcome) {
		return outcome.confinement_failed ? outcome.error
			: std::format("the decoder did not load in its AppContainer (exit code {:#x})", static_cast<std::uint32_t>(outcome.exit_code));
	};
	// Windows would not start a program that is there: its profile may be half made or damaged (#2113).
	const auto profile_suspected = [](const decode_outcome& outcome, const fs::path& program) {
		std::error_code ec;
		return outcome.confinement_failed && outcome.error.starts_with(std::string(decode_could_not_run) + std::string(platform::app_container_setup::start_refused))
			&& fs::is_regular_file(program, ec);
	};
	std::string why;
	bool suspect_profile = false;
	// `system` says nothing against the owner's rule for a system without the sandbox.
	copy_failure copy_trouble = copy_failure::system;
	const copy_wait wait{ stop, deadline };
	const auto run_copy = [&](const decoder_copy& from) {
		decode_runner_config copied = config;
		copied.decoder = from.program;
		copied.confine_read_execute = { from.folder };
		decode_outcome outcome = run_once(copied);
		suspect_profile = profile_suspected(outcome, from.program);
		return outcome;
	};
	// Where the decoder is, else from a copy; nullopt with `why` when it starts in neither.
	const auto try_confined = [&]() -> std::optional<decode_outcome> {
		copy_trouble = copy_failure::system;
		std::optional<decoder_copy> copy;
		{
			const std::unique_lock lock = lock_copy(wait);
			if (!lock) {
				copy_trouble = copy_failure::stopped;
				return std::nullopt;
			}
			copy = m_copy;
		}
		if (!copy) {
			if (config.start_in_place) {
				decode_outcome in_place = run_once(config);
				if (!failed_where_it_is(in_place)) return in_place;
				suspect_profile = profile_suspected(in_place, config.decoder);
				why = why_of(in_place);
			}
			copy = copy_of_decoder(config, wait, why, copy_trouble);
			if (!copy) return std::nullopt;
		}
		decode_outcome confined = run_copy(*copy);
		if (failed_where_it_is(confined) && (!suspect_profile || !copy->is_there())) {
			why = why_of(confined);
			copy = renew_copy(config, wait, *copy, why, copy_trouble);
			if (!copy) return std::nullopt;
			confined = run_copy(*copy);
		}
		if (!failed_where_it_is(confined)) return confined;
		why = why_of(confined);
		if (!copy->is_there()) copy_trouble = copy_failure::taken_away;
		return std::nullopt;
	};
	// This system can have the container, another process stands in the way: never without it then, whatever the mode.
	const auto refused_now = [](const std::string& reason, bool try_again) {
		decode_outcome refused;
		refused.sandbox_refused = true;
		refused.try_again = try_again;
		refused.error = "the model decoder cannot run in its sandbox now: " + reason;
		return refused;
	};
	// Takes the container for the next start; the outcome is set when there is to be none.
	const auto take_container = [&](std::shared_ptr<const platform::app_container> container) -> std::optional<decode_outcome> {
		if (!container) return stopped_short();
		if (platform::app_container_setup::busy(*container)) {
			return refused_now(container->error(), platform::app_container_setup::turn(*container) == platform::lock_outcome::held);
		}
		config.container = std::move(container);
		if (!config.container->ok()) why = config.container->error();
		return std::nullopt;
	};

	if (std::optional<decode_outcome> end = take_container(container(config, stop, deadline, false))) return *std::move(end);
	if (config.container->ok()) {
		if (std::optional<decode_outcome> done = try_confined()) return *std::move(done);
	}
	const auto end_by_copy = [&]() -> std::optional<decode_outcome> {
		switch (copy_trouble) {
		case copy_failure::system: return std::nullopt;
		case copy_failure::stopped: return stopped_short();
		case copy_failure::in_use: return refused_now(why + ", try again", true);
		case copy_failure::taken_away: break;
		}
		// Not as `try again` alone: with a virus scanner that takes the decoder away that never helps.
		return refused_now(why + "; the copy of the decoder is removed again and again: close an older editor that is open, or allow the "
			"decoder in the virus scanner, and try again", false);
	};
	if (std::optional<decode_outcome> end = end_by_copy()) return *std::move(end);
	const bool in_vain_lately = [&] {
		const std::lock_guard lock(m_container_mutex);
		return m_repaired_in_vain && clock::now() - *m_repaired_in_vain < config.ask_again;
	}();
	if (config.container->ok() && suspect_profile && !in_vain_lately) {
		egLOG_WARN("edt/decoder", "the decoder does not start in its AppContainer, the profile is made again: {}", why);
		// Made again, which repairs it; more than once, for a maker without the lock (an editor before #2113) may still be at it.
		for (const std::chrono::milliseconds pause : { std::chrono::milliseconds(0), std::chrono::milliseconds(400), std::chrono::milliseconds(1000) }) {
			if (!wait_unless_stopped(std::min(pause, left()), stop)) return stopped_short();
			if (std::optional<decode_outcome> end = take_container(container(config, stop, deadline, true))) return *std::move(end);
			if (!config.container->ok()) break;
			if (std::optional<decode_outcome> done = try_confined()) return *std::move(done);
			if (std::optional<decode_outcome> end = end_by_copy()) return *std::move(end);
			if (!suspect_profile) break;
		}
		// Windows refuses a damaged copy in the same way, and only its hash tells: checked anew, and made again if it differs.
		if (config.container->ok() && suspect_profile) {
			{
				const std::unique_lock lock = lock_copy(wait);
				if (!lock) return stopped_short();
				m_copy.reset();
			}
			if (std::optional<decode_outcome> done = try_confined()) return *std::move(done);
			if (std::optional<decode_outcome> end = end_by_copy()) return *std::move(end);
		}
		const std::lock_guard lock(m_container_mutex);
		m_repaired_in_vain = clock::now();
	}
	if (config.container->ok() && suspect_profile
		&& platform::app_container_setup::turn(*config.container) != platform::lock_outcome::acquired) {
		return refused_now(why + "; the lock that keeps other processes from its AppContainer could not be taken", false);
	}
	if (why.starts_with(std::string(decode_could_not_run) + std::string(platform::app_container_setup::start_not_now))) {
		return refused_now(why, true);
	}

	if (config.sandbox == sandbox_mode::required) {
		decode_outcome refused;
		refused.sandbox_refused = true;
		refused.error = "the model decoder cannot run in its sandbox: " + why;
		return refused;
	}
	// The editor says so itself: the child's word on a start it did not get proves nothing (#1054).
	decode_runner_config bare = config;
	bare.confine = false;
	decode_outcome unconfined = run_once(bare);
	if (unconfined.started) unconfined.sandbox = decoder_sandbox_status{ true, false, false, "the decoder could not be started in its AppContainer: " + why };
	return unconfined;
#else
	return decode_runner(std::move(config)).run(request, *source.preloaded, files, stop);
#endif
}

std::shared_ptr<const platform::app_container> edt::process_decoder::container(const decode_runner_config& config, std::stop_token stop,
	time_point deadline, bool again) const
{
	const auto is_asked_for = [&] { return m_container && m_container->name() == config.container_name; };
	std::unique_lock lock(m_container_mutex);
	while (m_container_making) {
		const std::uint64_t answers = m_container_answers;
		if (!m_container_made.wait_until(lock, stop, deadline, [this] { return !m_container_making; })) return nullptr;
		// A maker that was stopped leaves no answer: the next one that waits makes it.
		if (m_container_answers != answers && is_asked_for()) return m_container;
	}
	if (!again && is_asked_for()) {
		const bool refused_lately = !platform::app_container_setup::busy(*m_container)
			&& std::chrono::steady_clock::now() - m_container_since < config.ask_again;
		if (m_container->ok() || refused_lately) return m_container;
	}
	m_container_making = true;
	lock.unlock();
	std::shared_ptr<const platform::app_container> made;
	const auto finish = [&] {
		lock.lock();
		m_container_making = false;
		// The failure of one that was stopped or out of time says nothing to an import that has the time.
		const bool cut_short = stop.stop_requested() || std::chrono::steady_clock::now() >= deadline;
		if (made && (made->ok() || !cut_short)) {
			++m_container_answers;
			m_container = made;
			m_container_since = std::chrono::steady_clock::now();
		}
		lock.unlock();
		m_container_made.notify_all();
	};
	try {
		const auto left = std::max(std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds::zero());
		made = platform::app_container_setup::ensure(config.container_name, std::min(left, config.container_wait), stop);
	} catch (...) {
		finish();
		throw;
	}
	finish();
	return stop.stop_requested() ? nullptr : made;
}

std::optional<edt::decoder_copy> edt::process_decoder::copy_of_decoder(const decode_runner_config& config, const copy_wait& wait,
	std::string& why, copy_failure& failure) const
{
	const std::unique_lock lock = lock_copy(wait);
	if (!lock) {
		failure = copy_failure::stopped;
		return std::nullopt;
	}
	failure = copy_failure::system;
	if (m_copy) return m_copy;
	if (!m_copy_error.empty() && std::chrono::steady_clock::now() - m_copy_refused_at < config.ask_again) {
		why += "; " + m_copy_error;
		return std::nullopt;
	}
	std::string error;
	m_copy = make_decoder_copy(config.decoder, decoder_copy_base(), error, &failure, wait);
	m_copy_error.clear();
	if (m_copy) return m_copy;
	why += "; " + error;
	if (failure == copy_failure::system) {
		m_copy_error = std::move(error);
		m_copy_refused_at = std::chrono::steady_clock::now();
	}
	return std::nullopt;
}

std::optional<edt::decoder_copy> edt::process_decoder::renew_copy(const decode_runner_config& config, const copy_wait& wait,
	const decoder_copy& stale, std::string& why, copy_failure& failure) const
{
	{
		const std::unique_lock lock = lock_copy(wait);
		if (!lock) {
			failure = copy_failure::stopped;
			return std::nullopt;
		}
		if (m_copy && m_copy->folder == stale.folder) {
			m_copy.reset();
			m_copy_error.clear();
		}
	}
	return copy_of_decoder(config, wait, why, failure);
}

std::unique_lock<std::timed_mutex> edt::process_decoder::lock_copy(const copy_wait& wait) const
{
	std::unique_lock lock(m_copy_mutex, std::defer_lock);
	while (!lock.try_lock_for(std::chrono::milliseconds(50)) && !wait.is_over()) {}
	return lock;
}

edt::model_file_scan edt::process_decoder::scan(const import_source& source, ds::task_context* task) const
{
	decode_request request;
	request.mode = decode_request::mode_kind::scan;
	request.source_path = source.path;
	request.limits = source.limits;
	request.boundary = source.boundary;
	request.memory_folder = source.memory_folder;
	request.on_disk = source.on_disk;
	request.settings = source.settings;

	decoder_sandbox_status sandbox;
	model_file_scan scanned = broker_scan(source, [&](const std::vector<provided_file>& provided) {
		std::vector<bundle_blob> blobs;
		request.provided = provided_entries(provided, source.limits.max_total_bytes, blobs);
		const decode_outcome outcome = run(request, blobs, source, task);
		sandbox = outcome.sandbox;
		std::string problem;
		std::optional<scan_requests> answer = accept_scan_answer(*outcome.bundle, problem);
		if (!answer) {
			egLOG_WARN("edt/decoder", "the answer to a scan was refused: {}", problem);
			throw std::runtime_error("the decoder's answer was refused (more in the editor log)");
		}
		return std::move(*answer);
	}, task);
	scanned.sandbox = std::move(sandbox);
	return scanned;
}

edt::import_intermediate edt::process_decoder::import(const import_source& source, ds::task_context* task) const
{
	if (source.allowed == nullptr) throw std::runtime_error("an import through the decoder needs the list of files a person was shown");
	decode_request request;
	request.mode = decode_request::mode_kind::import;
	request.source_path = source.path;
	request.limits = source.limits;
	request.boundary = source.boundary;
	request.memory_folder = source.memory_folder;
	request.on_disk = source.on_disk;
	request.settings = source.settings;

	// Exactly the listed files, read again and checked against what the person was shown, under every name the model
	// used for them in the scan.
	model_file_access access(source.path, source.limits, source.allowed, source.boundary, source.on_disk,
		source.may_read, source.read_file);
	std::vector<provided_file> provided;
	for (const referenced_file& file : *source.allowed) {
		const std::string name = shown_name(file.path);
		if (file.names.empty()) throw std::runtime_error(std::format("'{}' was listed without the names the model uses for it", name));
		if (file.names.size() > k_max_names_per_file) throw std::runtime_error(too_many_names(fs_paths::utf8_of(file.path.filename())));
		std::shared_ptr<const std::vector<std::byte>> bytes;
		for (const std::string& reference : file.names) {
			const resolved_reference resolved = access.resolve(reference, file.kind);
			if (!resolved.error.empty()) throw std::runtime_error(resolved.error);
			if (!resolved.found() || resolved.path != file.path) throw std::runtime_error(std::format("'{}' is gone since it was listed", name));
			if (!bytes) {
				std::optional<std::vector<std::byte>> content = access.read(resolved);
				if (!content) throw std::runtime_error(std::format("'{}' cannot be read", name));
				bytes = std::make_shared<const std::vector<std::byte>>(std::move(*content));
			}
			provided.push_back({ reference, access.relative_name(resolved), file.kind, bytes });
		}
	}
	std::vector<bundle_blob> blobs;
	request.provided = provided_entries(provided, source.limits.max_total_bytes, blobs);
	if (task != nullptr) task->throw_if_stopped();
	const decode_outcome outcome = run(request, blobs, source, task);

	// Nothing of the answer reaches memory:// before it passed every check.
	std::string problem;
	rnd::geometry_files geometry;
	std::optional<import_intermediate> imported = accept_import_answer(*outcome.bundle, request, problem, &geometry, &m_descs);
	if (!imported) {
		egLOG_WARN("edt/decoder", "the answer to an import was refused: {}", problem);
		throw std::runtime_error("the decoder's answer was refused (more in the editor log)");
	}
	imported->sandbox = outcome.sandbox;
	if (!imported->error.empty()) return std::move(*imported);

	// An agent's import never reuses or overwrites a resource it did not store itself. The check and the store are two calls:
	// the resolver of memory:// has no create-only store, and another writer of this folder (a person's import of a model with
	// the same name) would have to land between them; the importer in the process has the same window.
	for (const res::tag& tag : imported->created_tags) {
		if (m_resources.exists(tag)) {
			throw std::runtime_error(std::format("'{}' is already in memory: another import of a model with this name has not finished", tag.view()));
		}
	}
	std::vector<res::tag> stored;
	const auto drop_stored = [&] {
		for (const res::tag& tag : stored) m_resources.erase(tag);
	};
	const auto store = [&](const res::tag& tag, const std::vector<std::byte>& bytes) {
		if (!m_resources.store(tag, bytes)) throw std::runtime_error(std::format("'{}' could not be stored", tag.view()));
		stored.push_back(tag);
		imported->created_digests.emplace_back(tag, digest_of(bytes));
	};
	// A geometry pair is the editor's own encoding of the checked data (geometry_problem), stored as the writer stores it:
	// the binary file first, then the desc, under the save lock of the desc.
	const bool pair = !geometry.binary.empty();
	const std::optional<res::tag> binary_tag = pair ? res::desc_binary::binary_tag(imported->geom_tag) : std::nullopt;
	try {
		for (const bundle_blob& blob : outcome.bundle->blobs) {
			const res::tag tag(blob.tag);
			if (pair && (tag == imported->geom_tag || tag == *binary_tag)) continue;
			// The prefab as accept_import_answer stamped it, written as desc_system::serialize_to_bytes writes it.
			if (tag == imported->prefab_tag) {
				store(tag, desc::pretty_json_bytes(imported->prefab_json));
				continue;
			}
			store(tag, blob.bytes);
		}
		if (pair) {
			const res::desc_binary::save_lock lock(imported->geom_tag);
			store(*binary_tag, geometry.binary);
			store(imported->geom_tag, geometry.desc);
		}
		if (task != nullptr) task->throw_if_stopped();
	} catch (...) {
		drop_stored();
		throw;
	}
	return std::move(*imported);
}
