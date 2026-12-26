#include "edt_sound_import.h"
#include "../audio/edt_sound_check.h"
#include <snk/audio/aud_sound_desc.h>
#include <snk/audio/aud_sound_file.h>
#include <snk/desc/desc_describe.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace json = boost::json;

static_assert(edt::k_asset_import_limit == aud::sound_limits{}.max_file_bytes, "the import takes the files the sound adapter loads, no more and no fewer");

namespace
{
	constexpr std::string_view k_category = "category";
	constexpr std::string_view k_loop = "loop";

	std::string head_problem(std::span<const std::byte> head)
	{
		const auto holds = [&head](std::size_t at, std::string_view text) {
			return head.size() >= at + text.size() && std::ranges::equal(head.subspan(at, text.size()), text, {}, [](std::byte b) { return static_cast<char>(b); });
		};
		if (holds(0, "OggS") || (holds(0, "RIFF") && holds(8, "WAVE"))) return {};
		return "the file is neither a WAV nor an Ogg sound";
	}

	std::string file_problem(std::span<const std::byte> bytes, const std::function<bool()>& stopped, std::vector<std::string>* warnings)
	{
		const edt::sound_check found = edt::check_sound(std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end()), stopped);
		if (found.damaged && warnings) warnings->push_back("the file is damaged: it plays without the broken parts");
		return found.error;
	}

	json::object desc_json(const res::tag& file, const res::asset_id& guid, const json::object& fields)
	{
		json::object desc{ { "__type", aud::sound_desc::__type }, { "__version", std::int64_t{ 1 } },
			{ "clips", json::array{ json::object{ { "guid", res::to_text(guid) }, { "path", std::string(file.view()) } } } } };
		desc.insert(fields.begin(), fields.end());
		return desc;
	}

	std::string fields_text(const json::object& fields)
	{
		const json::value* category = fields.if_contains(k_category);
		return std::format("category {}, {}", category ? std::string_view(category->as_string()) : std::string_view{ "sfx" },
			fields.contains(k_loop) ? "loop" : "no loop");
	}

	constexpr edt::asset_import_kind k_sound_kind{
		.name = "sound",
		.importer = "sound",
		.extensions = edt::sound_importer::k_extensions,
		.extensions_text = "(.wav or .ogg)",
		.default_folder = "sounds",
		.desc_suffix = ".sound.desc",
		.check_text = "Playing the sound through, unheard",
		.head_problem = head_problem,
		.file_problem = file_problem,
		.settings = [] { return json::object{ { "version", std::int64_t{ 1 } } }; },
		.desc = desc_json,
		.fields_text = fields_text,
	};
}

edt::sound_importer::sound_importer(job_service& jobs, asset_import_options options)
	: asset_importer(jobs, k_sound_kind, std::move(options))
{
}

aud::category edt::sound_importer::category_of(std::string_view name)
{
	for (std::size_t i = 0; i < aud::k_category_count; ++i) {
		if (const auto category = static_cast<aud::category>(i); desc::enum_item_name(category) == name) return category;
	}
	return aud::category::sfx;
}

json::object edt::sound_importer::fields_of(aud::category category, bool loop)
{
	json::object fields;
	if (category != aud::category::sfx) fields[k_category] = desc::enum_item_name(category);
	if (loop) fields[k_loop] = true;
	return fields;
}
