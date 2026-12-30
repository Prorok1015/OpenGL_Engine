#include <snk/game/gs_input_recording.h>
#include <boost/json/array.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <system_error>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::array<std::pair<ecs::run_mode, std::string_view>, 4> k_modes{ {
		{ ecs::run_mode::edit, "edit" }, { ecs::run_mode::play, "play" }, { ecs::run_mode::pause, "pause" }, { ecs::run_mode::step, "step" } } };

	std::string_view text_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	std::string hex(std::uint64_t value)
	{
		return std::format("{:016x}", value);
	}

	std::optional<std::uint64_t> from_hex(std::string_view text)
	{
		std::uint64_t value = 0;
		const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
		if (ec != std::errc{} || end != text.data() + text.size() || text.size() != 16) return std::nullopt;
		return value;
	}

	// A field that is there must be of its type: `bad` names the first that is not.
	class fields
	{
	public:
		fields(const json::object& from, std::string& bad) : m_from(from), m_bad(bad) {}

		std::string text(std::string_view name) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return {};
			if (!value->is_string()) return fail<std::string>(name);
			return std::string{ text_of(value->as_string()) };
		}
		bool flag(std::string_view name, bool absent) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return absent;
			if (!value->is_bool()) return fail<bool>(name);
			return value->as_bool();
		}
		std::uint64_t whole(std::string_view name, std::uint64_t absent, std::uint64_t most = std::numeric_limits<std::uint64_t>::max()) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return absent;
			const auto number = whole_of(*value);
			return number && *number <= most ? *number : fail<std::uint64_t>(name);
		}
		float real(std::string_view name, float absent) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return absent;
			const auto number = real_of(*value);
			return number ? *number : fail<float>(name);
		}
		const json::array* list(std::string_view name) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return nullptr;
			return value->is_array() ? &value->as_array() : fail<const json::array*>(name);
		}
		const json::object* object(std::string_view name) const
		{
			const json::value* value = m_from.if_contains(name);
			if (!value) return nullptr;
			return value->is_object() ? &value->as_object() : fail<const json::object*>(name);
		}

		static std::optional<std::uint64_t> whole_of(const json::value& value)
		{
			if (value.is_uint64()) return value.as_uint64();
			if (value.is_int64() && value.as_int64() >= 0) return static_cast<std::uint64_t>(value.as_int64());
			return std::nullopt;
		}
		static std::optional<float> real_of(const json::value& value)
		{
			const std::optional<double> number = value.is_double() ? std::optional{ value.as_double() }
				: value.is_int64() ? std::optional{ static_cast<double>(value.as_int64()) }
				: value.is_uint64() ? std::optional{ static_cast<double>(value.as_uint64()) }
				: std::nullopt;
			if (!number || !std::isfinite(*number) || std::abs(*number) > static_cast<double>(std::numeric_limits<float>::max())) return std::nullopt;
			return static_cast<float>(*number);
		}

		template<class T>
		T fail(std::string_view name) const
		{
			if (m_bad.empty()) m_bad = std::format("\"{}\" is not what it should be", name);
			return T{};
		}

	private:
		const json::object& m_from;
		std::string& m_bad;
	};

	json::array json_of(glm::vec2 value)
	{
		return { static_cast<double>(value.x), static_cast<double>(value.y) };
	}

	glm::vec2 vec2_of(const fields& from, std::string_view name, glm::vec2 absent)
	{
		const json::array* list = from.list(name);
		if (!list) return absent;
		const auto x = list->size() == 2 ? fields::real_of((*list)[0]) : std::nullopt;
		const auto y = list->size() == 2 ? fields::real_of((*list)[1]) : std::nullopt;
		return x && y ? glm::vec2{ *x, *y } : from.fail<glm::vec2>(name);
	}

	template<int N>
	json::array json_of(const glm::vec<N, int>& value)
	{
		json::array out;
		for (int i = 0; i < N; ++i) out.push_back(value[i]);
		return out;
	}

	template<int N>
	glm::vec<N, int> ints_of(const fields& from, std::string_view name, const glm::vec<N, int>& absent)
	{
		const json::array* list = from.list(name);
		if (!list) return absent;
		glm::vec<N, int> out{ 0 };
		if (list->size() != static_cast<std::size_t>(N)) return from.fail<glm::vec<N, int>>(name);
		for (int i = 0; i < N; ++i) {
			const json::value& value = (*list)[static_cast<std::size_t>(i)];
			if (!value.is_int64() || value.as_int64() < std::numeric_limits<int>::min() || value.as_int64() > std::numeric_limits<int>::max()) {
				return from.fail<glm::vec<N, int>>(name);
			}
			out[i] = static_cast<int>(value.as_int64());
		}
		return out;
	}

	// The buttons that changed: the ones that went down as their index, the ones let go as -1 - index.
	template<std::size_t N>
	json::array changes_of(const std::array<bool, N>& before, const std::array<bool, N>& now)
	{
		json::array out;
		for (std::size_t i = 0; i < N; ++i) {
			if (before[i] != now[i]) out.push_back(now[i] ? static_cast<std::int64_t>(i) : -1 - static_cast<std::int64_t>(i));
		}
		return out;
	}

	template<std::size_t N>
	void apply_changes(const fields& from, std::string_view name, std::array<bool, N>& buttons)
	{
		const json::array* list = from.list(name);
		if (!list) return;
		if (list->size() > N) {
			from.fail<bool>(name);
			return;
		}
		for (const json::value& value : *list) {
			const std::int64_t change = value.is_int64() ? value.as_int64() : std::numeric_limits<std::int64_t>::max();
			const std::int64_t index = change >= 0 ? change : -1 - change;
			if (index >= static_cast<std::int64_t>(N)) {
				from.fail<bool>(name);
				return;
			}
			buttons[static_cast<std::size_t>(index)] = change >= 0;
		}
	}

	bool is_ui_scale(float scale)
	{
		return scale > 0.f && scale <= gs::k_recording_max_ui_scale;
	}

	bool is_size(glm::ivec2 size)
	{
		return size.x >= 0 && size.y >= 0 && size.x <= gs::k_recording_max_pixels && size.y <= gs::k_recording_max_pixels;
	}

	// [left, top, right, bottom]. A panel that hangs out of the window has places below zero.
	bool is_rect(const glm::ivec4& rect)
	{
		const auto is_place = [](int pixels) { return pixels >= -gs::k_recording_max_pixels && pixels <= gs::k_recording_max_pixels; };
		return is_place(rect.x) && is_place(rect.y) && is_place(rect.z) && is_place(rect.w) && rect.x <= rect.z && rect.y <= rect.w;
	}

	json::object json_of(const inp::input_feed& feed)
	{
		json::object out;
		switch (feed.from) {
		case inp::input_feed::source::none: out["from"] = "none"; return out;
		case inp::input_feed::source::window: out["from"] = "window"; break;
		case inp::input_feed::source::binding:
			out["from"] = "binding";
			out["rect"] = json_of(feed.rect);
			out["game_view"] = feed.game_view;
			break;
		}
		if (!feed.context.empty()) out["world"] = feed.context;
		return out;
	}

	inp::input_feed feed_of(const json::object& object, std::string& bad)
	{
		const fields from(object, bad);
		inp::input_feed out;
		const std::string source = from.text("from");
		if (source == "none") return out;
		if (source != "window" && source != "binding") return from.fail<inp::input_feed>("from");
		out.from = source == "window" ? inp::input_feed::source::window : inp::input_feed::source::binding;
		out.context = from.text("world");
		out.rect = ints_of<4>(from, "rect", out.rect);
		if (!is_rect(out.rect)) {
			return from.fail<inp::input_feed>("rect");
		}
		out.game_view = from.flag("game_view", false);
		return out;
	}

	json::object json_of(const gs::run_state& run)
	{
		json::object out;
		out["mode"] = std::ranges::find(k_modes, run.mode, &std::pair<ecs::run_mode, std::string_view>::first)->second;
		out["steps"] = run.steps;
		out["time_scale"] = static_cast<double>(run.time_scale);
		out["seed"] = run.seed;
		return out;
	}

	gs::run_state run_of(const json::object& object, std::string& bad)
	{
		const fields from(object, bad);
		gs::run_state out;
		const std::string mode = from.text("mode");
		const auto known = std::ranges::find(k_modes, std::string_view{ mode }, &std::pair<ecs::run_mode, std::string_view>::second);
		if (known == k_modes.end()) return from.fail<gs::run_state>("mode");
		out.mode = known->first;
		out.steps = static_cast<std::uint32_t>(from.whole("steps", 0, std::numeric_limits<std::uint32_t>::max()));
		out.time_scale = from.real("time_scale", 1.f);
		if (out.time_scale < 0.f) return from.fail<gs::run_state>("time_scale");
		out.seed = from.whole("seed", 0);
		return out;
	}

	json::array json_of(const std::vector<inp::input_router::queued_injection>& edges)
	{
		json::array out;
		for (const auto& edge : edges) {
			out.push_back(json::array{ json::string_view(edge.world), json::string_view(edge.action), edge.edge == inp::action_edge::pressed });
		}
		return out;
	}

	std::vector<inp::input_router::queued_injection> edges_of(const fields& from, std::string_view name)
	{
		std::vector<inp::input_router::queued_injection> out;
		const json::array* list = from.list(name);
		if (!list) return out;
		if (list->size() > gs::k_recording_max_injected) return from.fail<std::vector<inp::input_router::queued_injection>>(name);
		for (const json::value& value : *list) {
			const json::array* edge = value.if_array();
			if (!edge || edge->size() != 3 || !(*edge)[0].is_string() || !(*edge)[1].is_string() || !(*edge)[2].is_bool()) {
				return from.fail<std::vector<inp::input_router::queued_injection>>(name);
			}
			out.push_back({ std::string{ text_of((*edge)[0].as_string()) }, std::string{ text_of((*edge)[1].as_string()) },
				(*edge)[2].as_bool() ? inp::action_edge::pressed : inp::action_edge::released });
		}
		return out;
	}

	// Characters are a string, a key is [key, modifiers].
	json::array json_of(const std::vector<inp::text_event>& typed)
	{
		json::array out;
		for (const inp::text_event& event : typed) {
			if (event.what == inp::text_event::kind::characters) {
				out.emplace_back(json::string_view(event.characters));
			} else {
				out.push_back(json::array{ static_cast<std::uint64_t>(event.key), event.modifiers });
			}
		}
		return out;
	}

	bool is_typed_text(std::string_view text)
	{
		for (std::size_t i = 0; i < text.size(); ++i) {
			const auto byte = static_cast<unsigned char>(text[i]);
			// C0, DEL and the two-byte C1.
			if (byte < 0x20 || byte == 0x7F) return false;
			if (byte == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) <= 0x9F) return false;
		}
		return !text.empty();
	}

	std::vector<inp::text_event> typed_of(const fields& from, std::string_view name)
	{
		std::vector<inp::text_event> out;
		const json::array* list = from.list(name);
		if (!list) return out;
		if (list->size() > inp::k_max_text_events) return from.fail<std::vector<inp::text_event>>(name);
		std::size_t bytes = 0;
		for (const json::value& value : *list) {
			inp::text_event event;
			if (const json::string* characters = value.if_string()) {
				event.characters = std::string{ text_of(*characters) };
				bytes += event.characters.size();
				if (!is_typed_text(event.characters) || bytes > inp::k_max_text_bytes) return from.fail<std::vector<inp::text_event>>(name);
			} else {
				const json::array* key = value.if_array();
				if (!key || key->size() != 2) return from.fail<std::vector<inp::text_event>>(name);
				boost::system::error_code error;
				const auto code = (*key)[0].to_number<std::uint64_t>(error);
				if (error || code >= static_cast<std::uint64_t>(inp::KEYBOARD_BUTTONS::COUNT)) return from.fail<std::vector<inp::text_event>>(name);
				const auto modifiers = (*key)[1].to_number<std::uint64_t>(error);
				if (error || modifiers > (inp::text_modifier::shift | inp::text_modifier::control)) return from.fail<std::vector<inp::text_event>>(name);
				event.what = inp::text_event::kind::key;
				event.key = static_cast<inp::KEYBOARD_BUTTONS>(code);
				event.modifiers = static_cast<std::uint8_t>(modifiers);
			}
			out.push_back(std::move(event));
		}
		return out;
	}

	json::array json_of(const inp::action_map& actions)
	{
		json::array out;
		for (const inp::action& action : actions.actions()) {
			json::array bindings;
			for (const inp::action_binding& binding : action.bindings) {
				bindings.push_back(json::array{ static_cast<std::uint64_t>(binding.kind()), static_cast<std::uint64_t>(binding.code()),
					static_cast<double>(binding.threshold()) });
			}
			out.push_back(json::array{ json::string_view(action.name), std::move(bindings) });
		}
		return out;
	}

	std::optional<inp::action_binding> binding_of(const json::value& value)
	{
		const json::array* parts = value.if_array();
		if (!parts || parts->size() != 3) return std::nullopt;
		const auto kind = fields::whole_of((*parts)[0]);
		const auto code = fields::whole_of((*parts)[1]);
		const auto threshold = fields::real_of((*parts)[2]);
		if (!kind || !code || !threshold) return std::nullopt;
		const auto within = [&code](auto count) { return *code < static_cast<std::uint64_t>(count); };
		switch (static_cast<inp::binding_kind>(*kind)) {
		case inp::binding_kind::keyboard:
			if (*kind == 1 && within(inp::KEYBOARD_BUTTONS::COUNT)) return inp::action_binding{ static_cast<inp::KEYBOARD_BUTTONS>(*code) };
			break;
		case inp::binding_kind::mouse:
			if (*kind == 2 && within(inp::MOUSE_BUTTONS::COUNT)) return inp::action_binding{ static_cast<inp::MOUSE_BUTTONS>(*code) };
			break;
		case inp::binding_kind::gamepad_button:
			if (*kind == 3 && within(inp::GAMEPAD_BUTTONS::COUNT)) return inp::action_binding{ static_cast<inp::GAMEPAD_BUTTONS>(*code), *threshold };
			break;
		case inp::binding_kind::gamepad_axis:
			if (*kind == 4 && within(inp::GAMEPAD_AXES::COUNT)) return inp::action_binding{ static_cast<inp::GAMEPAD_AXES>(*code), *threshold };
			break;
		case inp::binding_kind::none: break;
		}
		return std::nullopt;
	}

	std::shared_ptr<const inp::action_map> actions_of(const fields& from, std::string_view name)
	{
		using result = std::shared_ptr<const inp::action_map>;
		const json::array* list = from.list(name);
		if (!list) return nullptr;
		if (list->size() > gs::k_recording_max_actions) return from.fail<result>(name);
		auto out = std::make_shared<inp::action_map>();
		for (const json::value& value : *list) {
			const json::array* action = value.if_array();
			if (!action || action->size() != 2 || !(*action)[0].is_string() || !(*action)[1].is_array()
				|| (*action)[1].as_array().size() > gs::k_recording_max_bindings) return from.fail<result>(name);
			std::vector<inp::action_binding> bindings;
			for (const json::value& item : (*action)[1].as_array()) {
				const auto binding = binding_of(item);
				if (!binding) return from.fail<result>(name);
				bindings.push_back(*binding);
			}
			if (!out->add(std::string{ text_of((*action)[0].as_string()) }, std::move(bindings))) return from.fail<result>(name);
		}
		return out;
	}

	json::object json_of(const gs::recording_header& header)
	{
		json::object out;
		out["format"] = gs::k_recording_format;
		out["version"] = gs::k_recording_version;
		out["engine"] = header.engine;
		out["build"] = header.build;
		out["project"] = header.project;
		out["level"] = header.level;
		out["level_hash"] = header.level_hash;
		json::array modules;
		for (const auto& module : header.modules) modules.push_back(json::array{ json::string_view(module.name), json::string_view(module.hash) });
		out["modules"] = std::move(modules);
		if (!header.camera_world.empty()) out["camera_world"] = header.camera_world;
		if (!header.language.empty()) out["language"] = header.language;
		out["seed"] = header.seed;
		out["check_every"] = header.check_every;
		json::array documents;
		for (const auto& document : header.documents) {
			documents.push_back(json::array{ json::string_view(document.tag), json::string_view(document.text) });
		}
		out["documents"] = std::move(documents);
		json::array missing;
		for (const std::string& line : header.not_recorded) missing.push_back(json::string_view(line));
		out["not_recorded"] = std::move(missing);
		return out;
	}

	// Pairs of strings: the modules and the documents.
	std::vector<std::pair<std::string, std::string>> pairs_of(const fields& from, std::string_view name)
	{
		using result = std::vector<std::pair<std::string, std::string>>;
		result out;
		const json::array* list = from.list(name);
		if (!list) return out;
		for (const json::value& value : *list) {
			const json::array* pair = value.if_array();
			if (!pair || pair->size() != 2 || !(*pair)[0].is_string() || !(*pair)[1].is_string()) return from.fail<result>(name);
			out.emplace_back(text_of((*pair)[0].as_string()), text_of((*pair)[1].as_string()));
		}
		return out;
	}

	json::array json_of(const std::vector<gs::recorded_view>& views)
	{
		json::array out;
		for (const gs::recorded_view& view : views) {
			out.push_back({ { "world", json::string_view(view.world) }, { "camera", view.camera }, { "rect", json_of(view.rect) } });
		}
		return out;
	}

	std::vector<gs::recorded_view> views_of(const fields& from, std::string_view name, std::string& bad)
	{
		std::vector<gs::recorded_view> out;
		const json::array* list = from.list(name);
		if (!list) return out;
		if (list->size() > gs::k_recording_max_views) return from.fail<std::vector<gs::recorded_view>>(name);
		out.reserve(list->size());
		for (const json::value& value : *list) {
			if (!value.is_object()) return from.fail<std::vector<gs::recorded_view>>(name);
			const fields view(value.as_object(), bad);
			const glm::ivec4 rect = ints_of<4>(view, "rect", glm::ivec4{ 0 });
			if (!gs::is_recordable_view(rect)) {
				return view.fail<std::vector<gs::recorded_view>>("rect");
			}
			out.push_back({ view.text("world"),
				static_cast<std::uint32_t>(view.whole("camera", 0, std::numeric_limits<std::uint32_t>::max())), rect });
		}
		if (gs::area_of(out) > gs::k_recording_max_views_area) return from.fail<std::vector<gs::recorded_view>>(name);
		return out;
	}

	std::vector<std::string> texts_of(const fields& from, std::string_view name)
	{
		std::vector<std::string> out;
		const json::array* list = from.list(name);
		if (!list) return out;
		for (const json::value& value : *list) {
			if (!value.is_string()) return from.fail<std::vector<std::string>>(name);
			out.emplace_back(text_of(value.as_string()));
		}
		return out;
	}

	std::string read_header(const json::object& line, gs::recording_header& out)
	{
		std::string bad;
		const fields from(line, bad);
		if (from.text("format") != gs::k_recording_format) return "it is no input recording";
		const std::uint64_t version = from.whole("version", 0);
		if (version > static_cast<std::uint64_t>(gs::k_recording_version)) {
			return std::format("it is of version {}, written by a newer engine (this one reads up to {})", version, gs::k_recording_version);
		}
		if (version == 0) return "it names no version";
		out.engine = from.text("engine");
		out.build = from.text("build");
		out.project = from.text("project");
		out.level = from.text("level");
		out.level_hash = from.text("level_hash");
		for (auto& [name, hash] : pairs_of(from, "modules")) out.modules.push_back({ std::move(name), std::move(hash) });
		out.camera_world = from.text("camera_world");
		out.language = from.text("language");
		out.seed = from.whole("seed", 0);
		out.check_every = static_cast<std::uint32_t>(from.whole("check_every", 0, std::numeric_limits<std::uint32_t>::max()));
		for (auto& [tag, text] : pairs_of(from, "documents")) out.documents.push_back({ std::move(tag), std::move(text) });
		out.not_recorded = texts_of(from, "not_recorded");
		return bad;
	}

	bool same_pad(const inp::gamepad_state& a, const inp::gamepad_state& b)
	{
		return a.connected == b.connected && a.buttons == b.buttons && a.axes == b.axes;
	}

	// A device as a line says it: null for none, else the numbers of the buttons that are down and every axis.
	json::value json_of(const inp::gamepad_state& pad)
	{
		if (!pad.connected) return nullptr;
		json::array buttons;
		for (std::size_t i = 0; i < core::inp::gamepad_button_count; ++i) {
			if (pad.buttons[i]) buttons.push_back(i);
		}
		json::array axes;
		for (std::size_t i = 0; i < core::inp::gamepad_axis_count; ++i) axes.push_back(static_cast<double>(pad.axes[i]));
		return json::object{ { "buttons", std::move(buttons) }, { "axes", std::move(axes) } };
	}

	bool pad_of(const json::value& value, inp::gamepad_state& out)
	{
		out = {};
		if (value.is_null()) return true;
		const json::object* object = value.if_object();
		const json::value* buttons = object ? object->if_contains("buttons") : nullptr;
		const json::value* axes = object ? object->if_contains("axes") : nullptr;
		if (!buttons || !buttons->is_array() || !axes || !axes->is_array() || axes->get_array().size() != core::inp::gamepad_axis_count) return false;
		out.connected = true;
		for (const json::value& button : buttons->get_array()) {
			boost::system::error_code failed;
			const std::uint64_t index = button.to_number<std::uint64_t>(failed);
			if (failed || index >= core::inp::gamepad_button_count) return false;
			out.buttons[static_cast<std::size_t>(index)] = true;
		}
		for (std::size_t i = 0; i < core::inp::gamepad_axis_count; ++i) {
			boost::system::error_code failed;
			const double axis = axes->get_array()[i].to_number<double>(failed);
			if (failed || !(axis >= -1.0 && axis <= 1.0)) return false;
			out.axes[i] = static_cast<float>(axis);
		}
		return true;
	}

	// The changes of `line` over the frame before, which `frame` holds.
	std::string apply_frame(const json::object& line, gs::recorded_frame& frame)
	{
		std::string bad;
		const fields from(line, bad);
		frame.dt = from.real("dt", 0.f);
		if (frame.dt < 0.f) from.fail<float>("dt");
		apply_changes(from, "keys", frame.input.keyboard);
		apply_changes(from, "buttons", frame.input.mouse);
		frame.input.mouse_pos = vec2_of(from, "at", frame.input.mouse_pos);
		frame.input.scroll = vec2_of(from, "wheel", glm::vec2{ 0.f });
		frame.cursor_jumped = from.flag("jumped", false);
		frame.cursor_held = from.flag("held", frame.cursor_held);
		if (const json::object* feed = from.object("feed")) frame.feed = feed_of(*feed, bad);
		frame.window = ints_of<2>(from, "window", frame.window);
		if (!is_size(frame.window)) from.fail<int>("window");
		frame.ui_scale = from.real("ui_scale", frame.ui_scale);
		if (!is_ui_scale(frame.ui_scale)) from.fail<float>("ui_scale");
		frame.quiet = from.flag("quiet", frame.quiet);
		if (const json::value* actions = line.if_contains("actions")) frame.actions = actions->is_null() ? nullptr : actions_of(from, "actions");
		frame.injected = edges_of(from, "injected");
		frame.run.reset();
		if (const json::object* run = from.object("run")) frame.run = run_of(*run, bad);
		frame.views = views_of(from, "views", bad);
		frame.text = typed_of(from, "text");
		if (const json::value* pad = line.if_contains("pad")) {
			if (!pad_of(*pad, frame.input.gamepad)) from.fail<int>("pad");
			if (const json::object* object = pad->if_object(); object && object->contains("press")) {
				const auto press = fields::real_of(object->at("press"));
				if (press && *press >= 0.f && *press <= 1.f) frame.input.gamepad_press_threshold = *press;
				else from.fail<int>("pad");
			}
		}
		return bad;
	}

	std::optional<gs::state_digest> digest_of_line(const json::object& line, std::string& bad)
	{
		const json::object* worlds = fields(line, bad).object("worlds");
		if (!worlds) return std::nullopt;
		gs::state_digest out;
		for (const auto& [world, components] : *worlds) {
			if (!components.is_object()) return std::nullopt;
			auto& hashes = out.worlds[std::string{ world.data(), world.size() }];
			for (const auto& [component, value] : components.as_object()) {
				const auto hash = value.is_string() ? from_hex(text_of(value.as_string())) : std::nullopt;
				if (!hash) return std::nullopt;
				hashes[std::string{ component.data(), component.size() }] = *hash;
			}
		}
		return out;
	}

	// The time of a frame without a change; nullopt: the line is none.
	std::optional<float> unchanged_frame_of(const json::object& line)
	{
		const json::value* dt = line.if_contains("dt");
		const auto time = dt ? fields::real_of(*dt) : std::nullopt;
		return time && *time >= 0.f ? time : std::nullopt;
	}

	void repeat_frame(gs::recorded_frame& frame, float dt)
	{
		frame.dt = dt;
		frame.input.scroll = glm::vec2{ 0.f };
		frame.cursor_jumped = false;
		frame.injected.clear();
		frame.run.reset();
		frame.views.clear();
		frame.text.clear();
	}
}

