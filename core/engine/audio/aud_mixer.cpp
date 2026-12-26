#include <snk/audio/aud_mixer.h>
#include <snk/audio/aud_pcm_stream.h>
#include <snk/common/logger/engine_log.h>
#include <miniaudio.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace
{
	constexpr float k_gain_smooth_seconds = 0.02f;

	bool is_gain(float value) { return std::isfinite(value) && value >= 0.f; }
	bool is_pitch(float value) { return std::isfinite(value) && value > 0.f; }

	void require(ma_result result, const char* what)
	{
		if (result != MA_SUCCESS) {
			throw std::runtime_error(std::string{ "audio mixer: " } + what + ": " + ma_result_description(result));
		}
	}

	// How miniaudio reads a pcm_stream.
	struct stream_source
	{
		ma_data_source_base base{};
		aud::pcm_stream* stream = nullptr;
	};

	ma_result read_stream(ma_data_source* source, void* out, ma_uint64 frames, ma_uint64* got)
	{
		aud::pcm_stream& stream = *static_cast<stream_source*>(source)->stream;
		const std::span samples{ static_cast<std::int16_t*>(out), static_cast<std::size_t>(frames) * stream.channels() };
		*got = stream.read(samples);
		return *got == 0 ? MA_AT_END : MA_SUCCESS;
	}

	ma_result seek_stream(ma_data_source*, ma_uint64) { return MA_NOT_IMPLEMENTED; }

	ma_result format_of_stream(ma_data_source* source, ma_format* format, ma_uint32* channels, ma_uint32* rate, ma_channel* map, std::size_t map_size)
	{
		const aud::pcm_stream& stream = *static_cast<stream_source*>(source)->stream;
		if (format) *format = ma_format_s16;
		if (channels) *channels = stream.channels();
		if (rate) *rate = stream.sample_rate();
		if (map) ma_channel_map_init_standard(ma_standard_channel_map_default, map, map_size, stream.channels());
		return MA_SUCCESS;
	}

	constexpr ma_data_source_vtable k_stream_calls{ read_stream, seek_stream, format_of_stream, nullptr, nullptr, nullptr, 0 };

	// The structs of miniaudio point into themselves: they are never moved.
	struct voice_state
	{
		voice_state() = default;
		~voice_state()
		{
			// Waits for the block being mixed: nothing reads the source after it.
			if (initialized) ma_sound_uninit(&sound);
			if (stream) ma_data_source_uninit(&stream_reader);
		}
		voice_state(const voice_state&) = delete;
		voice_state& operator=(const voice_state&) = delete;

		std::shared_ptr<const aud::pcm_buffer> pcm;
		ma_audio_buffer_ref source{};
		std::shared_ptr<aud::pcm_stream> stream;
		stream_source stream_reader;
		ma_sound sound{};
		bool initialized = false;
		bool stopping = false;
		// On the clock of the engine.
		ma_uint64 stops_at = 0;
		bool paused = false;
	};

	bool has_ended(const voice_state& voice)
	{
		return ma_sound_at_end(&voice.sound) || (voice.stopping && !ma_sound_is_playing(&voice.sound));
	}
}

struct aud::mixer::impl
{
	explicit impl(std::uint32_t rate) : sample_rate(rate)
	{
		ma_engine_config config = ma_engine_config_init();
		config.noDevice = MA_TRUE;
		config.channels = k_channels;
		config.sampleRate = sample_rate;
		config.defaultVolumeSmoothTimeInPCMFrames = static_cast<ma_uint32>(frames_of(k_gain_smooth_seconds));
		require(ma_engine_init(&config, &engine), "the engine");
		try {
			for (ma_sound_group& group : groups) {
				ma_sound_group_config group_config = ma_sound_group_config_init_2(&engine);
				group_config.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH;
				if (groups_made > k_master) group_config.pInitialAttachment = &groups[k_master];
				require(ma_sound_group_init_ex(&engine, &group_config, &group), "a volume group");
				++groups_made;
			}
		} catch (...) {
			release();
			throw;
		}
	}
	~impl() { release(); }
	impl(const impl&) = delete;
	impl& operator=(const impl&) = delete;

