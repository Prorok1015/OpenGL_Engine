#include "aud_sound_bank.h"
#include <snk/audio/aud_pcm_stream.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/snk_threads.h>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace
{
	// `auto` keeps a sound in memory up to this, about 11 s of stereo at 48 kHz. Without threads it is decoded between two frames, and
	// a browser takes 2.4 ms for a second of Vorbis (#2281).
	constexpr std::size_t k_longest_in_memory = std::size_t{ core::thread::available ? 2048 : 512 } << 10;
}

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
		const std::size_t bytes = decoded_bytes(clip->info());
		if (!make_room(bytes)) {
			if (m_no_room_said.insert(clip->get_tag()).second) {
				egLOG_WARN("audio", "'{}' is decoded while it plays: whole it takes {} KB, and the sounds that play leave no room in the {} KB of audio/pcm_budget_mb",
					clip->get_tag().view(), bytes >> 10, m_budget >> 10);
			}
			return { pcm_state::no_room, nullptr };
		}
		decoded file;
		file.file = clip->get_tag();
		file.bytes = bytes;
		file.task = m_tasks.run(ds::lane::compute, ds::task_desc{ .name = "decode sound", .category = "audio", .visible = false }, m_lifetime,
			[data = clip->file(), limit = file.bytes](ds::task_context&) { return decode_sound(data, limit); });
		m_bytes += file.bytes;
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
		if (result.damaged) say_damaged(file.file);
		if (file.pcm && file.pcm->frames() == 0) {
			file.pcm = nullptr;
			error = "there is no sound in it";
		}
	} else {
		error = file.task.error();
	}
	file.task = {};
	file.status = file.pcm ? pcm_state::ready : pcm_state::failed;
	m_bytes -= file.bytes;
	file.bytes = file.pcm ? file.pcm->samples.size() * sizeof(std::int16_t) : 0;
	m_bytes += file.bytes;
	if (!file.pcm) egLOG_ERROR("audio", "the sound file '{}' does not play: {}", file.file.view(), error);
}

aud::sound_bank::decoded_files::iterator aud::sound_bank::drop(decoded_files::iterator file)
{
	m_bytes -= file->second.bytes;
	return m_decoded.erase(file);
}

std::size_t aud::decoded_bytes(const sound_info& info)
{
	const std::uint64_t bytes = info.frames * info.channels * sizeof(std::int16_t);
	return static_cast<std::size_t>(std::min<std::uint64_t>(bytes, std::numeric_limits<std::size_t>::max()));
}

bool aud::is_streamed(const sound_desc& settings, const sound_info& info)
{
	// Such a loop would be decoded over and over, and in memory it is smaller than the ring of a stream.
	const double seconds = static_cast<double>(info.frames) / info.sample_rate;
	if (settings.loop && seconds < pcm_stream::k_buffered_seconds) return false;
	return settings.load == sound_load::stream || (settings.load == sound_load::automatic && decoded_bytes(info) > k_longest_in_memory);
}

void aud::sound_bank::say_damaged(const res::tag& file)
{
	if (m_damaged_said.insert(file).second) {
		egLOG_WARN("audio", "sound file '{}' is damaged: it plays without the broken parts", file.view());
	}
}

std::size_t aud::sound_bank::bytes_in_use() const
{
	std::size_t bytes = 0;
	for (const auto& [clip, file] : m_decoded) {
		if (file.status == pcm_state::decoding || held(file)) bytes += file.bytes;
	}
	return bytes;
}

bool aud::sound_bank::fits(const std::shared_ptr<const clip_resource>& clip)
{
	if (m_decoded.contains(clip)) return true;
	const std::size_t bytes = decoded_bytes(clip->info());
	return bytes <= m_budget && bytes_in_use() <= m_budget - bytes;
}

bool aud::sound_bank::make_room(std::size_t bytes)
{
	finish_decoded();
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = file->first.expired() && !held(file->second) ? drop(file) : std::next(file);
	}
	if (bytes > m_budget || bytes_in_use() > m_budget - bytes) return false;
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
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = !held(file->second) ? drop(file) : std::next(file);
	}
}