bool gs::is_recordable_view(const glm::ivec4& rect)
{
	return std::max(std::abs(static_cast<std::int64_t>(rect.x)), std::abs(static_cast<std::int64_t>(rect.y))) <= k_recording_max_pixels
		&& is_size({ rect.z, rect.w }) && static_cast<std::int64_t>(rect.z) * rect.w <= k_recording_max_view_area;
}

std::int64_t gs::area_of(const std::vector<recorded_view>& views)
{
	std::int64_t out = 0;
	for (const recorded_view& view : views) out += static_cast<std::int64_t>(view.rect.z) * view.rect.w;
	return out;
}

void gs::step_cursor(recorded_frame& frame, glm::vec2 before)
{
	frame.input.mouse_prev = frame.cursor_jumped ? frame.input.mouse_pos : before;
	frame.input.mouse_dir = frame.input.mouse_prev - frame.input.mouse_pos;
}

std::vector<std::string> gs::recording_differences(const recording_header& recorded, const recording_header& here)
{
	std::vector<std::string> out;
	const auto compare = [&out](std::string_view what, std::string_view then, std::string_view now) {
		if (then != now) out.push_back(std::format("{}: recorded with '{}', here '{}'", what, then, now));
	};
	compare("project", recorded.project, here.project);
	compare("engine", recorded.engine, here.engine);
	compare("build", recorded.build, here.build);
	compare("level", recorded.level, here.level);
	if (recorded.level == here.level && recorded.level_hash != here.level_hash) out.push_back(std::format("the level '{}' has changed since", here.level));
	for (const recorded_module& module : recorded.modules) {
		const auto same = std::ranges::find(here.modules, module.name, &recorded_module::name);
		if (same == here.modules.end()) {
			out.push_back(std::format("the module '{}' is not loaded here", module.name));
		} else if (same->hash != module.hash) {
			out.push_back(std::format("the module '{}' is another build", module.name));
		}
	}
	for (const recorded_module& module : here.modules) {
		if (std::ranges::find(recorded.modules, module.name, &recorded_module::name) == recorded.modules.end()) {
			out.push_back(std::format("the module '{}' was not loaded then", module.name));
		}
	}
	return out;
}

