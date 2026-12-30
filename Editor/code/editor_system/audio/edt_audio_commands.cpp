#include "edt_audio_commands.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/common/text_escape.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_max_name_bytes = 200;

	std::string_view name_of(aud::device_state state)
	{
		switch (state) {
		case aud::device_state::none: return "none";
		case aud::device_state::resting: return "resting";
		case aud::device_state::opening: return "opening";
		case aud::device_state::playing: return "playing";
		case aud::device_state::missing: return "missing";
		}
		return "none";
	}

	std::string_view name_of(aud::preview_state state)
	{
		switch (state) {
		case aud::preview_state::none: return "none";
		case aud::preview_state::loading: return "loading";
		case aud::preview_state::playing: return "playing";
		case aud::preview_state::failed: return "failed";
		}
		return "none";
	}

	json::value result_schema()
	{
		return json::parse(R"json({"type":"object","properties":{
			"available":{"type":"boolean","description":"False: this editor has no sound at all, and nothing else is given."},
			"device":{"type":"object","properties":{
				"state":{"type":"string","enum":["none","resting","opening","playing","missing"],
					"description":"none: no device is used (no window, or audio/backend is null), the sounds go on in time unheard; resting: nothing sounded for a while; missing: there is none or it was lost, it is looked for."},
				"name":{"type":"string"},
				"losses":{"type":"integer","minimum":0}},
				"required":["state","losses"],"additionalProperties":false},
			"muted":{"type":"boolean","description":"The person switched the sound of the game off in the Game View."},
			"volumes":{"type":"object","description":"What the player set, 0 to 1 each.","properties":{
				"master":{"type":"number"},"music":{"type":"number"},"sfx":{"type":"number"},"ui":{"type":"number"},"voice":{"type":"number"}},
				"required":["master","music","sfx","ui","voice"],"additionalProperties":false},
			"voices":{"type":"integer","description":"Sounds that play, those of a pause included, without the music."},
			"held":{"type":"integer","description":"Of them, how many stand in a pause."},
			"waiting":{"type":"integer","description":"aud::play calls whose sound still loads."},
			"sources":{"type":"integer","description":"audio_source components that play or are about to."},
			"streams":{"type":"integer","description":"Voices whose file is decoded while they play."},
			"interruptions":{"type":"integer","description":"How often a stream was not decoded in time, since the start."},
			"music":{"type":"integer"},
			"music_fading":{"type":"integer"},
			"pcm_bytes":{"type":"integer","description":"Of the decoded sounds in memory."},
			"clip_bytes":{"type":"integer","description":"Of the loaded sound files, as they are on the disk."},
			"preview":{"type":"string","enum":["none","loading","playing","failed"],"description":"The sound the person listens to in a window of the editor; in none of the numbers above."}},
			"required":["available"],"additionalProperties":false})json");
	}

	json::object device_json(const aud::device_status& device, const cmd::log_read_filter* filter, const cmd::origin& from)
	{
		json::object out{ { "state", name_of(device.state) }, { "losses", device.losses } };
		if (!device.name.empty()) {
			const std::string shown = filter && filter->redact ? filter->redact(device.name, from) : device.name;
			out["name"] = text_escape::escaped_text(shown, k_max_name_bytes);
		}
		return out;
	}

	json::object volumes_json(const aud::player_volumes& volumes)
	{
		const auto of = [&volumes](aud::category group) { return volumes.groups[static_cast<std::size_t>(group)]; };
		return { { "master", volumes.master }, { "music", of(aud::category::music) }, { "sfx", of(aud::category::sfx) },
			{ "ui", of(aud::category::ui) }, { "voice", of(aud::category::voice) } };
	}

	json::object status_json(const aud::audio_system& audio, const cmd::log_read_filter* filter, const cmd::origin& from)
	{
		const aud::audio_stats now = audio.stats();
		return {
			{ "available", true },
			{ "device", device_json(audio.device(), filter, from) },
			{ "muted", audio.is_muted() },
			{ "volumes", volumes_json(audio.volumes()) },
			{ "voices", static_cast<std::int64_t>(now.voices) },
			{ "held", static_cast<std::int64_t>(now.held) },
			{ "waiting", static_cast<std::int64_t>(now.waiting) },
			{ "sources", static_cast<std::int64_t>(now.sources) },
			{ "streams", static_cast<std::int64_t>(now.streams) },
			{ "interruptions", static_cast<std::int64_t>(now.interruptions) },
			{ "music", static_cast<std::int64_t>(now.music) },
			{ "music_fading", static_cast<std::int64_t>(now.music_fading) },
			{ "pcm_bytes", static_cast<std::int64_t>(now.pcm_bytes) },
			{ "clip_bytes", static_cast<std::int64_t>(now.clip_bytes) },
			{ "preview", name_of(audio.preview().state) },
		};
	}
}

edt::registration edt::register_audio_status_command(cmd::command_registry& commands, audio_commands_deps deps)
{
	cmd::command_desc status;
	status.id = "audio.status";
	status.summary = "What sounds now, as numbers: voices, music, streams, the sound device, the player's volumes and whether the person muted the "
		"game. Tells that a sound of the game played without hearing it. Changes nothing";
	status.args_schema = cmd::no_args_schema();
	status.result_schema = result_schema();
	status.mutates = false;
	status.category = cmd::agent_category::read;
	status.invoke = [deps = std::move(deps)](const cmd::call& call) {
		const aud::audio_system* audio = deps.audio ? deps.audio() : nullptr;
		return cmd::result::success(audio ? status_json(*audio, deps.log_filter, call.from) : json::object{ { "available", false } });
	};
	return commands.add(std::move(status));
}
