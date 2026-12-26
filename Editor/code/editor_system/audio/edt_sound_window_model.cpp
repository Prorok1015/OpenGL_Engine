#include "edt_sound_window_model.h"
#include <snk/common/text_escape.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <utility>

namespace
{
	constexpr std::size_t k_max_error_bytes = 500;

	std::string bytes_text(std::size_t bytes)
	{
		constexpr double k_kb = 1024.0;
		const double kb = static_cast<double>(bytes) / k_kb;
		if (kb < 10.0) return std::format("{:.1f} KB", kb);
		if (kb < k_kb) return std::format("{:.0f} KB", kb);
		return std::format("{:.1f} MB", kb / k_kb);
	}

	std::string clock_text(double seconds)
	{
		const auto tenths = static_cast<std::int64_t>(std::max(seconds, 0.0) * 10.0);
		return std::format("{}:{:02}.{}", tenths / 600, tenths / 10 % 60, tenths % 10);
	}
}

std::string edt::sound_position_text(double position_seconds, double length_seconds)
{
	return std::format("{} / {}", clock_text(position_seconds), clock_text(length_seconds));
}

void edt::sound_file_facts::show(const std::vector<res::tag>& files)
{
	const auto shown = [](const std::unique_ptr<item>& known) -> const res::tag& { return known->file; };
	if (std::ranges::equal(m_items, files, {}, shown)) return;
	for (const auto& gone : m_items) m_resources.unwatch(gone->file, gone.get());
	m_items.clear();
	for (const res::tag& file : files) {
		item& added = *m_items.emplace_back(std::make_unique<item>());
		added.file = file;
		if (file.is_valid()) m_resources.watch(file, &added, [&added](const res::tag&) { added.stale = true; });
	}
}

void edt::sound_file_facts::update()
{
	for (const auto& entry : m_items) {
		item& shown = *entry;
		if (std::exchange(shown.stale, false)) {
			shown.known = {};
			if (shown.file.is_valid()) {
				shown.handle = m_resources.require<aud::clip_resource>(shown.file);
			} else {
				shown.known = { .now = fact::state::failed, .info = {}, .file_bytes = 0, .error = "no file is chosen" };
			}
		}
		if (!shown.handle.is_valid()) continue;
		if (shown.handle.has_error()) {
			shown.known = { .now = fact::state::failed, .info = {}, .file_bytes = 0,
				.error = text_escape::escaped_message(shown.handle.error_text(), k_max_error_bytes) };
		} else if (shown.handle.is_ready()) {
			const auto file = shown.handle.get();
			shown.known = { .now = fact::state::ready, .info = file->info(), .file_bytes = file->file()->size(), .error = {} };
		} else {
			continue;
		}
		shown.handle = {};
	}
}

edt::sound_window_model::sound_window_model(sound_preview& preview, res::resource_system& resources, std::string owner)
	: m_preview(preview)
	, m_owner(std::move(owner))
	, m_facts(resources)
{
}

edt::sound_window_model::~sound_window_model()
{
	m_preview.stop(m_owner);
}

void edt::sound_window_model::set_file(const res::tag& file)
{
	aud::sound_desc alone;
	alone.clips = { file };
	set_sound(std::move(alone));
}

void edt::sound_window_model::set_sound(aud::sound_desc sound)
{
	const bool plays = status().active();
	const res::tag before = m_selected < files().size() ? files()[m_selected] : res::tag{};
	const bool loop = m_sound.loop;
	m_sound = std::move(sound);
	m_facts.show(files());

	const auto same = std::ranges::find(files(), before);
	if (same != files().end()) {
		m_selected = static_cast<std::size_t>(same - files().begin());
	} else {
		m_selected = files().empty() ? 0 : std::min(m_selected, files().size() - 1);
	}
	if (!plays) return;
	if (files().empty()) {
		m_preview.stop(m_owner);
	} else if (loop != m_sound.loop || files()[m_selected] != before) {
		play();
	} else {
		m_preview.change(m_owner, m_sound.volume, m_sound.pitch);
	}
}

void edt::sound_window_model::update()
{
	m_facts.update();
}

void edt::sound_window_model::select(std::size_t index)
{
	if (index >= files().size() || index == m_selected) return;
	const bool plays = status().active();
	m_selected = index;
	if (plays) play();
}

std::string edt::sound_window_model::format_text(std::size_t index) const
{
	const sound_file_facts::fact& known = m_facts.of(index);
	if (known.now == sound_file_facts::fact::state::loading) return "loading...";
	if (known.now == sound_file_facts::fact::state::failed) return {};
	const double seconds = static_cast<double>(known.info.frames) / known.info.sample_rate;
	return std::format("{:.2f} s, {} Hz, {}", seconds, known.info.sample_rate, known.info.channels == 1 ? "mono" : "stereo");
}

std::string edt::sound_window_model::size_text(std::size_t index) const
{
	const sound_file_facts::fact& known = m_facts.of(index);
	if (known.now != sound_file_facts::fact::state::ready) return {};
	return std::format("file {}, decoded {}, plays {}", bytes_text(known.file_bytes), bytes_text(aud::decoded_bytes(known.info)),
		aud::is_streamed(m_sound, known.info) ? "as a stream" : "from memory");
}

std::string edt::sound_window_model::refusal() const
{
	if (files().empty()) return "The sound has no file: add one to 'clips'.";
	if (!m_facts.of(m_selected).error.empty()) return "The file cannot be played: see below.";
	return m_preview.refusal();
}

void edt::sound_window_model::play()
{
	m_preview.play_file(m_owner, files()[m_selected], { .volume = m_sound.volume, .pitch = m_sound.pitch, .loop = m_sound.loop });
}

void edt::sound_window_model::toggle()
{
	if (status().active()) {
		m_preview.stop(m_owner);
	} else if (refusal().empty()) {
		play();
	}
}
