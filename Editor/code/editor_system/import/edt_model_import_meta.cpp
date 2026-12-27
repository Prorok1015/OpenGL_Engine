#include "edt_model_import_meta.h"
#include "edt_agent_source_rule.h"
#include "edt_asset_picker.h"
#include "edt_file_identity.h"
#include <snk/command/cmd_types.h>
#include <snk/common/fs_paths.h>
#include <snk/common/text_escape.h>
#include <snk/platform/plt_beneath.h>
#include <snk/resource/res_asset_meta.h>
#include <boost/json/value.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

// A sidecar is a few hundred bytes; a bigger file at its name is none this editor wrote.
constexpr std::uint64_t k_max_meta_bytes = 64 * 1024;

std::string shown(std::string_view text)
{
	return text_escape::escaped_text(text, 1024);
}

std::string private_text(std::string text, const fs::path& top)
{
	return shown(edt::without_paths(std::move(text), { top }, {}));
}

fs::path temp_leaf_for(const fs::path& leaf)
{
	std::random_device random;
	fs::path out{ "." };
	out += leaf;
	out += std::format(".{:08x}.tmp", random());
	return out;
}

struct read_meta
{
	platform::beneath::read_status status = platform::beneath::read_status::failed;
	std::string text;
	std::string error;
};

read_meta read_existing(const fs::path& top, const edt::model_meta_plan& plan)
{
	platform::beneath::read_request request;
	request.root = top;
	request.folder = plan.folder;
	request.leaf = plan.leaf;
	request.max_bytes = k_max_meta_bytes;
	std::vector<std::byte> bytes;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, bytes);
	read_meta out;
	out.status = read.status;
	out.error = read.error;
	if (read.status == platform::beneath::read_status::ok) {
		out.text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	return out;
}

std::string write_text(const fs::path& top, const edt::model_meta_plan& plan, const std::string& text, bool replace)
{
	platform::beneath::pinned_root pinned{ top };
	if (!plan.folder.empty()) {
		if (std::string error = platform::beneath::make_folders_beneath(pinned, plan.folder); !error.empty()) {
			return error;
		}
	}
	platform::beneath::write_request request;
	request.folder = plan.folder;
	request.leaf = plan.leaf;
	request.tmp_leaf = temp_leaf_for(plan.leaf);
	request.data = std::as_bytes(std::span(text));
	request.replace = replace;
	request.tmp_path = top / plan.folder / request.tmp_leaf;
	return platform::beneath::write_beneath(pinned, request);
}

}

edt::model_meta_plan edt::plan_model_meta(const fs::path& top, const res::tag& prefab,
	const model_import_settings& settings, const model_source_record& source, bool may_replace)
{
	return plan_model_meta(std::vector<fs::path>{ top }, prefab, settings, source, may_replace);
}

