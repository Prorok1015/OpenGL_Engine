#include <snk/audio/aud_audio_system.h>
#include "aud_sound_bank.h"
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <functional>
#include <optional>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
	constexpr std::size_t k_max_waiting = 256;

	struct source_key
	{
		std::uint64_t set = 0;
		std::uint64_t world = 0;
		entt::entity entity = entt::null;

		bool operator==(const source_key&) const = default;
	};

	struct source_key_hash
	{
		std::size_t operator()(const source_key& key) const noexcept
		{
			std::size_t hash = std::hash<std::uint64_t>{}(key.set);
			for (const std::uint64_t part : { key.world, static_cast<std::uint64_t>(entt::to_integral(key.entity)) }) {
				hash = hash * 0x9E3779B97F4A7C15ull + std::hash<std::uint64_t>{}(part);
			}
			return hash;
		}
	};

	struct set_record
	{
		std::uint64_t set = 0;
		std::uint64_t epoch = 0;
		bool running = true;
		bool time_stands = false;
		bool seen = false;
	};

	struct voice
	{
		aud::mixer_voice sound = 0;
		std::uint64_t set = 0;
		// Empty for the voice of an audio_source.
		aud::voice_id id;
		const aud::sound_bank::sound* from = nullptr;
		aud::category group = aud::category::sfx;
		bool loop = false;
		bool unscaled = false;
		bool held = false;
		bool ending = false;
	};

	// One start of a sound, kept while it waits, so that it does not choose its file again.
	struct start_request
	{
		std::uint64_t set = 0;
		aud::voice_id id{};
		aud::sound_bank::sound* sound = nullptr;
		aud::play_params params{};
		bool unscaled = false;
		std::optional<std::size_t> clip{};
	};

	struct waiting_play
	{
		start_request start;
		float seconds = 0.f;
	};

	struct waiting_preload
	{
		std::uint64_t set = 0;
		aud::sound_bank::sound* sound = nullptr;
	};

	struct source_record
	{
		enum class phase : std::uint8_t { waiting, playing, ended };

		start_request start;
		res::tag sound;
		phase now = phase::waiting;
		aud::mixer_voice voice = 0;
		float volume = 1.f;
		// What the volume of the component is multiplied by, from the sound.
		float gain = 1.f;
		std::uint64_t frame = 0;
	};

	enum class start_outcome : std::uint8_t { started, wait, refused };

	struct started_voice
	{
		start_outcome outcome = start_outcome::refused;
		aud::mixer_voice voice = 0;
		float gain = 1.f;
	};

	float volume_of(const aud::audio_source& source)
	{
		return std::isfinite(source.volume) ? std::clamp(source.volume, 0.f, 4.f) : 0.f;
	}

	bool stops_with_time(aud::category group)
	{
		return group == aud::category::sfx || group == aud::category::voice;
	}
}

aud::sound_output::~sound_output() = default;

void aud::null_output::advance(mixer& voices, float seconds)
{
	const auto samples_in = [&voices](float time) {
		return static_cast<std::size_t>(time * static_cast<float>(voices.sample_rate())) * mixer::k_channels;
	};
	if (m_scratch.empty()) m_scratch.resize(samples_in(k_longest_seconds));
	voices.render(std::span{ m_scratch }.first(std::min(samples_in(std::clamp(seconds, 0.f, k_longest_seconds)), m_scratch.size())));
}

struct aud::audio_system::impl
{
	impl(res::resource_system& resources, ds::task_system& tasks) : bank(resources, tasks, k_default_pcm_budget)
	{
		voices.reserve(2 * k_max_voices);
	}

	set_record* find_set(std::uint64_t serial)
	{
		const auto it = std::ranges::find(sets, serial, &set_record::set);
		return it == sets.end() ? nullptr : &*it;
	}

	// 0..1.
	float random() { return static_cast<float>(rng() - rng.min()) / static_cast<float>(rng.max() - rng.min()); }

	void end_voice(voice& which, float fade_seconds)
	{
		if (which.ending) return;
		const auto fading = static_cast<std::size_t>(std::ranges::count(voices, true, &voice::ending));
		output_mixer->stop(which.sound, fading < k_max_voices ? fade_seconds : 0.f);
		which.ending = true;
		// It may have been what kept the others out.
		no_voice_to_take = false;
	}

