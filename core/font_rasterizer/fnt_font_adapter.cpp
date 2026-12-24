#include "fnt_font_adapter.h"
#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/desc_base.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_reference.h>
#include <snk/render/text/rnd_font_desc.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_json_body.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <atomic>
#include <algorithm>
#include <format>
#include <functional>
#include <stdexcept>
#include <string_view>

namespace
{
	// The keys a font.desc may have, and the header keys of every desc.
	constexpr std::string_view k_keys[] = { "__type", "__version", "__guid", "__parent", "source", "face_index", "charset", "fallback", "line_height" };

	std::atomic<std::uint64_t> g_generation{ 0 };

	// The file the desc's own `source` names, read as the desc system reads the field: a {guid, path} reference is the file that has the
	// guid. Nothing when the body has no `source` or it names one that cannot be a dependency (the load then fails with the reason, from
	// the merged desc).
	std::optional<res::tag> own_source_of(const desc::desc_system& descs, const res::tag& tag, const json::object& body)
	{
		const auto* field = body.if_contains("source");
		if (!field) {
			return std::nullopt;
		}
		const std::optional<res::reference> read = res::reference_from_json(*field);
		if (!read) {
			return std::nullopt;
		}
		res::tag named = descs.resolve_reference(*read);
		if (!named.is_valid() || !res::reference_problem(named, tag.protocol()).empty()) {
			return std::nullopt;
		}
		return named;
	}
}

void fnt::register_font_support(res::resource_system& resources, desc::desc_system& descs)
{
	resources.registrate_adapter<font_desc_adapter>(font_desc_adapter::INFO, std::ref(resources), std::ref(descs));
}

void fnt::unregister_font_support(res::resource_system& resources)
{
	resources.unregistrate_adapter(font_desc_adapter::INFO);
}

fnt::font_desc_adapter::font_desc_adapter(::res::resource_system& resources, ::desc::desc_system& descs)
	: m_desc_system(descs)
	, m_descs(resources, descs)
{
}

std::vector<::res::res_dep> fnt::font_desc_adapter::collect_dependencies(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const
{
	auto deps = m_descs.collect_dependencies(tag, raw_data);
	json::object body;
	try {
		body = ::res::parse_json_body(tag.view(), raw_data);
	} catch (const std::exception&) {
		return deps;
	}
	if (const auto source = own_source_of(m_desc_system, tag, body)) {
		auto dep = ::res::make_dep<::res::binary_resource>(*source);
		dep.failure_kind = ::res::diagnostic_kind::load;
		dep.json_path = "/source";
		deps.push_back(std::move(dep));
	} else if (const auto parent = m_desc_system.parent_of(tag, body)) {
		// A desc that inherits its `source` shares the file of the font its parent loads: the parent's change of the .ttf reaches it too.
		// It costs the parent's whole font_resource, metrics included, only for the bytes of the file; and a parent whose charset or
		// face_index is refused fails this desc as a missing parent.
		auto dep = ::res::make_dep<rnd::font_resource>(*parent);
		dep.failure_kind = ::res::diagnostic_kind::missing_parent;
		dep.json_path = "/__parent";
		deps.push_back(std::move(dep));
	}
	return deps;
}

std::shared_ptr<::res::resource_entry> fnt::font_desc_adapter::deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const
{
	return deserialize(tag, raw_data, ::res::res_deps{});
}

std::shared_ptr<::res::resource_entry> fnt::font_desc_adapter::deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
	const ::res::res_deps& deps) const
{
	const auto fail = [&tag](std::string_view kind, std::string_view path, const std::string& reason) {
		throw ::res::load_error(kind, path, std::format("font '{}': {}", tag.view(), reason));
	};

	const json::object body = ::res::parse_json_body(tag.view(), raw_data);
	const auto entry = m_descs.deserialize(tag, raw_data, deps);
	const auto font = std::dynamic_pointer_cast<rnd::font_desc>(entry);
	if (!font) {
		const auto* loaded = dynamic_cast<const ::desc::desc_base*>(entry.get());
		const std::string type = loaded ? std::string(loaded->get_type()) : std::string("resource");
		fail(::res::diagnostic_kind::unknown_type, "/__type", std::format("it is a '{}', not a font_desc", type));
	}
	// After the desc system migrated and read the file and the type is right: a newer or another file is refused by what it is, and
	// a key this format does not have is named only in a file of this format.
	for (const auto& member : body) {
		const std::string key(member.key());
		if (std::ranges::find(k_keys, std::string_view(key)) == std::end(k_keys)) {
			fail(::res::diagnostic_kind::schema, std::format("/{}", key), std::format("unknown key '{}'", key));
		}
	}

	std::vector<rnd::codepoint_range> charset;
	if (const auto problem = rnd::check_font_desc(*font, tag, charset)) {
		fail(::res::diagnostic_kind::schema, problem->json_path, problem->message);
	}
	std::shared_ptr<const ::res::binary_resource> file;
	::res::tag parent;
	if (const auto* parent_dep = deps.find_at("/__parent")) parent = parent_dep->dep.target;
	if (const auto* source_dep = deps.find_at("/source")) {
		// Not by `font->source`: the asset index may have changed since the dependency was asked for.
		file = std::dynamic_pointer_cast<const ::res::binary_resource>(source_dep->value);
	} else if (const auto* parent_dep = deps.find_at("/__parent")) {
		// `source` came from the parent: the file of the font it loads, the parent collect_dependencies declared (not read again).
		if (const auto parent_font = deps.get<rnd::font_resource>(parent_dep->dep.target)) {
			file = parent_font->file();
		}
	}
	if (!file) {
		fail(::res::diagnostic_kind::load, "/source", std::format("'{}' could not be loaded", font->source.view()));
	}
	if (file->bytes().size() > fnt::k_max_font_file_bytes) {
		fail(::res::diagnostic_kind::load, "/source", std::format("'{}' is {} bytes, a font file may have at most {}", font->source.view(),
			file->bytes().size(), fnt::k_max_font_file_bytes));
	}
	auto metrics = fnt::build_font_metrics(file->bytes(), static_cast<std::uint32_t>(font->face_index), charset);
	if (!metrics) {
		fail(::res::diagnostic_kind::load, "/source", std::format("'{}' is not a scalable font FreeType can open, or has no face {} or no Unicode charmap",
			font->source.view(), font->face_index));
	}
	if (metrics->kerning_left_out) {
		egLOG_WARN("font", "'{}': a kerning table of '{}' is damaged or asks for more work than a real font does, kerning is left out", tag.view(), font->source.view());
	}
	return std::make_shared<rnd::font_resource>(tag, file, std::make_shared<const rnd::font_metrics_table>(std::move(*metrics)),
		font->fallback, font->line_height, ++g_generation, std::move(parent), static_cast<std::uint32_t>(font->face_index), std::move(charset));
}

std::vector<std::byte> fnt::font_desc_adapter::serialize(const ::res::tag&, const std::shared_ptr<::res::resource_entry>&) const
{
	throw std::runtime_error("a font_resource is not written: edit its font.desc");
}