edt::model_meta_plan edt::plan_model_meta(const std::vector<fs::path>& layers, const res::tag& prefab,
	const model_import_settings& settings, const model_source_record& source, bool may_replace,
	const paths_of_guid_fn& paths_of_guid)
{
	model_meta_plan plan;
	const std::string relative = std::string(prefab.relative()) + std::string(res::asset_meta_suffix);
	plan.tag = res::tag::make(relative);
	const fs::path path = fs_paths::path_from_utf8(relative);
	plan.folder = path.parent_path();
	plan.leaf = path.filename();
	const std::string named = shown(plan.tag.view());
	if (layers.empty() || layers.back().empty()) {
		plan.error = std::format("{} cannot be written: no project is open", named);
		return plan;
	}
	const fs::path& top = layers.back();
	// What is written must read back by this editor's own rule.
	const boost::json::object written_settings = model_settings_json(settings, source);
	if (const model_settings_parse check = parse_model_settings(written_settings); !check.ok()) {
		plan.error = std::format("{} cannot be written: {}", named, shown(check.error));
		return plan;
	}

	// Guid and flags of a `.resource` this editor wrote, with this import's importer and settings. `kept_as` says
	// what is not done with it on a refusal; `canonical` refuses one whose bytes are not what the editor writes.
	const auto take_over = [&](const std::string& text, const std::string& where, std::string_view kept_as,
		bool canonical, res::asset_meta& meta) -> std::string {
		const res::asset_meta_result read = res::read_asset_meta(text);
		if (!read) {
			if (read.error.kind == res::asset_meta_error_kind::newer_than_engine) {
				return std::format("{}{} was written by a newer editor: it is not {}, nothing was written", named,
					where, kept_as);
			}
			return std::format("{}{} cannot be read ({}): it is not {}, nothing was written; fix or remove it",
				named, where, shown(read.error.message), kept_as);
		}
		if (canonical && res::write_asset_meta(*read.meta) != text) {
			return std::format("{}{} is not in the form the editor writes (edited by hand?): it is not {}, "
				"nothing was written; save it again in that form or remove it", named, where, kept_as);
		}
		meta = *read.meta;
		if (meta.importer == k_model_importer) {
			boost::json::object kept;
			const std::string why = rewrite_model_settings(boost::json::value(meta.settings), settings, source, kept);
			if (!why.empty()) {
				return std::format("{}{}: {}; it is not {}, nothing was written", named, where, shown(why), kept_as);
			}
			// Read back as a `.resource` is read: the keys of a newer editor that were kept are ignored there.
			const model_settings_parse check = parse_model_settings(kept, unknown_settings_keys::ignore);
			if (!check.ok()) {
				return std::format("{}{}: {}; it is not {}, nothing was written", named, where, shown(check.error),
					kept_as);
			}
			meta.settings = std::move(kept);
		} else {
			// Another importer's settings mean nothing to a model.
			meta.importer = std::string(k_model_importer);
			meta.settings = written_settings;
		}
		return {};
	};

	const read_meta existing = read_existing(top, plan);
	res::asset_meta meta;
	switch (existing.status) {
	case platform::beneath::read_status::missing: {
		// A lower layer's `.resource` (#1436): copied into the top layer, the same guid at the same path overrides it.
		bool copied = false;
		for (std::size_t index = layers.size() - 1; index-- > 0;) {
			const read_meta lower = read_existing(layers[index], plan);
			if (lower.status == platform::beneath::read_status::missing) continue;
			const std::string where = std::format(" in the {} layer", picker::layer_label(index, layers.size()));
			switch (lower.status) {
			case platform::beneath::read_status::ok:
				break;
			case platform::beneath::read_status::not_regular:
				plan.error = std::format("{}{} is not a plain file: nothing was written", named, where);
				return plan;
			case platform::beneath::read_status::too_large:
				plan.error = std::format("{}{} is larger than a .resource can be: nothing was written", named, where);
				return plan;
			default:
				plan.error = std::format("{}{} cannot be read: {}; nothing was written", named, where,
					shown(edt::without_paths(lower.error, layers, {})));
				return plan;
			}
			if (std::string why = take_over(lower.text, where, "copied", false, meta); !why.empty()) {
				plan.error = std::move(why);
				return plan;
			}
			if (paths_of_guid) {
				const guid_holders holders = paths_of_guid(meta.guid);
				if (!holders.pending.empty()) {
					plan.error = std::format("{}{} is not copied: {}; nothing was written", named, where,
						shown(holders.pending));
					return plan;
				}
				for (const res::tag& holder : holders.paths) {
					if (holder == prefab || holder == plan.tag) continue;
					plan.error = std::format("{}{} holds the ID of {}: it is not copied, nothing was written; remove "
						"or rename one of them", named, where, shown(holder.view()));
					return plan;
				}
			}
			copied = true;
			break;
		}
		if (!copied) {
			meta.guid = res::generate_asset_id();
			meta.importer = std::string(k_model_importer);
			meta.settings = written_settings;
		}
		break;
	}
	case platform::beneath::read_status::ok: {
		if (!may_replace) {
			plan.error = std::format("{} exists: nothing was written", named);
			return plan;
		}
		if (std::string why = take_over(existing.text, {}, "rewritten", true, meta); !why.empty()) {
			plan.error = std::move(why);
			return plan;
		}
		plan.before = existing.text;
		break;
	}
	case platform::beneath::read_status::not_regular:
		plan.error = std::format("{} is not a plain file: nothing was written", named);
		return plan;
	case platform::beneath::read_status::too_large:
		plan.error = std::format("{} is larger than a .resource can be: nothing was written", named);
		return plan;
	case platform::beneath::read_status::failed:
		plan.error = std::format("{} cannot be read: {}; nothing was written", named,
			private_text(existing.error, top));
		return plan;
	}
	plan.guid = meta.guid;
	plan.text = res::write_asset_meta(meta);
	return plan;
}

std::string edt::write_model_meta(const fs::path& top, const model_meta_plan& plan)
{
	const std::string named = shown(plan.tag.view());
	if (!plan.ok()) return plan.error;
	if (plan.before) {
		const read_meta now = read_existing(top, plan);
		if (now.status != platform::beneath::read_status::ok || now.text != *plan.before) {
			return std::format("{} changed since it was read: it is not rewritten", named);
		}
	}
	if (std::string error = write_text(top, plan, plan.text, plan.before.has_value()); !error.empty()) {
		return std::format("{} was not written: {}", named, private_text(std::move(error), top));
	}
	return {};
}

std::string edt::take_back_model_meta(const fs::path& top, const model_meta_plan& plan)
{
	const std::string named = shown(plan.tag.view());
	std::string error;
	if (plan.before) {
		error = write_text(top, plan, *plan.before, true);
	} else {
		platform::beneath::pinned_root pinned{ top };
		error = platform::beneath::remove_beneath(pinned, plan.folder, plan.leaf, true);
	}
	if (error.empty()) return {};
	return std::format("{} could not be taken back: {}", named, private_text(std::move(error), top));
}

std::string edt::set_made(model_meta_plan& plan, const made_files& made)
{
	if (!plan.ok() || plan.text.empty()) return "no .resource is written";
	res::asset_meta_result read = res::read_asset_meta(plan.text);
	if (!read) return "the planned .resource does not read back";
	res::asset_meta meta = std::move(*read.meta);
	meta.settings.erase("made");
	const boost::json::value recorded = made_json(made);
	if (std::string why = made_problem(recorded); !why.empty()) {
		plan.text = res::write_asset_meta(meta);
		return why;
	}
	meta.settings["made"] = recorded;
	plan.text = res::write_asset_meta(meta);
	return {};
}

