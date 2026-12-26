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
#include <string>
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
		std::string name{};
		std::uint64_t epoch = 0;
		bool running = true;
		bool time_stands = false;
		bool seen = false;
		// This frame is its first after a restore.
		bool restored = false;
		bool full_said = false;
	};

	struct voice
	{
		aud::mixer_voice sound = 0;
		std::uint64_t set = 0;
		// Empty for the voice of an audio_source.
		aud::voice_id id{};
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
		// It is or may be a loop that takes the next free place: sources leave it one.
		bool takes_place = false;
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
		// Of the time it ran while its file found no room.
		float no_room_seconds = 0.f;
		// It played before a restore: without a loop it is not heard again.
		bool restored = false;
		std::uint64_t frame = 0;
	};

	enum class start_outcome : std::uint8_t
	{
		started,
		// It loads or is decoded, or is a loop without a free place.
		wait,
		// Loaded, but its sources already play it max_instances times.
		no_instance,
		// Its decoded file does not fit into the budget now.
		no_room,
		// Without a loop, and no voice for it: too late when there is one.
		no_voice,
		// Until its files change.
		broken,
	};

	struct started_voice
	{
		start_outcome outcome = start_outcome::broken;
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
		const auto fading = static_cast<std::size_t>(std::ranges::count(voices, true, &voice::ending));
		output_mixer->stop(which.sound, which.ending || fading < k_max_voices ? fade_seconds : 0.f);
		which.ending = true;
	}

	void end_voice(mixer_voice id, float fade_seconds)
	{
		const auto it = std::ranges::find(voices, id, &voice::sound);
		if (it != voices.end()) end_voice(*it, fade_seconds);
	}

	// The voices are in the order they started, so the first that fits is the oldest.
	template<class Fits>
	voice* oldest(Fits&& fits)
	{
		const auto it = std::ranges::find_if(voices, [&](const voice& other) { return !other.ending && fits(other); });
		return it == voices.end() ? nullptr : &*it;
	}

	std::size_t live_voices() const { return static_cast<std::size_t>(std::ranges::count(voices, false, &voice::ending)); }

	std::size_t live_loops() const
	{
		return static_cast<std::size_t>(std::ranges::count_if(voices, [](const voice& other) { return other.loop && !other.ending; }));
	}

	// Of the loops a request may find in the way.
	std::size_t loops_before(const start_request& start) const { return live_loops() + (start.id ? 0 : places_taken); }

	void say_full(std::uint64_t of_set)
	{
		set_record* set = find_set(of_set);
		if (!set || std::exchange(set->full_said, true)) return;
		egLOG_WARN("audio", "set '{}': no free voice, {} sounds play, {} of them loops (at most {} voices, {} loops): the oldest short ones end early, a loop waits",
			set->name, live_voices(), live_loops(), k_max_voices, k_max_loops);
	}

	// Ends what must give way, once it is sure that this is enough. `started`: there is room.
	start_outcome make_room(const start_request& start, const sound_desc& settings)
	{
		const auto same = [&](const voice& other) { return !other.ending && other.set == start.set && other.from == start.sound; };
		voice* pushed = nullptr;
		if (std::ranges::count_if(voices, same) >= settings.max_instances) {
			// A source never pushes another out: a level with more of them than voices would swap them every frame.
			if (start.id) pushed = oldest([&](const voice& other) { return other.id && same(other); });
			if (!pushed) return settings.loop ? start_outcome::no_instance : start_outcome::no_voice;
		}
		if (settings.loop && loops_before(start) - (pushed && pushed->loop ? 1 : 0) >= k_max_loops) {
			say_full(start.set);
			return start_outcome::wait;
		}
		voice* cut = nullptr;
		if (live_voices() - (pushed ? 1 : 0) >= k_max_voices) {
			say_full(start.set);
			cut = oldest([&](const voice& other) { return !other.loop && &other != pushed; });
			if (!cut) return settings.loop ? start_outcome::wait : start_outcome::no_voice;
		}
		if (pushed) end_voice(*pushed, k_cut_fade_seconds);
		if (cut) end_voice(*cut, k_cut_fade_seconds);
		return start_outcome::started;
	}

	started_voice start(start_request& request)
	{
		switch (bank.poll(*request.sound)) {
		case sound_bank::state::loading: return { .outcome = start_outcome::wait };
		case sound_bank::state::failed: return {};
		case sound_bank::state::ready: break;
		}
		const sound_resource& loaded = *request.sound->loaded;
		const sound_desc& settings = loaded.settings();
		if (settings.loop && !request.id && loops_before(request) >= k_max_loops) {
			say_full(request.set);
			return { .outcome = start_outcome::wait };
		}
		const std::size_t files = loaded.clips().size();
		if (!request.clip || *request.clip >= files) {
			request.clip = std::min(static_cast<std::size_t>(random() * static_cast<float>(files)), files - 1);
		}
		const sound_bank::pcm_result decoded = bank.pcm_of(loaded.clips()[*request.clip]);
		if (decoded.status == sound_bank::pcm_state::decoding) return { .outcome = start_outcome::wait };
		if (decoded.status == sound_bank::pcm_state::no_room) return { .outcome = start_outcome::no_room };
		if (decoded.status == sound_bank::pcm_state::failed) return {};
		if (const start_outcome room = make_room(request, settings); room != start_outcome::started) return { .outcome = room };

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

	bool still_waits(waiting_play& play)
	{
		const bool late = play.seconds > k_latest_start_seconds;
		if (late && bank.poll(*play.start.sound) == sound_bank::state::ready && !play.start.sound->loaded->settings().loop) return false;
		if (const set_record* set = find_set(play.start.set); set && set->running) {
			play.seconds += frame_seconds;
		}
		const start_outcome outcome = start(play.start).outcome;
		play.takes_place = outcome == start_outcome::wait
			&& (play.start.sound->status != sound_bank::state::ready || play.start.sound->loaded->settings().loop);
		return outcome == start_outcome::wait || outcome == start_outcome::no_room || outcome == start_outcome::no_instance;
	}

	// Before the sources of the set: a loop play() asks for, the new music after the old one, would lose every place to them.
	void start_waiting(std::uint64_t set)
	{
		std::size_t kept = 0;
		for (std::size_t i = 0; i < waiting.size(); ++i) {
			if (waiting[i].start.set == set && !still_waits(waiting[i])) continue;
			if (kept != i) waiting[kept] = std::move(waiting[i]);
			++kept;
		}
		waiting.resize(kept);
		places_taken = static_cast<std::size_t>(std::ranges::count(waiting, true, &waiting_play::takes_place));
	}

	void start_preloads()
	{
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
			const set_record* set = find_set(other.set);
			if (!set) continue;
			if (other.ending) {
				// The mixer cannot hold a fade out.
				if (stands(*set, other)) end_voice(other, k_cut_fade_seconds);
				continue;
			}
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
	std::size_t places_taken = 0;
	// The time of the last frame, as far as it counts.
	float frame_seconds = 0.f;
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
		set = &self.sets.emplace_back(set_record{ .set = state.set, .name = state.queue->set_name(), .epoch = state.queue->worlds_epoch() });
	} else if (set->epoch != state.queue->worlds_epoch()) {
		self.drop_set(state.set);
		set->epoch = state.queue->worlds_epoch();
		set->full_said = false;
	}
	set->restored = state.queue->take_restored();
	set->running = state.running;
	set->time_stands = state.time_stands;
	set->seen = true;
	self.current_set = state.set;
	for (const sound_command& command : self.commands) self.run(command, state);
	self.start_waiting(state.set);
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
			.volume = volume, .restored = added && self.find_set(*self.current_set)->restored, .frame = self.frame };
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

	if (record.restored) {
		if (self.bank.poll(*record.start.sound) != sound_bank::state::ready) return;
		record.restored = false;
		if (!record.start.sound->loaded->settings().loop) {
			record.now = source_record::phase::ended;
			return;
		}
	}

	record.start.params.volume = volume;
	const started_voice started = self.start(record.start);
	switch (started.outcome) {
	case start_outcome::started:
		record.now = source_record::phase::playing;
		record.voice = started.voice;
		record.gain = started.gain;
		return;
	case start_outcome::no_voice:
		record.now = source_record::phase::ended;
		return;
	case start_outcome::no_room:
		if (record.start.sound->loaded->settings().loop) return;
		if (self.find_set(*self.current_set)->running) record.no_room_seconds += self.frame_seconds;
		if (record.no_room_seconds > k_latest_start_seconds) record.now = source_record::phase::ended;
		return;
	case start_outcome::wait:
	case start_outcome::no_instance:
	case start_outcome::broken:
		return;
	}
}

void aud::audio_system::end_frame(float seconds)
{
	impl& self = *m_impl;
	if (!self.output_mixer) return;
	self.frame_seconds = std::clamp(seconds, 0.f, null_output::k_longest_seconds);
	std::erase_if(self.sets, [&self](const set_record& set) {
		if (!set.seen) self.drop_set(set.set);
		return !set.seen;
	});
	self.end_gone_sources();
	self.start_preloads();
	self.bank.finish_decoded();
	self.hold_voices();
	if (!self.voices.empty()) {
		self.output->advance(*self.output_mixer, seconds);
		self.output_mixer->collect();
		const std::size_t gone = std::erase_if(self.voices, [&self](const voice& other) { return !self.output_mixer->has_voice(other.sound); });
		if (gone > 0) self.bank.voice_gone();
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