std::optional<gs::digest_difference> gs::first_difference(const state_digest& recorded, const state_digest& here)
{
	for (const auto& [world, components] : recorded.worlds) {
		const auto other = here.worlds.find(world);
		if (other == here.worlds.end()) return digest_difference{ world, {} };
		for (const auto& [component, hash] : components) {
			const auto now = other->second.find(component);
			if (now == other->second.end() || now->second != hash) return digest_difference{ world, component };
		}
		for (const auto& [component, hash] : other->second) {
			if (!components.contains(component)) return digest_difference{ world, component };
		}
	}
	for (const auto& [world, components] : here.worlds) {
		if (!recorded.worlds.contains(world)) return digest_difference{ world, {} };
	}
	return std::nullopt;
}

gs::recording_writer::recording_writer(sink out, std::uint64_t max_bytes)
	: m_out(std::move(out))
	, m_max_bytes(max_bytes)
{
}

bool gs::recording_writer::full() const
{
	// The end, and what the state may have grown by since the last check.
	constexpr std::size_t end_and_margin = 1024;
	return m_bytes + 2 * m_largest_check + end_and_margin >= m_max_bytes;
}

std::string gs::recording_writer::fail(std::string why)
{
	if (m_error.empty()) m_error = std::move(why);
	return m_error;
}

