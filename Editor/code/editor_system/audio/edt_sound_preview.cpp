#include "edt_sound_preview.h"
#include <snk/common/text_escape.h>
#include <snk/resource/res_system.h>
#include <cstddef>
#include <memory>
#include <utility>

namespace
{
	constexpr std::size_t k_max_error_bytes = 500;
}

edt::sound_preview::sound_preview(ports wired) : m_ports(std::move(wired)) {}

edt::sound_preview::~sound_preview()
{
	stop();
}

std::string edt::sound_preview::refusal() const
{
	if (!audio()) return "This editor has no sound.";
	if (m_ports.play_active && m_ports.play_active()) return "Play is running: stop it to listen to a sound.";
	return {};
}

void edt::sound_preview::begin(std::string owner)
{
	stop();
	m_owner = std::move(owner);
	m_error = refusal();
}

void edt::sound_preview::play_file(std::string owner, const res::tag& file, const aud::preview_options& options)
{
	begin(std::move(owner));
	if (!m_error.empty()) return;
	m_options = options;
	m_file = m_ports.resources.require<aud::clip_resource>(file);
	load();
}

void edt::sound_preview::play_sound(std::string owner, const res::tag& sound, float volume)
{
	begin(std::move(owner));
	if (!m_error.empty()) return;
	m_while_asked = true;
	m_asked = true;
	m_volume = volume;
	m_sound = m_ports.resources.require<aud::sound_resource>(sound);
	load();
}

void edt::sound_preview::change(std::string_view owner, float volume, float pitch)
{
	if (m_owner.empty() || m_owner != owner) return;
	m_options.volume = volume;
	m_options.pitch = pitch;
	if (aud::audio_system* sounds = audio()) sounds->change_preview(volume, pitch);
}

void edt::sound_preview::stop(std::string_view owner)
{
	if (m_owner == owner) stop();
}

void edt::sound_preview::stop()
{
	m_owner.clear();
	m_error.clear();
	m_file = {};
	m_sound = {};
	m_while_asked = false;
	if (aud::audio_system* sounds = audio()) sounds->stop_preview();
}

edt::sound_preview::status edt::sound_preview::status_of(std::string_view owner)
{
	if (m_owner.empty() || m_owner != owner) return {};
	m_asked = true;
	if (!m_error.empty()) return { .sound = { .state = aud::preview_state::failed }, .error = m_error };
	if (m_file.is_valid() || m_sound.is_valid()) return { .sound = { .state = aud::preview_state::loading }, .error = {} };
	const aud::audio_system* sounds = audio();
	status out{ .sound = sounds ? sounds->preview() : aud::preview_status{}, .error = {} };
	if (out.sound.state == aud::preview_state::failed) out.error = "The file could not be decoded.";
	return out;
}

void edt::sound_preview::fail(std::string error)
{
	m_file = {};
	m_sound = {};
	m_error = text_escape::escaped_message(error, k_max_error_bytes);
}

void edt::sound_preview::load()
{
	aud::audio_system* sounds = audio();
	if (!sounds) return;
	const auto play = [&](const aud::clip_resource& file) {
		sounds->play_preview(file, m_options);
		// The sound holds the bytes it plays; the resources need not stay.
		m_file = {};
		m_sound = {};
	};
	if (m_file.is_valid()) {
		if (m_file.has_error()) return fail(m_file.error_text());
		if (m_file.is_ready()) play(*m_file.get());
	} else if (m_sound.is_valid()) {
		if (m_sound.has_error()) return fail(m_sound.error_text());
		if (!m_sound.is_ready()) return;
		const std::shared_ptr<aud::sound_resource> sound = m_sound.get();
		const aud::sound_desc& settings = sound->settings();
		m_options = { .volume = settings.volume * m_volume, .pitch = settings.pitch, .loop = settings.loop };
		play(*sound->clips()[m_rng() % sound->clips().size()]);
	}
}

void edt::sound_preview::tick()
{
	if (m_owner.empty()) return;
	const bool forgotten = m_while_asked && !std::exchange(m_asked, false);
	if (forgotten || (m_error.empty() && !refusal().empty())) {
		stop();
		return;
	}
	load();
}
