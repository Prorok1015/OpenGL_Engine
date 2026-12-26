#include "aud_sound_bank.h"
#include <snk/common/logger/engine_log.h>
#include <limits>
#include <utility>

aud::sound_bank::sound_bank(res::resource_system& resources, ds::task_system& tasks, std::size_t budget)
	: m_resources(resources)
	, m_tasks(tasks)
	, m_budget(budget)
{
}

aud::sound_bank::~sound_bank()
{
	clear();
}

aud::sound_bank::sound& aud::sound_bank::get(const res::tag& tag)
{
	auto& slot = m_sounds[tag];
	if (!slot) {
		slot = std::make_unique<sound>();
		slot->tag = tag;
		// Before the load: a change during it is not missed. The dependencies are kept, so a repaired file of a failed sound
		// is heard of too.
		m_resources.watch(tag, this, [changed = slot.get()](const res::tag&) { changed->stale = true; }, true);
		slot->handle = m_resources.require<sound_resource>(tag);
	}
	return *slot;
}

aud::sound_bank::state aud::sound_bank::poll(sound& which)
{
	if (std::exchange(which.stale, false)) {
		which.status = state::loading;
		which.handle = m_resources.require<sound_resource>(which.tag);
	}
	if (which.status != state::loading) return which.status;
	if (which.handle.is_ready()) {
		which.loaded = which.handle.get();
		which.status = state::ready;
	} else if (which.handle.has_error()) {
		which.loaded = nullptr;
		which.status = state::failed;
		egLOG_ERROR("audio", "the sound '{}' does not play: {}", which.tag.view(), which.handle.error_text());
	}
	return which.status;
}

aud::sound_bank::pcm_result aud::sound_bank::pcm_of(const std::shared_ptr<const clip_resource>& clip)
{
	auto found = m_decoded.find(clip);
	if (found == m_decoded.end()) {
		const sound_info& info = clip->info();
		const std::uint64_t samples = info.frames * info.channels;
		const std::uint64_t bytes = samples * sizeof(std::int16_t);
		if (const auto refused = m_no_room.find(clip); refused != m_no_room.end() && refused->second == m_room_changes) {
			return { pcm_state::no_room, nullptr };
		}
		if (bytes > std::numeric_limits<std::size_t>::max() || !make_room(static_cast<std::size_t>(bytes))) {
			m_no_room.insert_or_assign(clip, m_room_changes);
			if (m_no_room_said.insert(clip->get_tag()).second) {
				egLOG_WARN("audio", "'{}' does not play: it takes {} KB decoded, and the sounds that play leave no room in the {} KB of audio/pcm_budget_mb",
					clip->get_tag().view(), bytes >> 10, m_budget >> 10);
			}
			return { pcm_state::no_room, nullptr };
		}
		decoded file;
		file.file = clip->get_tag();
		file.bytes = static_cast<std::size_t>(bytes);
		file.task = m_tasks.run(ds::lane::compute, ds::task_desc{ .name = "decode sound", .category = "audio", .visible = false }, m_lifetime,
			[data = clip->file(), limit = file.bytes](ds::task_context&) { return decode_sound(data, limit); });
		add_bytes(file.bytes);
		m_no_room.erase(clip);
		found = m_decoded.emplace(clip, std::move(file)).first;
	}
	decoded& file = found->second;
	file.last_used = ++m_uses;
	if (file.status == pcm_state::decoding && file.task.done()) finish(file);
	return { file.status, file.pcm };
}

void aud::sound_bank::finish_decoded()
{
	for (auto& [clip, file] : m_decoded) {
		if (file.status == pcm_state::decoding && file.task.done()) finish(file);
	}
}

void aud::sound_bank::finish(decoded& file)
{
	std::string error;
	if (file.task.status() == ds::task_status::ready) {
		const sound_decode_result& result = file.task.get();
		file.pcm = result.pcm;
		error = result.error;
		if (result.damaged && m_damaged_said.insert(file.file).second) {
			egLOG_WARN("audio", "sound file '{}' is damaged: it plays without the broken parts", file.file.view());
		}
		if (file.pcm && file.pcm->frames() == 0) {
			file.pcm = nullptr;
			error = "there is no sound in it";
		}
	} else {
		error = file.task.error();
	}
	file.task = {};
	file.status = file.pcm ? pcm_state::ready : pcm_state::failed;
	remove_bytes(file.bytes);
	file.bytes = file.pcm ? file.pcm->samples.size() * sizeof(std::int16_t) : 0;
	add_bytes(file.bytes);
	if (!file.pcm) egLOG_ERROR("audio", "the sound file '{}' does not play: {}", file.file.view(), error);
}

aud::sound_bank::decoded_files::iterator aud::sound_bank::drop(decoded_files::iterator file)
{
	remove_bytes(file->second.bytes);
	return m_decoded.erase(file);
}

void aud::sound_bank::add_bytes(std::size_t bytes)
{
	m_bytes += bytes;
	++m_room_changes;
}

void aud::sound_bank::remove_bytes(std::size_t bytes)
{
	m_bytes -= bytes;
	++m_room_changes;
}

bool aud::sound_bank::make_room(std::size_t bytes)
{
	finish_decoded();
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = file->first.expired() && !held(file->second) ? drop(file) : std::next(file);
	}
	std::erase_if(m_no_room, [](const auto& entry) { return entry.first.expired(); });
	std::size_t in_use = 0;
	for (const auto& [clip, file] : m_decoded) {
		if (file.status == pcm_state::decoding || held(file)) in_use += file.bytes;
	}
	if (bytes > m_budget || in_use > m_budget - bytes) return false;
	while (m_bytes > m_budget - bytes) {
		auto oldest = m_decoded.end();
		for (auto file = m_decoded.begin(); file != m_decoded.end(); ++file) {
			if (file->second.bytes == 0 || file->second.status == pcm_state::decoding || held(file->second)) continue;
			if (oldest == m_decoded.end() || file->second.last_used < oldest->second.last_used) oldest = file;
		}
		if (oldest == m_decoded.end()) return false;
		drop(oldest);
	}
	return true;
}

void aud::sound_bank::clear()
{
	for (const auto& [tag, slot] : m_sounds) m_resources.unwatch(tag, this);
	m_sounds.clear();
	m_no_room.clear();
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = !held(file->second) ? drop(file) : std::next(file);
	}
}
