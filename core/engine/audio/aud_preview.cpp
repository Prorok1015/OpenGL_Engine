#include "aud_preview.h"
#include <snk/audio/aud_sound_desc.h>
#include <snk/audio/aud_sound_resource.h>
#include <algorithm>
#include <cmath>

namespace
{
	float volume_of(float volume) { return std::isfinite(volume) ? std::clamp(volume, 0.f, 1.f) : 0.f; }

	float pitch_of(float pitch) { return std::isfinite(pitch) ? std::clamp(pitch, aud::k_min_sound_pitch, aud::k_max_sound_pitch) : 1.f; }
}

void aud::sound_preview::play(mixer& voices, const clip_resource& clip, const preview_options& options)
{
	stop(voices);
	m_options = { .volume = volume_of(options.volume), .pitch = pitch_of(options.pitch), .loop = options.loop };
	m_stream = std::make_shared<pcm_stream>(clip.file(), clip.info(), options.loop);
	m_frames = clip.info().frames;
	m_file = clip.get_tag();
	m_state = preview_state::loading;
	m_feeder.add(m_stream);
}

void aud::sound_preview::change(mixer& voices, float volume, float pitch)
{
	m_options.volume = volume_of(volume);
	m_options.pitch = pitch_of(pitch);
	voices.set_volume(m_voice, m_options.volume);
	voices.set_pitch(m_voice, m_options.pitch);
}

void aud::sound_preview::stop(mixer& voices)
{
	voices.stop(m_voice, audio_system::k_cut_fade_seconds);
	end(preview_state::none);
}

void aud::sound_preview::end(preview_state state)
{
	m_state = state;
	m_voice = 0;
	m_stream.reset();
}

void aud::sound_preview::start_loaded(mixer& voices)
{
	if (!is_loading() || !m_stream->ready()) return;
	if (!m_stream->failed()) {
		m_voice = voices.start_stream(m_stream, { .volume = m_options.volume, .pitch = m_options.pitch, .past_gains = true });
	}
	if (m_voice == 0) return end(preview_state::failed);
	m_state = preview_state::playing;
}

void aud::sound_preview::forget_ended(const mixer& voices)
{
	if (m_state == preview_state::playing && !voices.has_voice(m_voice)) end(preview_state::none);
}

std::optional<res::tag> aud::sound_preview::damaged_file() const
{
	return m_stream && m_stream->damaged() ? std::optional{ m_file } : std::nullopt;
}

aud::preview_status aud::sound_preview::status() const
{
	preview_status now{ .state = m_state };
	if (!m_stream) return now;
	const double rate = m_stream->sample_rate();
	const std::uint64_t played = m_options.loop && m_frames > 0 ? m_stream->played() % m_frames : std::min(m_stream->played(), m_frames);
	now.position_seconds = static_cast<double>(played) / rate;
	now.length_seconds = static_cast<double>(m_frames) / rate;
	now.damaged = m_stream->damaged();
	return now;
}