	void end_voice(mixer_voice id, float fade_seconds)
	{
		const auto it = std::ranges::find(voices, id, &voice::sound);
		if (it != voices.end()) end_voice(*it, fade_seconds);
	}

	// The voices are in the order they started, so the first that fits is the oldest.
	template<class Fits>
	bool end_oldest(Fits&& fits)
	{
		const auto it = std::ranges::find_if(voices, [&](const voice& other) { return !other.ending && fits(other); });
		if (it == voices.end()) return false;
		end_voice(*it, k_cut_fade_seconds);
		return true;
	}

	std::size_t live_voices() const { return static_cast<std::size_t>(std::ranges::count(voices, false, &voice::ending)); }

	bool make_room(const start_request& start, int max_instances)
	{
		const bool from_source = !start.id;
		const auto same = [&](const voice& other) { return !other.ending && other.set == start.set && other.from == start.sound; };
		if (std::ranges::count_if(voices, same) >= max_instances) {
			// A source never pushes another out: a level with more of them than voices would swap them every frame.
			if (from_source || !end_oldest([&](const voice& other) { return other.id && same(other); })) return false;
		}
		if (live_voices() < k_max_voices) return true;
		if (!std::exchange(voices_said, true)) {
			egLOG_WARN("audio", "more than {} sounds at once: the oldest short ones end early, and what finds no place does not play", k_max_voices);
		}
		no_voice_to_take = !end_oldest([](const voice& other) { return !other.loop; });
		return !no_voice_to_take;
	}

	started_voice start(start_request& request)
	{
		if (no_voice_to_take && !request.id) return { .outcome = start_outcome::wait };
		switch (bank.poll(*request.sound)) {
		case sound_bank::state::loading: return { .outcome = start_outcome::wait };
		case sound_bank::state::failed: return {};
		case sound_bank::state::ready: break;
		}
		const sound_resource& loaded = *request.sound->loaded;
		const sound_desc& settings = loaded.settings();
		const std::size_t files = loaded.clips().size();
		if (!request.clip || *request.clip >= files) {
			request.clip = std::min(static_cast<std::size_t>(random() * static_cast<float>(files)), files - 1);
		}
		const sound_bank::pcm_result decoded = bank.pcm_of(loaded.clips()[*request.clip]);
		if (decoded.status == sound_bank::pcm_state::decoding) return { .outcome = start_outcome::wait };
		const start_outcome no_place = settings.loop ? start_outcome::wait : start_outcome::refused;
		if (decoded.status == sound_bank::pcm_state::no_room) return { .outcome = no_place };
		if (decoded.status == sound_bank::pcm_state::failed) return {};
		if (!make_room(request, settings.max_instances)) return { .outcome = no_place };

		const set_record* set = find_set(request.set);
		voice made{ .set = request.set, .id = request.id, .from = request.sound, .group = settings.category, .loop = settings.loop,
			.unscaled = request.unscaled };
		made.held = !set || stands(*set, made);
		const float gain = settings.volume * (1.f - settings.volume_jitter * random());
		const float pitch = settings.pitch * (1.f + settings.pitch_jitter * (2.f * random() - 1.f));
		made.sound = output_mixer->start(decoded.pcm, { .group = settings.category, .volume = gain * request.params.volume,
			.pitch = pitch * request.params.pitch, .loop = settings.loop, .fade_in_seconds = request.params.fade_in_seconds, .paused = made.held });
		if (made.sound == 0) return {};
		voices.push_back(made);
		return { start_outcome::started, made.sound, gain };
	}

	static bool stands(const set_record& set, const voice& which)
	{
		return !set.running || (set.time_stands && !which.unscaled && stops_with_time(which.group));
	}

	void stop_play(std::uint64_t set, voice_id id, float fade_seconds)
	{
		std::erase_if(waiting, [&](const waiting_play& play) { return play.start.set == set && play.start.id == id; });
		const auto it = std::ranges::find_if(voices, [&](const voice& other) { return other.set == set && other.id == id; });
		if (it != voices.end()) end_voice(*it, std::max(fade_seconds, k_cut_fade_seconds));
	}