std::string gs::recording_writer::put(const json::object& line, std::size_t max_line)
{
	if (!m_error.empty()) return m_error;
	std::string text = json::serialize(line);
	if (text.size() > max_line) return fail(std::format("a line of {} bytes is over the limit of {}", text.size(), max_line));
	text += '\n';
	if (m_bytes + text.size() > m_max_bytes) return fail("the file reached its size limit");
	m_bytes += text.size();
	return m_error = m_out(text);
}

std::string gs::recording_writer::begin(const recording_header& header)
{
	return put(json_of(header), k_recording_max_bytes);
}

std::string gs::recording_writer::add(const recorded_frame& frame)
{
	if (!is_size(frame.window)) return fail(std::format("a window of {}x{} is over the limit of {}", frame.window.x, frame.window.y, k_recording_max_pixels));
	if (!is_ui_scale(frame.ui_scale)) return fail(std::format("a UI scale of {} is not one a recording can say", frame.ui_scale));
	if (!is_rect(frame.feed.rect)) return fail("the game view lies outside of what a recording can say");
	json::object line;
	if (json::array keys = changes_of(m_last.input.keyboard, frame.input.keyboard); !keys.empty()) line["keys"] = std::move(keys);
	if (json::array buttons = changes_of(m_last.input.mouse, frame.input.mouse); !buttons.empty()) line["buttons"] = std::move(buttons);
	if (frame.input.mouse_pos != m_last.input.mouse_pos) line["at"] = json_of(frame.input.mouse_pos);
	if (frame.cursor_jumped) line["jumped"] = true;
	if (frame.cursor_held != m_last.cursor_held) line["held"] = frame.cursor_held;
	if (frame.input.scroll != glm::vec2{ 0.f }) line["wheel"] = json_of(frame.input.scroll);
	if (frame.feed != m_last.feed) line["feed"] = json_of(frame.feed);
	if (frame.window != m_last.window) line["window"] = json_of(frame.window);
	if (frame.ui_scale != m_last.ui_scale) line["ui_scale"] = static_cast<double>(frame.ui_scale);
	if (frame.quiet != m_last.quiet) line["quiet"] = frame.quiet;
	if (frame.injected.size() > k_recording_max_injected) return fail(std::format("{} injected actions in one frame", frame.injected.size()));
	if (!frame.injected.empty()) line["injected"] = json_of(frame.injected);
	// A map is not changed once it is out: the same one is the same actions.
	if (frame.actions != m_last.actions) {
		line["actions"] = frame.actions ? json::value(json_of(*frame.actions)) : json::value(nullptr);
		const bool fits = !frame.actions || (frame.actions->size() <= k_recording_max_actions
			&& std::ranges::all_of(frame.actions->actions(), [](const inp::action& action) { return action.bindings.size() <= k_recording_max_bindings; }));
		if (!fits || ++m_action_maps > k_recording_max_action_maps) return fail("the actions are too many, or changed too often");
	}
	if (frame.run) line["run"] = json_of(*frame.run);
	if (frame.views.size() > k_recording_max_views) return fail(std::format("{} cameras in one frame", frame.views.size()));
	if (!std::ranges::all_of(frame.views, is_recordable_view, &recorded_view::rect) || area_of(frame.views) > k_recording_max_views_area) {
		return fail("the views of the cameras are larger than a recording can say");
	}
	if (!frame.views.empty()) line["views"] = json_of(frame.views);
	if (!frame.text.empty()) line["text"] = json_of(frame.text);
	if (!same_pad(m_last.input.gamepad, frame.input.gamepad) || m_last.input.gamepad_press_threshold != frame.input.gamepad_press_threshold) {
		json::value pad = json_of(frame.input.gamepad);
		if (auto* object = pad.if_object()) (*object)["press"] = static_cast<double>(frame.input.gamepad_press_threshold);
		line["pad"] = std::move(pad);
	}
	const std::uint64_t index = m_frames++;
	if (line.empty()) {
		return put({ { "dt", static_cast<double>(frame.dt) } });
	}
	m_last = frame;
	line["f"] = index;
	line["dt"] = static_cast<double>(frame.dt);
	return put(line);
}