	void release()
	{
		voices.clear();
		while (groups_made > 0) ma_sound_group_uninit(&groups[--groups_made]);
		ma_engine_uninit(&engine);
	}

	ma_uint64 frames_of(float seconds) const
	{
		constexpr float k_longest_seconds = 3600.f;
		if (!(seconds > 0.f)) return 0;
		return static_cast<ma_uint64>(static_cast<double>(std::min(seconds, k_longest_seconds)) * sample_rate);
	}

	voice_state* find(mixer_voice id)
	{
		const auto it = voices.find(id);
		return it == voices.end() ? nullptr : it->second.get();
	}

	ma_sound_group& group_of(category group) { return groups[1 + static_cast<std::size_t>(group)]; }

	// A group of its own, not ma_engine_set_volume: that one jumps to the new volume and clicks.
	static constexpr std::size_t k_master = 0;

	mixer_voice start(std::unique_ptr<voice_state> voice, ma_result made, const voice_options& options, bool loop)
	{
		if (!is_gain(options.volume) || !is_pitch(options.pitch)
			|| static_cast<std::size_t>(options.group) >= k_category_count) {
			egLOG_ERROR("audio", "a sound was not started: volume {}, pitch {}, category {}", options.volume, options.pitch,
				static_cast<int>(options.group));
			return 0;
		}
		if (made == MA_SUCCESS) {
			ma_sound_config config = ma_sound_config_init_2(&engine);
			config.pDataSource = voice->stream ? static_cast<ma_data_source*>(&voice->stream_reader) : &voice->source;
			// Null: the output of the engine itself.
			config.pInitialAttachment = options.past_gains ? nullptr : &group_of(options.group);
			config.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | (loop ? MA_SOUND_FLAG_LOOPING : 0);
			made = ma_sound_init_ex(&engine, &config, &voice->sound);
		}
		if (made != MA_SUCCESS) {
			egLOG_ERROR("audio", "a sound was not started: {}", ma_result_description(made));
			return 0;
		}
		voice->initialized = true;

		ma_sound_set_volume(&voice->sound, options.volume);
		ma_sound_set_pitch(&voice->sound, options.pitch);
		if (const ma_uint64 fade = frames_of(options.fade_in_seconds); fade > 0) {
			ma_sound_set_fade_in_pcm_frames(&voice->sound, 0.f, 1.f, fade);
		}
		voice->paused = options.paused;
		if (!options.paused) ma_sound_start(&voice->sound);

		const mixer_voice id = ++last_id;
		voices.emplace(id, std::move(voice));
		return id;
	}

	std::uint32_t sample_rate;
	ma_engine engine{};
	std::array<ma_sound_group, 1 + k_category_count> groups{};
	std::size_t groups_made = 0;
	std::unordered_map<mixer_voice, std::unique_ptr<voice_state>> voices;
	mixer_voice last_id = 0;
};

aud::mixer::mixer(std::uint32_t sample_rate) : m_impl(std::make_unique<impl>(sample_rate)) {}

aud::mixer::~mixer() = default;

std::uint32_t aud::mixer::sample_rate() const
{
	return m_impl->sample_rate;
}

aud::mixer_voice aud::mixer::start(std::shared_ptr<const pcm_buffer> sound, const voice_options& options)
{
	if (!sound || sound->channels < 1 || sound->channels > 2 || sound->sample_rate == 0 || sound->samples.empty()
		|| sound->samples.size() % sound->channels != 0) {
		egLOG_ERROR("audio", "a sound was not started: it needs whole frames of 1 or 2 channels and a sample rate");
		return 0;
	}
	auto voice = std::make_unique<voice_state>();
	voice->pcm = std::move(sound);
	const pcm_buffer& pcm = *voice->pcm;
	const ma_result result = ma_audio_buffer_ref_init(ma_format_s16, pcm.channels, pcm.samples.data(), pcm.frames(), &voice->source);
	// ma_audio_buffer_ref_init takes no rate; at 0 the sound would play at the rate of the mixer.
	voice->source.sampleRate = pcm.sample_rate;
	return m_impl->start(std::move(voice), result, options, options.loop);
}

