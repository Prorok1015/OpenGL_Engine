#include <snk/audio/aud_command_queue.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
	constexpr float k_max_volume = 4.f;
	constexpr float k_min_pitch = 0.25f;
	constexpr float k_max_pitch = 4.f;

	const aud::sound_port* port_of(const entt::registry& world, std::string_view call)
	{
		ASSERT_MSG(!ds::task_system::on_worker(), "aud::{}: main thread only (a task asks from its then_main continuation)", call);
		const auto* port = world.ctx().find<aud::sound_port>();
		if (port && port->queue) return port;
		egLOG_WARN("audio", "aud::{}: the world belongs to no set", call);
		return nullptr;
	}
}

aud::voice_id aud::play(const entt::registry& world, const res::tag& sound, const play_params& params)
{
	const sound_port* port = port_of(world, "play");
	return port ? port->queue->play(port->world, sound, params) : voice_id{};
}

bool aud::stop(const entt::registry& world, voice_id voice, float fade_seconds)
{
	const sound_port* port = port_of(world, "stop");
	return port && port->queue->stop(port->world, voice, fade_seconds);
}

bool aud::preload(const entt::registry& world, const res::tag& sound)
{
	const sound_port* port = port_of(world, "preload");
	return port && port->queue->preload(port->world, sound);
}

bool aud::command_queue::accepts(const res::tag* sound)
{
	if (!m_open) {
		if (!std::exchange(m_closed_said, true)) {
			egLOG_WARN("audio", "the set '{}' plays no sound here (it is edited or a preview)", m_set_name);
		}
		return false;
	}
	if (sound && !sound->is_valid()) {
		egLOG_WARN("audio", "set '{}': a sound was asked for without a name", m_set_name);
		return false;
	}
	return true;
}

bool aud::command_queue::has_room(std::size_t& used, std::size_t limit)
{
	if (used < limit) {
		++used;
		return true;
	}
	if (!std::exchange(m_full_said, true)) {
		egLOG_WARN("audio", "set '{}': more than {} sound commands in one frame, the rest are dropped", m_set_name, limit);
	}
	return false;
}

aud::voice_id aud::command_queue::play(std::uint64_t world, const res::tag& sound, const play_params& params)
{
	if (!accepts(&sound)) return {};
	if (!std::isfinite(params.volume) || !std::isfinite(params.pitch) || !std::isfinite(params.fade_in_seconds)) {
		egLOG_WARN("audio", "set '{}': '{}' was not played: its volume, pitch or fade is no number", m_set_name, sound.view());
		return {};
	}
	if (!has_room(m_starts, k_max_starts)) return {};
	sound_command command{ .what = sound_command::kind::play, .voice = { ++m_last_voice }, .sound = sound, .params = params, .world = world };
	command.params.volume = std::clamp(params.volume, 0.f, k_max_volume);
	command.params.pitch = std::clamp(params.pitch, k_min_pitch, k_max_pitch);
	m_commands.push_back(std::move(command));
	return { m_last_voice };
}

bool aud::command_queue::stop(std::uint64_t world, voice_id voice, float fade_seconds)
{
	if (!voice || !accepts(nullptr) || !has_room(m_stops, k_max_stops)) return false;
	m_commands.push_back({ .what = sound_command::kind::stop, .voice = voice,
		.fade_seconds = std::isfinite(fade_seconds) ? fade_seconds : 0.f, .world = world });
	return true;
}

bool aud::command_queue::preload(std::uint64_t world, const res::tag& sound)
{
	if (!accepts(&sound) || !has_room(m_starts, k_max_starts)) return false;
	m_commands.push_back({ .what = sound_command::kind::preload, .sound = sound, .world = world });
	return true;
}

void aud::command_queue::set_open(bool open)
{
	if (m_open == open) return;
	m_open = open;
	m_closed_said = false;
	if (!open) drop_worlds();
}

void aud::command_queue::drop_worlds()
{
	m_commands.clear();
	m_starts = 0;
	m_stops = 0;
	++m_worlds_epoch;
}

void aud::command_queue::take(std::vector<sound_command>& out)
{
	out.clear();
	std::swap(out, m_commands);
	m_starts = 0;
	m_stops = 0;
}