std::string gs::recording_writer::level_switched()
{
	return put({ { "switched", m_frames - 1 } });
}

std::string gs::recording_writer::strings_changed(std::string_view language)
{
	return put({ { "strings", m_frames - 1 }, { "language", json::string_view(language) } });
}

std::string gs::recording_writer::check(const state_digest& digest)
{
	json::object worlds;
	for (const auto& [world, components] : digest.worlds) {
		json::object hashes;
		for (const auto& [component, hash] : components) hashes[component] = hex(hash);
		worlds[world] = std::move(hashes);
	}
	json::object line{ { "check", m_frames - 1 }, { "worlds", std::move(worlds) } };
	json::array unchecked;
	for (const std::string& type : digest.unchecked) {
		if (m_unchecked.insert(type).second) unchecked.push_back(json::string_view(type));
	}
	if (!unchecked.empty()) line["unchecked"] = std::move(unchecked);
	const std::uint64_t before = m_bytes;
	std::string error = put(line);
	m_largest_check = std::max(m_largest_check, static_cast<std::size_t>(m_bytes - before));
	return error;
}

std::string gs::recording_writer::mark(std::string_view text)
{
	if (m_marks.size() >= k_recording_max_marks || !m_marks.emplace(text).second) return m_error;
	return put({ { "mark", m_frames }, { "text", json::string_view(text) } });
}