std::string edt::sha256_hex(std::span<const std::byte> bytes)
{
	constexpr std::string_view hex = "0123456789abcdef";
	std::string out;
	out.reserve(64);
	for (const std::uint8_t byte : digest_of(bytes)) {
		out += hex[byte >> 4];
		out += hex[byte & 0x0f];
	}
	return out;
}

edt::project_file_hash edt::hash_project_file(const fs::path& top, const res::tag& tag, std::uint64_t max_bytes)
{
	project_file_hash out;
	const fs::path path = fs_paths::path_from_utf8(std::string(tag.relative()));
	platform::beneath::read_request request;
	request.root = top;
	request.folder = path.parent_path();
	request.leaf = path.filename();
	request.max_bytes = max_bytes;
	std::vector<std::byte> bytes;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, bytes);
	switch (read.status) {
	case platform::beneath::read_status::ok:
		out.status = project_file_hash::state::ok;
		out.sha256 = sha256_hex(bytes);
		break;
	case platform::beneath::read_status::missing:
		out.status = project_file_hash::state::missing;
		break;
	case platform::beneath::read_status::not_regular:
		out.error = std::format("{} is not a plain file", shown(tag.view()));
		break;
	case platform::beneath::read_status::too_large:
		out.error = std::format("{} is larger than {} MiB", shown(tag.view()), max_bytes / (1024 * 1024));
		break;
	case platform::beneath::read_status::failed:
		out.error = std::format("{} cannot be read: {}", shown(tag.view()), private_text(read.error, top));
		break;
	}
	return out;
}

edt::model_import_record edt::read_model_import_record(const fs::path& top, const res::tag& prefab)
{
	model_import_record record;
	const auto refuse = [&record](const char* code, std::string why) {
		record.code = code;
		record.error = std::move(why);
		return record;
	};
	model_meta_plan where;
	const std::string relative = std::string(prefab.relative()) + std::string(res::asset_meta_suffix);
	record.meta = res::tag::make(relative);
	const fs::path path = fs_paths::path_from_utf8(relative);
	where.folder = path.parent_path();
	where.leaf = path.filename();
	const std::string named = shown(record.meta.view());
	if (top.empty()) return refuse(cmd::codes::disabled, "no project is open");

	const read_meta existing = read_existing(top, where);
	record.damaged = existing.status != platform::beneath::read_status::ok && existing.status != platform::beneath::read_status::missing;
	switch (existing.status) {
	case platform::beneath::read_status::ok:
		break;
	case platform::beneath::read_status::missing:
		return refuse(cmd::codes::not_found,
			std::format("{} is missing: only an imported prefab is re-imported", named));
	case platform::beneath::read_status::not_regular:
		return refuse(cmd::codes::invalid_args, std::format("{} is not a plain file: nothing was re-imported", named));
	case platform::beneath::read_status::too_large:
		return refuse(cmd::codes::invalid_args,
			std::format("{} is larger than a .resource can be: nothing was re-imported", named));
	case platform::beneath::read_status::failed:
		return refuse(cmd::codes::invalid_args, std::format("{} cannot be read: {}; nothing was re-imported", named,
			private_text(existing.error, top)));
	}
	const res::asset_meta_result read = res::read_asset_meta(existing.text);
	if (!read) {
		record.damaged = read.error.kind != res::asset_meta_error_kind::newer_than_engine;
		if (read.error.kind == res::asset_meta_error_kind::newer_than_engine) {
			return refuse(cmd::codes::invalid_args,
				std::format("{} was written by a newer editor: nothing was re-imported", named));
		}
		return refuse(cmd::codes::invalid_args, std::format("{} cannot be read ({}): nothing was re-imported; fix or "
			"remove it", named, shown(read.error.message)));
	}
	if (res::write_asset_meta(*read.meta) != existing.text) {
		return refuse(cmd::codes::invalid_args, std::format("{} is not in the form the editor writes (edited by hand?): "
			"nothing was re-imported", named));
	}
	if (read.meta->importer != k_model_importer) {
		const std::string importer = read.meta->importer.empty() ? std::string{ "no importer" }
			: std::format("the importer '{}'", shown(read.meta->importer));
		return refuse(cmd::codes::invalid_args, std::format("{} records {}, not {}: nothing was re-imported", named,
			importer, k_model_importer));
	}
	const model_settings_parse settings =
		parse_model_settings(boost::json::value(read.meta->settings), unknown_settings_keys::ignore);
	if (!settings.ok()) {
		return refuse(cmd::codes::invalid_args,
			std::format("{}: {}; nothing was re-imported", named, shown(settings.error)));
	}
	record.guid = read.meta->guid;
	record.flags = read.meta->flags;
	record.settings = settings.settings;
	record.source = settings.source;
	record.made = settings.made;
	return record;
}
