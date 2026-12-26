#include "aud_sound_adapters.h"
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_json_body.h>
#include <exception>
#include <format>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>

namespace
{
	constexpr std::size_t k_max_name_bytes = 200;

	std::string clip_path(std::size_t index) { return std::format("/clips/{}", index); }

	// The file one entry of `clips` names, read as the desc system reads the field; nothing when it can be no dependency (the load
	// then fails with the reason, from the merged desc).
	std::optional<res::tag> named_file(const desc::desc_system& descs, const res::tag& owner, const boost::json::value& entry)
	{
		const std::optional<res::reference> reference = res::reference_from_json(entry);
		if (!reference) return std::nullopt;
		res::tag file = descs.resolve_reference(*reference);
		if (!file.is_valid() || !res::reference_problem(file, owner.protocol()).empty()) return std::nullopt;
		return file;
	}
}

void aud::register_sound_descs(desc::desc_system& descs)
{
	descs.register_document<sound_desc>("sound_desc");
}

void aud::unregister_sound_descs(desc::desc_system& descs)
{
	descs.unregister_desc("sound_desc");
}

void aud::register_sound_support(res::resource_system& resources, desc::desc_system& descs)
{
	resources.registrate_adapter<clip_adapter>(clip_adapter::INFO);
	resources.registrate_adapter<sound_desc_adapter>(sound_desc_adapter::INFO, std::ref(resources), std::ref(descs));
}

void aud::unregister_sound_support(res::resource_system& resources)
{
	resources.unregistrate_adapter(sound_desc_adapter::INFO);
	resources.unregistrate_adapter(clip_adapter::INFO);
}

std::shared_ptr<::res::resource_entry> aud::clip_adapter::deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const
{
	const auto fail = [&tag](const std::string& why) {
		throw ::res::load_error(::res::diagnostic_kind::load, "", std::format("sound file '{}': {}", tag.view(), why));
	};
	// Before the copy below.
	if (raw_data.size() > sound_limits{}.max_file_bytes) {
		fail(std::format("it is {} bytes, a sound may have at most {}", raw_data.size(), sound_limits{}.max_file_bytes));
	}
	auto file = std::make_shared<const std::vector<std::byte>>(raw_data);
	const sound_open_result opened = open_sound(file);
	if (!opened.reader) fail(opened.error);
	if (opened.reader->damaged()) {
		egLOG_WARN("audio", "sound file '{}' is damaged: it plays without the broken parts", tag.view());
	}
	return std::make_shared<clip_resource>(tag, std::move(file), opened.reader->info());
}

std::vector<std::byte> aud::clip_adapter::serialize(const ::res::tag&, const std::shared_ptr<::res::resource_entry>& resource) const
{
	const auto clip = std::dynamic_pointer_cast<const clip_resource>(resource);
	if (!clip) throw std::runtime_error("clip_adapter: not a clip_resource");
	return *clip->file();
}

aud::sound_desc_adapter::sound_desc_adapter(::res::resource_system& resources, ::desc::desc_system& descs)
	: m_resources(resources)
	, m_desc_system(descs)
	, m_descs(resources, descs)
{
}

std::vector<::res::res_dep> aud::sound_desc_adapter::collect_dependencies(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const
{
	auto deps = m_descs.collect_dependencies(tag, raw_data);
	boost::json::object body;
	try {
		body = ::res::parse_json_body(tag.view(), raw_data);
	} catch (const std::exception&) {
		return deps;
	}
	if (const auto* clips = body.if_contains("clips"); clips && clips->is_array()) {
		const auto& entries = clips->get_array();
		// More than that is refused in deserialize: nothing is loaded for it.
		if (entries.size() > k_max_sound_clips) return deps;
		for (std::size_t i = 0; i < entries.size(); ++i) {
			const auto file = named_file(m_desc_system, tag, entries[i]);
			if (!file) continue;
			auto dep = ::res::make_dep<clip_resource>(*file);
			dep.failure_kind = ::res::diagnostic_kind::load;
			dep.json_path = clip_path(i);
			deps.push_back(std::move(dep));
		}
	} else if (const auto parent = m_desc_system.parent_of(tag, body)) {
		// The clips come from the parent: it holds them loaded.
		auto dep = ::res::make_dep<sound_resource>(*parent);
		dep.failure_kind = ::res::diagnostic_kind::missing_parent;
		dep.json_path = "/__parent";
		deps.push_back(std::move(dep));
	}
	return deps;
}

std::shared_ptr<::res::resource_entry> aud::sound_desc_adapter::deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
	const ::res::res_deps& deps) const
{
	const auto fail = [&tag](std::string_view kind, std::string_view path, const std::string& why) {
		throw ::res::load_error(kind, path, std::format("sound '{}': {}", tag.view(), why));
	};

	const auto entry = m_descs.deserialize(tag, raw_data, deps);
	const auto sound = std::dynamic_pointer_cast<sound_desc>(entry);
	if (!sound) {
		const auto* loaded = dynamic_cast<const ::desc::desc_base*>(entry.get());
		fail(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("it is a '{}', not a sound_desc", loaded ? std::string(loaded->get_type()) : std::string("resource")));
	}
	if (const auto problem = check_sound_desc(*sound, tag)) fail(::res::diagnostic_kind::schema, problem->json_path, problem->message);

	std::shared_ptr<const sound_resource> parent;
	for (const auto& item : deps.entries()) {
		if (auto loaded = std::dynamic_pointer_cast<const sound_resource>(item.value)) parent = std::move(loaded);
	}
	std::vector<std::shared_ptr<const clip_resource>> clips;
	std::vector<::res::res_handle<clip_resource>> cached;
	for (std::size_t i = 0; i < sound->clips.size(); ++i) {
		std::shared_ptr<const clip_resource> clip;
		// Not by the tag: the asset index may have changed since the dependency was asked for.
		if (const auto* dep = deps.find_at(clip_path(i))) {
			clip = std::dynamic_pointer_cast<const clip_resource>(dep->value);
		} else if (parent && i < parent->clips().size()) {
			clip = parent->clips()[i];
		}
		if (!clip) fail(::res::diagnostic_kind::load, clip_path(i), std::format("'{}' could not be loaded", text_escape::escaped_text(sound->clips[i].view(), k_max_name_bytes)));
		cached.push_back(m_resources.require<clip_resource>(clip->get_tag()));
		clips.push_back(std::move(clip));
	}
	return std::make_shared<sound_resource>(tag, *sound, std::move(clips), std::move(cached));
}

std::vector<std::byte> aud::sound_desc_adapter::serialize(const ::res::tag&, const std::shared_ptr<::res::resource_entry>&) const
{
	throw std::runtime_error("a sound_resource is not written: edit its sound.desc");
}