std::string gs::recording_writer::end(std::string_view reason)
{
	return put({ { "end", m_frames }, { "reason", json::string_view(reason) } });
}

json::object gs::recording::parsed(text_line where) const
{
	return json::parse(std::string_view{ m_text }.substr(where.at, where.size)).as_object();
}

std::string gs::recording::read_line(const json::object& line, text_line where, recorded_frame& frame)
{
	if (m_ended) return "a line after the end";
	std::string bad;
	const fields from(line, bad);
	if (line.contains("check")) {
		const std::uint64_t index = from.whole("check", 0);
		if (m_frames == 0 || index != m_frames - 1) return "a check that is not of the frame before it";
		if (!digest_of_line(line, bad)) return bad.empty() ? "a check that cannot be read" : bad;
		for (std::string& type : texts_of(from, "unchecked")) m_unchecked.insert(std::move(type));
		m_checks.insert_or_assign(index, where);
		return bad;
	}
	if (line.contains("switched")) {
		if (m_frames == 0 || from.whole("switched", 0) != m_frames - 1) return "a level switch that is not of the frame before it";
		m_switches.insert(m_frames - 1);
		return bad;
	}
	if (line.contains("strings")) {
		if (m_version < 2) return "a line that is none of a recording's";
		if (m_frames == 0 || from.whole("strings", 0) != m_frames - 1) return "a change of strings that is not of the frame before it";
		std::string language = from.text("language");
		if (!line.contains("language") || language.size() > k_recording_max_language) return "a change of strings to no language";
		if (!m_strings.emplace(m_frames - 1, std::move(language)).second) return "the strings change twice in one frame";
		return bad;
	}
	if (line.contains("mark")) {
		if (from.whole("mark", 0) != m_frames) return "a mark out of its order";
		if (m_marks.size() >= k_recording_max_marks) return "too many marks";
		m_marks.push_back({ m_frames, from.text("text") });
		return bad;
	}
	if (line.contains("end")) {
		if (from.whole("end", 0) != m_frames) return "the end counts other frames than there are";
		m_end_reason = from.text("reason");
		m_ended = true;
		return bad;
	}
	if (line.contains("f")) {
		if (from.whole("f", 0) != m_frames) return "a frame out of its order";
		if (m_version < 3 && (line.contains("text") || line.contains("pad") || line.contains("held"))) return "a line that is none of a recording's";
		if (line.contains("actions") && ++m_action_maps > k_recording_max_action_maps) return "the actions change too often";
		if (std::string problem = apply_frame(line, frame); !problem.empty()) return problem;
		++m_frames;
	} else {
		if (!unchanged_frame_of(line)) return "a line that is none of a recording's";
		++m_frames;
	}
	if (m_frames > k_recording_max_frames) return std::format("it has more than {} frames", k_recording_max_frames);
	if (!bad.empty()) return bad;
	m_lines.push_back(where);
	return {};
}