	void drop_set(std::uint64_t set)
	{
		std::erase_if(waiting, [set](const waiting_play& play) { return play.start.set == set; });
		std::erase_if(preloads, [set](const waiting_preload& preload) { return preload.set == set; });
		for (voice& other : voices) {
			if (other.set == set) end_voice(other, k_cut_fade_seconds);
		}
		std::erase_if(sources, [set](const auto& entry) { return entry.first.set == set; });
	}

	void run(const sound_command& command, const set_sound_state& state)
	{
		switch (command.what) {
		case sound_command::kind::stop:
			stop_play(state.set, command.voice, command.fade_seconds);
			return;
		case sound_command::kind::preload:
			if (waits_too_many(preloads.size())) return;
			preloads.push_back({ .set = state.set, .sound = &bank.get(command.sound) });
			return;
		case sound_command::kind::play: {
			if (waits_too_many(waiting.size())) return;
			const auto world = std::ranges::find(state.worlds, command.world, &world_sound_state::world);
			waiting.push_back({ .start = { .set = state.set, .id = command.voice, .sound = &bank.get(command.sound), .params = command.params,
				.unscaled = world != state.worlds.end() && world->unscaled } });
			return;
		}
		}
	}

	bool waits_too_many(std::size_t waiting_now)
	{
		if (waiting_now < k_max_waiting) return false;
		if (!std::exchange(waiting_said, true)) {
			egLOG_WARN("audio", "more than {} sounds wait to be loaded, the rest are dropped", k_max_waiting);
		}
		return true;
	}

	bool still_waits(waiting_play& play, float seconds)
	{
		const bool late = play.seconds > k_latest_start_seconds;
		if (late && bank.poll(*play.start.sound) == sound_bank::state::ready && !play.start.sound->loaded->settings().loop) return false;
		if (const set_record* set = find_set(play.start.set); set && set->running) {
			play.seconds += std::min(seconds, null_output::k_longest_seconds);
		}
		return start(play.start).outcome == start_outcome::wait;
	}

	void start_waiting(float seconds)
	{
		std::size_t kept = 0;
		for (std::size_t i = 0; i < waiting.size(); ++i) {
			if (!still_waits(waiting[i], seconds)) continue;
			if (kept != i) waiting[kept] = std::move(waiting[i]);
			++kept;
		}
		waiting.resize(kept);
		std::erase_if(preloads, [&](const waiting_preload& preload) {
			const sound_bank::state loaded = bank.poll(*preload.sound);
			if (loaded == sound_bank::state::loading) return false;
			if (loaded == sound_bank::state::ready) {
				for (const auto& clip : preload.sound->loaded->clips()) bank.pcm_of(clip);
			}
			return true;
		});
	}

	void end_gone_sources()
	{
		std::erase_if(sources, [this](const auto& entry) {
			if (entry.second.frame == frame) return false;
			end_voice(entry.second.voice, k_cut_fade_seconds);
			return true;
		});
	}

	void hold_voices()
	{
		for (voice& other : voices) {
			const set_record* set = other.ending ? nullptr : find_set(other.set);
			if (!set) continue;
			if (const bool held = stands(*set, other); held != other.held) {
				output_mixer->set_paused(other.sound, held);
				other.held = held;
			}
		}
	}

	// Before the mixer: a decoded file is dropped only once no voice holds it. Destroyed after it.
	sound_bank bank;
	std::unique_ptr<mixer> output_mixer;
	std::unique_ptr<sound_output> output = std::make_unique<null_output>();
	std::vector<set_record> sets;
	std::optional<std::uint64_t> current_set;
	std::vector<sound_command> commands;
	std::vector<voice> voices;
	std::vector<waiting_play> waiting;
	std::vector<waiting_preload> preloads;
	std::unordered_map<source_key, source_record, source_key_hash> sources;
	// Its own, so that sounds never move the random numbers of the game (EPIC-75 section 9).
	std::minstd_rand rng;
	std::uint64_t frame = 0;
	// All voices are taken by sounds that do not give way; until one ends.
	bool no_voice_to_take = false;
	bool voices_said = false;
	bool waiting_said = false;
};

