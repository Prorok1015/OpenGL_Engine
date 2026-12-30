#include "aud_music.h"
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
	constexpr float k_cut_seconds = 0.01f;
	constexpr float k_longest_fade_seconds = 60.f;
	constexpr std::size_t k_most_leaving = 2;

	float fade_of(float seconds) { return std::isfinite(seconds) ? std::clamp(seconds, k_cut_seconds, k_longest_fade_seconds) : k_cut_seconds; }
}

void aud::music_places::begin_frame()
{
	m_current.reset();
	for (place& where : m_places) where.seen = false;
}

void aud::music_places::update_set(std::uint64_t set, const ticket& of_set, bool running)
{
	// By the ticket alone: a set that was edited in between has a new one, and the old music ends.
	const auto same = [&](const place& where) { return where.of_set.lock() == of_set; };
	auto it = std::ranges::find_if(m_places, same);
	if (it == m_places.end()) {
		m_places.emplace_back();
		it = std::prev(m_places.end());
		it->of_set = of_set;
	}
	it->set = set;
	it->seen = true;
	it->running = running;
	m_current = static_cast<std::size_t>(it - m_places.begin());
}

void aud::music_places::play(const res::tag& sound, float fade_seconds)
{
	if (!m_current) return;
	place& where = m_places[*m_current];
	if (where.next && where.next->sound->tag == sound) return;
	where.next.reset();
	if (where.current.voice != 0 && !where.stop_fade && where.sound == sound) return;
	// After a stop() of this frame or of a pause: the old one goes on until the new one is there, without a hole.
	if (where.sound != sound) where.stop_fade.reset();
	where.next = next_track{ .sound = m_bank.get(sound), .fade_seconds = fade_of(fade_seconds) };
}

void aud::music_places::stop(float fade_seconds)
{
	if (!m_current) return;
	place& where = m_places[*m_current];
	where.next.reset();
	where.stop_fade = fade_of(fade_seconds);
}

aud::music_places::readiness aud::music_places::prepare(next_track& next)
{
	switch (m_bank.poll(*next.sound)) {
	case sound_bank::state::loading: return readiness::wait;
	case sound_bank::state::failed: return readiness::failed;
	case sound_bank::state::ready: break;
	}
	const sound_resource& loaded = *next.sound->loaded;
	if (!next.file) next.file = loaded.clips()[m_rng() % loaded.clips().size()];
	if (!next.as_stream && !is_streamed(loaded.settings(), next.file->info())) {
		sound_bank::pcm_result decoded = m_bank.pcm_of(next.file);
		if (decoded.status == sound_bank::pcm_state::decoding) return readiness::wait;
		if (decoded.status == sound_bank::pcm_state::failed) return readiness::failed;
		next.pcm = std::move(decoded.pcm);
		if (next.pcm) return readiness::ready;
	}
	next.as_stream = true;
	if (!next.stream) {
		next.stream = std::make_shared<pcm_stream>(next.file->file(), next.file->info(), loaded.settings().loop);
		m_feeder.add(next.stream);
		return readiness::wait;
	}
	if (!next.stream->ready()) return readiness::wait;
	if (!next.stream->failed()) return readiness::ready;
	egLOG_ERROR("audio", "the sound file '{}' does not play: it could not be decoded", next.file->get_tag().view());
	return readiness::failed;
}

void aud::music_places::leave(place& where, mixer& voices, float fade_seconds)
{
	where.sound = res::tag{};
	if (where.current.voice == 0) return;
	voices.stop(where.current.voice, fade_seconds);
	where.leaving.push_back(std::exchange(where.current, track{}));
	for (std::size_t i = 0; i + k_most_leaving < where.leaving.size(); ++i) voices.stop(where.leaving[i].voice, k_cut_seconds);
}

void aud::music_places::start_next(place& where, mixer& voices)
{
	next_track& next = *where.next;
	const readiness now = prepare(next);
	if (now == readiness::wait) return;
	// The log has the reason; what plays goes on.
	if (now == readiness::ready) {
		const sound_desc& settings = next.sound->loaded->settings();
		const auto random = [this] { return static_cast<float>(m_rng() - m_rng.min()) / static_cast<float>(m_rng.max() - m_rng.min()); };
		const voice_options options{ .group = category::music, .volume = settings.volume * (1.f - settings.volume_jitter * random()),
			.pitch = settings.pitch * (1.f + settings.pitch_jitter * (2.f * random() - 1.f)), .loop = settings.loop,
			.fade_in_seconds = next.fade_seconds };
		track started{ .stream = next.stream, .file = next.file, .sound = next.sound };
		started.voice = next.stream ? voices.start_stream(next.stream, options) : voices.start(next.pcm, options);
		if (started.voice != 0) {
			++m_started;
			std::erase(next.sound->preloaded_by, where.set);
			leave(where, voices, next.fade_seconds);
			where.sound = next.sound->tag;
			where.current = std::move(started);
		}
	}
	where.next.reset();
}

void aud::music_places::hold(place& where, mixer& voices)
{
	const bool held = !where.seen || !where.running;
	if (held) {
		// The mixer cannot hold a fade out.
		for (const track& leaving : where.leaving) voices.stop(leaving.voice, k_cut_seconds);
	}
	if (where.held == held) return;
	where.held = held;
	if (where.current.voice != 0) voices.set_paused(where.current.voice, held);
}

void aud::music_places::end_frame(mixer& voices)
{
	for (place& where : m_places) {
		if (where.of_set.expired()) {
			where.next.reset();
			leave(where, voices, k_cut_seconds);
			for (const track& leaving : where.leaving) voices.stop(leaving.voice, k_cut_seconds);
			continue;
		}
		hold(where, voices);
		if (where.held) continue;
		if (where.stop_fade) leave(where, voices, *std::exchange(where.stop_fade, std::nullopt));
		if (where.next) start_next(where, voices);
	}
}

void aud::music_places::forget_ended(const mixer& voices)
{
	for (place& where : m_places) {
		if (where.current.voice != 0) say_troubles(where.current);
		for (track& leaving : where.leaving) say_troubles(leaving);
		if (where.current.voice != 0 && !voices.has_voice(where.current.voice)) {
			where.current = track{};
			where.sound = res::tag{};
		}
		std::erase_if(where.leaving, [&](const track& leaving) { return !voices.has_voice(leaving.voice); });
	}
	std::erase_if(m_places, [](const place& where) { return where.of_set.expired() && where.current.voice == 0 && where.leaving.empty(); });
}

void aud::music_places::say_troubles(track& which)
{
	if (!which.stream) return;
	if (which.stream->damaged()) m_bank.say_damaged(which.file->get_tag());
	const std::uint32_t now = which.stream->interruptions();
	if (now == which.interruptions) return;
	m_interruptions += now - std::exchange(which.interruptions, now);
	if (m_interrupted_said.insert(which.file->get_tag()).second) {
		egLOG_WARN("audio", "'{}' was interrupted: it was not decoded in time", which.file->get_tag().view());
	}
}

std::size_t aud::music_places::playing() const
{
	return static_cast<std::size_t>(std::ranges::count_if(m_places, [](const place& where) { return where.current.voice != 0; }));
}

std::size_t aud::music_places::fading() const
{
	std::size_t count = 0;
	for (const place& where : m_places) count += where.leaving.size();
	return count;
}
