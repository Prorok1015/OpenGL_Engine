#include "aud_sound_bank.h"
#include <snk/audio/aud_pcm_stream.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
	// `auto` keeps a sound in memory up to this, about 11 s of stereo at 48 kHz.
	constexpr std::size_t k_longest_in_memory = std::size_t{ 2 } << 20;
}

aud::sound_bank::sound_bank(res::resource_system& resources, ds::task_system& tasks, std::size_t pcm_budget, std::size_t clip_budget)
	: m_resources(resources)
	, m_tasks(tasks)
	, m_budget(pcm_budget)
	, m_clip_budget(clip_budget)
{
}

aud::sound_bank::~sound_bank()
{
	clear();
}

aud::sound_bank::sound_ptr aud::sound_bank::get(const res::tag& tag)
{
	sound_ptr& slot = m_sounds[tag];
	if (!slot) {
		slot = std::make_shared<sound>();
		slot->tag = tag;
		// Before the load: a change during it is not missed. The dependencies are kept, so a repaired file of a failed sound
		// is heard of too.
		m_resources.watch(tag, this, [changed = slot.get()](const res::tag&) { changed->stale = true; }, true);
		slot->handle = m_resources.require<sound_resource>(tag);
	}
	// Whoever asks may let it go before trim() sees it held: a preload of a loaded sound does.
	slot->last_held = m_frame + 1;
	return slot;
}

aud::sound_bank::sound_ptr aud::sound_bank::preload(const res::tag& tag, std::uint64_t set)
{
	sound_ptr asked = get(tag);
	if (std::ranges::find(asked->preloaded_by, set) == asked->preloaded_by.end()) asked->preloaded_by.push_back(set);
	return asked;
}

aud::sound_bank::state aud::sound_bank::poll(sound& which)
{
	if (std::exchange(which.stale, false)) {
		which.status = state::loading;
		which.handle = m_resources.require<sound_resource>(which.tag);
	}
	if (which.status != state::loading) return which.status;
	if (which.handle.is_ready()) {
		set_loaded(which, which.handle.get());
		which.status = state::ready;
	} else if (which.handle.has_error()) {
		set_loaded(which, nullptr);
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

void aud::sound_bank::set_loaded(sound& which, std::shared_ptr<const sound_resource> loaded)
{
	const std::shared_ptr<const sound_resource> old = std::exchange(which.loaded, std::move(loaded));
	if (which.loaded) {
		for (const auto& clip : which.loaded->clips()) {
			if (++m_clip_users[clip.get()] == 1) m_clip_bytes += clip->file()->size();
		}
	}
	if (!old) return;
	for (const auto& clip : old->clips()) {
		const auto users = m_clip_users.find(clip.get());
		if (--users->second > 0) continue;
		m_clip_bytes -= clip->file()->size();
		m_clip_users.erase(users);
	}
}

void aud::sound_bank::drop(sounds::iterator which)
{
	set_loaded(*which->second, nullptr);
	m_resources.unwatch(which->first, this);
	m_sounds.erase(which);
}

void aud::sound_bank::forget_preloads(std::uint64_t set)
{
	for (const auto& [tag, slot] : m_sounds) {
		std::erase(slot->preloaded_by, set);
	}
}

void aud::sound_bank::trim()
{
	++m_frame;
	const auto is_held = [](const sound_ptr& slot) { return slot.use_count() > 1; };
	for (const auto& [tag, slot] : m_sounds) {
		if (is_held(slot)) {
			slot->last_held = m_frame;
		} else if (slot->status == state::loading) {
			// Whoever asked for it is gone; its size counts once it is known.
			poll(*slot);
		}
	}
	if (m_clip_bytes <= m_clip_budget) return;

	std::unordered_set<const clip_resource*> in_use;
	std::vector<sounds::iterator> unused;
	for (auto it = m_sounds.begin(); it != m_sounds.end(); ++it) {
		if (!it->second->loaded) continue;
		if (!is_held(it->second)) {
			unused.push_back(it);
			continue;
		}
		for (const auto& clip : it->second->loaded->clips()) in_use.insert(clip.get());
	}
	std::erase_if(unused, [&in_use](const sounds::iterator& it) {
		return std::ranges::all_of(it->second->loaded->clips(), [&in_use](const auto& clip) { return in_use.contains(clip.get()); });
	});
	std::ranges::sort(unused, {}, [](const sounds::iterator& it) { return std::pair{ !it->second->preloaded_by.empty(), it->second->last_held }; });

	for (const sounds::iterator& it : unused) {
		if (m_clip_bytes <= m_clip_budget) break;
		if (!it->second->preloaded_by.empty() && !std::exchange(m_preload_dropped_said, true)) {
			egLOG_WARN("audio", "'{}' was preloaded and goes before its first start: the {} KB of audio/clip_budget_mb are full",
				it->first.view(), m_clip_budget >> 10);
		}
		drop(it);
	}
	if (m_clip_bytes > m_clip_budget && !std::exchange(m_clips_full_said, true)) {
		egLOG_WARN("audio", "the files of the sounds in use take {} KB, more than the {} KB of audio/clip_budget_mb: any other sound is loaded again at each start",
			m_clip_bytes >> 10, m_clip_budget >> 10);
	}
	if (!unused.empty()) drop_orphans();
}

void aud::sound_bank::drop_orphans()
{
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = file->first.expired() && !held(file->second) ? drop(file) : std::next(file);
	}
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
	drop_orphans();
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
	m_clip_users.clear();
	m_clip_bytes = 0;
	m_clips_full_said = false;
	m_preload_dropped_said = false;
	for (auto file = m_decoded.begin(); file != m_decoded.end();) {
		file = !held(file->second) ? drop(file) : std::next(file);
	}
}