aud::mixer_voice aud::mixer::start_stream(std::shared_ptr<pcm_stream> sound, const voice_options& options)
{
	if (!sound || sound->channels() < 1 || sound->channels() > 2 || sound->sample_rate() == 0) {
		egLOG_ERROR("audio", "a sound was not started: it needs 1 or 2 channels and a sample rate");
		return 0;
	}
	auto voice = std::make_unique<voice_state>();
	ma_data_source_config config = ma_data_source_config_init();
	config.vtable = &k_stream_calls;
	const ma_result result = ma_data_source_init(&config, &voice->stream_reader);
	voice->stream = std::move(sound);
	voice->stream_reader.stream = voice->stream.get();
	return m_impl->start(std::move(voice), result, options, false);
}

void aud::mixer::stop(mixer_voice id, float fade_seconds)
{
	voice_state* voice = m_impl->find(id);
	if (!voice) return;
	const ma_uint64 fade = m_impl->frames_of(fade_seconds);
	const ma_uint64 stops_at = ma_engine_get_time_in_pcm_frames(&m_impl->engine) + fade;
	if (voice->stopping && stops_at >= voice->stops_at) return;
	voice->stopping = true;
	voice->stops_at = stops_at;
	if (voice->paused || fade == 0) {
		ma_sound_stop(&voice->sound);
	} else {
		ma_sound_stop_with_fade_in_pcm_frames(&voice->sound, fade);
	}
}

void aud::mixer::set_paused(mixer_voice id, bool paused)
{
	voice_state* voice = m_impl->find(id);
	if (!voice || voice->stopping || voice->paused == paused) return;
	voice->paused = paused;
	// At its end the voice waits for collect(); ma_sound_start would play it again from the start.
	if (ma_sound_at_end(&voice->sound)) return;
	if (paused) {
		ma_sound_stop(&voice->sound);
	} else {
		ma_sound_start(&voice->sound);
	}
}

void aud::mixer::set_volume(mixer_voice id, float volume)
{
	voice_state* voice = m_impl->find(id);
	if (voice && is_gain(volume)) ma_sound_set_volume(&voice->sound, volume);
}

void aud::mixer::set_pitch(mixer_voice id, float pitch)
{
	voice_state* voice = m_impl->find(id);
	if (voice && is_pitch(pitch)) ma_sound_set_pitch(&voice->sound, pitch);
}

void aud::mixer::set_master_gain(float gain)
{
	if (is_gain(gain)) ma_sound_group_set_volume(&m_impl->groups[impl::k_master], gain);
}

void aud::mixer::set_group_gain(category group, float gain)
{
	if (is_gain(gain) && static_cast<std::size_t>(group) < k_category_count) {
		ma_sound_group_set_volume(&m_impl->group_of(group), gain);
	}
}

std::size_t aud::mixer::collect()
{
	return std::erase_if(m_impl->voices, [](const auto& entry) { return has_ended(*entry.second); });
}

std::size_t aud::mixer::voice_count() const
{
	return m_impl->voices.size();
}

bool aud::mixer::has_voice(mixer_voice id) const
{
	return m_impl->voices.contains(id);
}

bool aud::mixer::is_sounding() const
{
	return std::ranges::any_of(m_impl->voices, [](const auto& entry) { return !entry.second->paused; });
}

std::uint64_t aud::mixer::frames_mixed() const
{
	return ma_engine_get_time_in_pcm_frames(&m_impl->engine);
}

void aud::mixer::render(std::span<float> out)
{
	std::ranges::fill(out, 0.f);
	if (const std::size_t frames = out.size() / k_channels; frames > 0) {
		ma_engine_read_pcm_frames(&m_impl->engine, out.data(), frames, nullptr);
	}
}
