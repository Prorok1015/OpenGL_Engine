#pragma once
#include <snk/common/snk_api.h>
#include <snk/ecs/ecs_system_registry.hpp>
#include <snk/input/inp_actions.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_text.h>
#include <boost/json/object.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Base only (include_base/, not installed in the SDK).
//
// The file of a recorded run (#567): the input of one set of worlds frame by frame, the time each frame took, and digests of
// the state to tell a replay that went another way. One JSON object a line, so a file whose writer died is good up to its
// last whole line: a header, then frames ("dt" alone: a frame in which nothing changed; "f": one in which something did),
// "check" and "mark" lines and an "end". A frame is in the file before the worlds run it: the last one is the one a crash
// happened in. What a frame turned out to be is a line after it ("switched": its level was replaced).
//
// Versions 1 and 2 leave out typed text, which no world read then. The gamepad does not reach the worlds.
namespace gs
{
	inline constexpr std::string_view k_recording_format = "snk.input_recording";
	// 2: the frames the strings changed in are marked. 3: what was typed for a world that takes the keyboard.
	inline constexpr int k_recording_version = 3;
	inline constexpr std::size_t k_recording_max_language = 32;
	inline constexpr std::uint64_t k_recording_max_bytes = 64ull * 1024 * 1024;
	inline constexpr std::uint64_t k_recording_max_frames = 5'000'000;
	// A file comes from anyone: what is over these is refused, and never written. A line, the header apart:
	inline constexpr std::size_t k_recording_max_line = 1024 * 1024;
	inline constexpr std::size_t k_recording_max_actions = 1024;
	inline constexpr std::size_t k_recording_max_bindings = 64;
	// Changes of the actions, each a whole map.
	inline constexpr std::size_t k_recording_max_action_maps = 1000;
	inline constexpr std::size_t k_recording_max_injected = 4096;
	inline constexpr std::size_t k_recording_max_views = 1024;
	inline constexpr std::size_t k_recording_max_marks = 1000;
	// Of a side of a window or of a viewport (a replay makes a texture of that size), and of a place in it.
	inline constexpr int k_recording_max_pixels = 16384;
	inline constexpr float k_recording_max_ui_scale = 16.f;
	// Pixels of one viewport, and of all the game cameras of the worlds: their targets are made when they draw.
	inline constexpr std::int64_t k_recording_max_view_area = 64ll * 1024 * 1024;
	inline constexpr std::int64_t k_recording_max_views_area = 2 * k_recording_max_view_area;

	struct recorded_module
	{
		std::string name;
		std::string hash;
		bool operator==(const recorded_module&) const = default;
	};

	// A document the run took from memory, not from its file.
	struct recorded_document
	{
		std::string tag;
		std::string text;
		bool operator==(const recorded_document&) const = default;
	};

	struct recording_header
	{
		std::string engine{};
		// The compiler, the platform and the configuration: floating point is the same only within one build.
		std::string build{};
		std::string project{};
		std::string level{};
		std::string level_hash{};
		std::vector<recorded_module> modules{};
		std::uint64_t seed = 0;
		std::uint32_t check_every = 0;
		// The world that held the editor's own camera: an entity there, so the ids of the entities made after it depend on it.
		std::string camera_world{};
		std::vector<recorded_document> documents{};
		// What the run used and the file does not hold, for a person to read.
		std::vector<std::string> not_recorded{};
		// The language the texts were shown in (EPIC-76); empty without localization.
		std::string language{};
	};

	// Why a replay here may go another way than the recording: one line for each difference between the two hosts.
	SNK_API std::vector<std::string> recording_differences(const recording_header& recorded, const recording_header& here);

	// How the set runs, as set from outside its update.
	struct run_state
	{
		ecs::run_mode mode = ecs::run_mode::play;
		std::uint32_t steps = 0;
		float time_scale = 1.f;
		std::uint64_t seed = 0;
		bool operator==(const run_state&) const = default;
	};

	// The viewport of a camera: [left, top, width, height].
	struct recorded_view
	{
		std::string world;
		// The number of its entity: the worlds of a replay are built in the order of the recorded ones, so it is the same there.
		std::uint32_t camera = 0;
		glm::ivec4 rect{ 0 };
		bool operator==(const recorded_view&) const = default;
	};

	// [left, top, width, height] within the limits above.
	SNK_API bool is_recordable_view(const glm::ivec4& rect);
	SNK_API std::int64_t area_of(const std::vector<recorded_view>& views);

	// Something done to the run that the file does not hold (an edit in the inspector): a replay goes another way after it.
	struct recorded_mark
	{
		// Before this frame.
		std::uint64_t frame = 0;
		std::string text;
	};