std::shared_ptr<const gs::recording> gs::recording::read(std::string text, std::string& error, std::uint64_t max_bytes)
{
	error.clear();
	if (text.size() > max_bytes) {
		error = std::format("it is larger than {} bytes", max_bytes);
		return nullptr;
	}
	auto out = std::make_shared<recording>();
	out->m_text = std::move(text);
	const std::string_view all = out->m_text;
	recorded_frame frame;
	std::size_t number = 0;
	for (std::size_t at = 0; at < all.size();) {
		++number;
		const std::size_t end = all.find('\n', at);
		if (end == std::string_view::npos) {
			out->m_cut_off = true;
			break;
		}
		const text_line where{ at, end - at };
		at = end + 1;
		if (number > 1 && where.size > k_recording_max_line) {
			error = std::format("line {}: it is longer than {} bytes", number, k_recording_max_line);
			return nullptr;
		}
		boost::system::error_code failed;
		const json::value value = json::parse(all.substr(where.at, where.size), failed);
		std::string problem;
		if (failed || !value.is_object()) problem = "it is no JSON object";
		else if (number > 1) problem = out->read_line(value.as_object(), where, frame);
		else if (problem = read_header(value.as_object(), out->m_header); problem.empty()) {
			// The header was read: the version is a whole number of those this engine knows.
			std::string bad;
			out->m_version = fields(value.as_object(), bad).whole("version", 0);
		}
		if (!problem.empty()) {
			error = number == 1 ? problem : std::format("line {}: {}", number, problem);
			return nullptr;
		}
	}
	if (number == 0 || (number == 1 && out->m_cut_off)) {
		error = "it has no header";
		return nullptr;
	}
	if (out->m_frames == 0) {
		error = "it has no frames";
		return nullptr;
	}
	return out;
}

std::optional<gs::state_digest> gs::recording::check_after(std::uint64_t frame) const
{
	const auto it = m_checks.find(frame);
	if (it == m_checks.end()) return std::nullopt;
	std::string bad;
	return digest_of_line(parsed(it->second), bad);
}

std::optional<std::uint64_t> gs::recording::last_check() const
{
	return m_checks.empty() ? std::nullopt : std::optional{ m_checks.rbegin()->first };
}

const gs::recorded_frame* gs::recording::cursor::next()
{
	if (m_line >= m_of->m_lines.size()) return nullptr;
	const json::object line = m_of->parsed(m_of->m_lines[m_line++]);
	if (line.contains("f")) apply_frame(line, m_frame);
	else repeat_frame(m_frame, unchanged_frame_of(line).value_or(0.f));
	const auto strings = m_of->m_strings.find(m_index);
	m_frame.strings = strings != m_of->m_strings.end() ? std::optional{ strings->second } : std::nullopt;
	m_frame.level_switched = m_of->m_switches.contains(m_index++);
	return &m_frame;
}