aud::audio_system::audio_system(res::resource_system& resources, ds::task_system& tasks)
	: m_impl(std::make_unique<impl>(resources, tasks))
{
	try {
		m_impl->output_mixer = std::make_unique<mixer>();
	} catch (const std::exception& error) {
		egLOG_ERROR("audio", "the game has no sound: {}", error.what());
	}
}

aud::audio_system::~audio_system() = default;

void aud::audio_system::set_output(std::unique_ptr<sound_output> output)
{
	m_impl->output = output ? std::move(output) : std::make_unique<null_output>();
}

void aud::audio_system::set_pcm_budget(std::size_t bytes)
{
	m_impl->bank.set_budget(bytes);
}

void aud::audio_system::begin_frame()
{
	++m_impl->frame;
	m_impl->current_set.reset();
	for (set_record& set : m_impl->sets) set.seen = false;
}

void aud::audio_system::update_set(const set_sound_state& state)
{
	impl& self = *m_impl;
	ASSERT_MSG(state.queue, "audio_system::update_set without the queue of the set");
	if (!state.queue) return;
	state.queue->take(self.commands);
	if (!self.output_mixer) return;

	set_record* set = self.find_set(state.set);
	if (!set) {
		set = &self.sets.emplace_back(set_record{ .set = state.set, .epoch = state.queue->worlds_epoch() });
	} else if (set->epoch != state.queue->worlds_epoch()) {
		self.drop_set(state.set);
		set->epoch = state.queue->worlds_epoch();
	}
	set->running = state.running;
	set->time_stands = state.time_stands;
	set->seen = true;
	self.current_set = state.set;
	for (const sound_command& command : self.commands) self.run(command, state);
}

void aud::audio_system::update_source(const world_sound_state& world, entt::entity entity, const audio_source& source)
{
	impl& self = *m_impl;
	if (!self.output_mixer || !self.current_set) return;
	if (!source.playing || !source.sound.is_valid()) return;

	auto [it, added] = self.sources.try_emplace({ *self.current_set, world.world, entity });
	source_record& record = it->second;
	record.frame = self.frame;
	const float volume = volume_of(source);
	if (added || record.sound != source.sound) {
		self.end_voice(record.voice, k_cut_fade_seconds);
		record = source_record{ .start = { .set = *self.current_set, .sound = &self.bank.get(source.sound) }, .sound = source.sound,
			.volume = volume, .frame = self.frame };
	}
	record.start.unscaled = world.unscaled;

	if (record.now == source_record::phase::playing && !self.output_mixer->has_voice(record.voice)) {
		record.now = source_record::phase::ended;
		record.voice = 0;
	}
	if (record.now == source_record::phase::playing && record.volume != volume) {
		self.output_mixer->set_volume(record.voice, record.gain * volume);
	}
	record.volume = volume;
	if (record.now != source_record::phase::waiting) return;

	record.start.params.volume = volume;
	const started_voice started = self.start(record.start);
	if (started.outcome != start_outcome::started) return;
	record.now = source_record::phase::playing;
	record.voice = started.voice;
	record.gain = started.gain;
}

void aud::audio_system::end_frame(float seconds)
{
	impl& self = *m_impl;
	if (!self.output_mixer) return;
	std::erase_if(self.sets, [&self](const set_record& set) {
		if (!set.seen) self.drop_set(set.set);
		return !set.seen;
	});
	self.end_gone_sources();
	self.start_waiting(seconds);
	self.hold_voices();
	if (!self.voices.empty()) {
		self.output->advance(*self.output_mixer, seconds);
		self.output_mixer->collect();
		if (std::erase_if(self.voices, [&self](const voice& other) { return !self.output_mixer->has_voice(other.sound); }) > 0) {
			self.no_voice_to_take = false;
		}
	}
	if (self.sets.empty()) self.bank.clear();
}

aud::audio_stats aud::audio_system::stats() const
{
	const impl& self = *m_impl;
	return {
		.voices = self.live_voices(),
		.held = static_cast<std::size_t>(std::ranges::count_if(self.voices, [](const voice& other) { return !other.ending && other.held; })),
		.waiting = self.waiting.size(),
		.sources = self.sources.size(),
		.pcm_bytes = self.bank.pcm_bytes(),
	};
}