	struct recorded_frame
	{
		float dt = 0.f;
		// mouse_prev and mouse_dir are not in the file: they follow from the positions, see step_cursor.
		inp::input_state input{};
		// The cursor came to be where it is without a step: its first event.
		bool cursor_jumped = false;
		bool cursor_held = false;
		inp::input_feed feed{};
		glm::ivec2 window{ 0 };
		float ui_scale = 1.f;
		// Nothing was loading and no task of the set ran.
		bool quiet = true;
		// The worlds were replaced by the level the set had asked for.
		// Known only after the frame: recording_writer::level_switched writes it, not add().
		bool level_switched = false;
		// The strings changed in the frame (loc::strings_changed): the language shown from it on. Known only after the
		// frame, as level_switched: recording_writer::strings_changed writes it.
		std::optional<std::string> strings{};
		// The actions as the player has them bound; null: none.
		std::shared_ptr<const inp::action_map> actions{};
		std::vector<inp::input_router::queued_injection> injected{};
		// Set when someone outside the worlds changed it before this frame.
		std::optional<run_state> run{};
		// The cameras someone outside the worlds gave another viewport before this frame: the editor's panels size them.
		std::vector<recorded_view> views{};
		// What was typed for a world that took the keyboard: a file that is sent around holds it.
		std::vector<inp::text_event> text{};
	};

	// Fills mouse_prev and mouse_dir from where the cursor was in the frame before.
	SNK_API void step_cursor(recorded_frame& frame, glm::vec2 before);

	// Hashes of the state of a set, by world and by the name of the component or resource. Two that differ name what did.
	struct state_digest
	{
		std::map<std::string, std::map<std::string, std::uint64_t>> worlds;
		// Types that have no schema: they are in no hash.
		std::set<std::string> unchecked;
	};

	struct digest_difference
	{
		std::string world;
		// Empty: the world itself is there on one side only.
		std::string component;
	};
	SNK_API std::optional<digest_difference> first_difference(const state_digest& recorded, const state_digest& here);

	// Every function answers why it could not, empty when it did. After an error nothing more is written.
	class SNK_API recording_writer
	{
	public:
		// Takes whole lines; answers why it could not write them.
		using sink = std::function<std::string(std::string_view)>;

		explicit recording_writer(sink out, std::uint64_t max_bytes = k_recording_max_bytes);

		std::string begin(const recording_header& header);
		std::string add(const recorded_frame& frame);
		// The last frame added replaced the worlds.
		std::string level_switched();
		// The strings changed in the last frame added; `language` is the one shown now.
		std::string strings_changed(std::string_view language);
		// The state after the last frame added.
		std::string check(const state_digest& digest);
		// Before the next frame. A text already in the file is not written again.
		std::string mark(std::string_view text);
		std::string end(std::string_view reason);
		const std::string& error() const { return m_error; }

		std::uint64_t frames() const { return m_frames; }
		std::uint64_t bytes() const { return m_bytes; }
		// What is left is for the last check and the end.
		bool full() const;

	private:
		std::string put(const boost::json::object& line, std::size_t max_line = k_recording_max_line);
		std::string fail(std::string why);

		sink m_out;
		std::uint64_t m_max_bytes;
		std::size_t m_largest_check = 0;
		std::size_t m_action_maps = 0;
		std::string m_error;
		recorded_frame m_last;
		std::set<std::string> m_unchecked;
		std::set<std::string, std::less<>> m_marks;
		std::uint64_t m_frames = 0;
		std::uint64_t m_bytes = 0;
	};

	class SNK_API recording
	{
	public:
		// Reads the whole text and checks every frame of it. Null, with `error` set, when it is no recording this engine
		// reads. A last line that was cut off is left out (`cut_off`).
		static std::shared_ptr<const recording> read(std::string text, std::string& error, std::uint64_t max_bytes = k_recording_max_bytes);

		const recording_header& header() const { return m_header; }
		std::uint64_t frames() const { return m_frames; }
		std::uint64_t version() const { return m_version; }
		// The digest after the frame, nullopt when the file has none for it.
		std::optional<state_digest> check_after(std::uint64_t frame) const;
		// The last frame with one.
		std::optional<std::uint64_t> last_check() const;
		const std::set<std::string>& unchecked() const { return m_unchecked; }
		const std::vector<recorded_mark>& marks() const { return m_marks; }
		bool cut_off() const { return m_cut_off; }
		// Why it ended; empty when the writer did not get to say.
		const std::string& end_reason() const { return m_end_reason; }

		// Walks the frames; the recording outlives it.
		class SNK_API cursor
		{
		public:
			explicit cursor(const recording& of) : m_of(&of) {}
			// The next frame, null after the last.
			const recorded_frame* next();

		private:
			const recording* m_of;
			recorded_frame m_frame;
			std::uint64_t m_index = 0;
			std::size_t m_line = 0;
		};

	private:
		// Kept as text and parsed when its turn comes: a file of the largest size stays that size in memory.
		struct text_line
		{
			std::size_t at = 0;
			std::size_t size = 0;
		};

		std::string read_line(const boost::json::object& line, text_line where, recorded_frame& frame);
		boost::json::object parsed(text_line where) const;

		std::string m_text;
		recording_header m_header;
		std::vector<text_line> m_lines;
		std::map<std::uint64_t, text_line> m_checks;
		std::set<std::uint64_t> m_switches;
		std::map<std::uint64_t, std::string> m_strings;
		std::uint64_t m_version = 0;
		std::size_t m_action_maps = 0;
		std::set<std::string> m_unchecked;
		std::vector<recorded_mark> m_marks;
		std::string m_end_reason;
		std::uint64_t m_frames = 0;
		bool m_cut_off = false;
		bool m_ended = false;
	};
}
