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
		auto out = std::make_shared<inp::action_map>();
		for (const json::value& value : *list) {
			const json::array* action = value.if_array();
			if (!action || action->size() != 2 || !(*action)[0].is_string() || !(*action)[1].is_array()) return from.fail<result>(name);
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
		out["seed"] = header.seed;
		out["check_every"] = header.check_every;
		if (header.actions) out["actions"] = json_of(*header.actions);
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
		out.reserve(list->size());
		for (const json::value& value : *list) {
			if (!value.is_object()) return from.fail<std::vector<gs::recorded_view>>(name);
			const fields view(value.as_object(), bad);
			const glm::ivec4 rect = ints_of<4>(view, "rect", glm::ivec4{ 0 });
			if (rect.z < 0 || rect.w < 0 || rect.z > gs::k_recording_max_view || rect.w > gs::k_recording_max_view) {
				return view.fail<std::vector<gs::recorded_view>>("rect");
			}
			out.push_back({ view.text("world"),
				static_cast<std::uint32_t>(view.whole("camera", 0, std::numeric_limits<std::uint32_t>::max())), rect });
		}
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
		out.seed = from.whole("seed", 0);
		out.check_every = static_cast<std::uint32_t>(from.whole("check_every", 0, std::numeric_limits<std::uint32_t>::max()));
		out.actions = actions_of(from, "actions");
		for (auto& [tag, text] : pairs_of(from, "documents")) out.documents.push_back({ std::move(tag), std::move(text) });
		out.not_recorded = texts_of(from, "not_recorded");
		return bad;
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
		if (const json::object* feed = from.object("feed")) frame.feed = feed_of(*feed, bad);
		frame.window = ints_of<2>(from, "window", frame.window);
		frame.quiet = from.flag("quiet", frame.quiet);
		frame.level_switched = from.flag("level_switched", false);
		frame.injected = edges_of(from, "injected");
		frame.run.reset();
		if (const json::object* run = from.object("run")) frame.run = run_of(*run, bad);
		frame.views = views_of(from, "views", bad);
		return bad;
	}

	void repeat_frame(gs::recorded_frame& frame, float dt)
	{
		frame.dt = dt;
		frame.input.scroll = glm::vec2{ 0.f };
		frame.cursor_jumped = false;
		frame.level_switched = false;
		frame.injected.clear();
		frame.run.reset();
		frame.views.clear();
	}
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

gs::recording_writer::recording_writer(sink out)
	: m_out(std::move(out))
{
}

std::string gs::recording_writer::put(const json::object& line)
{
	if (!m_error.empty()) return m_error;
	std::string text = json::serialize(line);
	text += '\n';
	m_bytes += text.size();
	return m_error = m_out(text);
}

std::string gs::recording_writer::begin(const recording_header& header)
{
	return put(json_of(header));
}

std::string gs::recording_writer::flush()
{
	if (m_run.empty()) return m_error;
	json::array run;
	run.reserve(m_run.size());
	for (const float dt : m_run) run.push_back(static_cast<double>(dt));
	m_run.clear();
	return put({ { "dt", std::move(run) } });
}

std::string gs::recording_writer::add(const recorded_frame& frame)
{
	json::object line;
	if (json::array keys = changes_of(m_last.input.keyboard, frame.input.keyboard); !keys.empty()) line["keys"] = std::move(keys);
	if (json::array buttons = changes_of(m_last.input.mouse, frame.input.mouse); !buttons.empty()) line["buttons"] = std::move(buttons);
	if (frame.input.mouse_pos != m_last.input.mouse_pos) line["at"] = json_of(frame.input.mouse_pos);
	if (frame.cursor_jumped) line["jumped"] = true;
	if (frame.input.scroll != glm::vec2{ 0.f }) line["wheel"] = json_of(frame.input.scroll);
	if (frame.feed != m_last.feed) line["feed"] = json_of(frame.feed);
	if (frame.window != m_last.window) line["window"] = json_of(frame.window);
	if (frame.quiet != m_last.quiet) line["quiet"] = frame.quiet;
	if (frame.level_switched) line["level_switched"] = true;
	if (!frame.injected.empty()) line["injected"] = json_of(frame.injected);
	if (frame.run) line["run"] = json_of(*frame.run);
	if (!frame.views.empty()) line["views"] = json_of(frame.views);
	const std::uint64_t index = m_frames++;
	if (line.empty()) {
		m_run.push_back(frame.dt);
		return m_error;
	}
	m_last = frame;
	flush();
	line["f"] = index;
	line["dt"] = static_cast<double>(frame.dt);
	return put(line);
}

std::string gs::recording_writer::check(const state_digest& digest)
{
	flush();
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
	return put(line);
}

std::string gs::recording_writer::mark(std::string_view text)
{
	if (!m_marks.emplace(text).second) return m_error;
	flush();
	return put({ { "mark", m_frames }, { "text", json::string_view(text) } });
}

std::string gs::recording_writer::end(std::string_view reason)
{
	flush();
	return put({ { "end", m_frames }, { "reason", json::string_view(reason) } });
}

std::string gs::recording::read_line(const json::object& line)
{
	if (m_ended) return "a line after the end";
	std::string bad;
	const fields from(line, bad);
	if (line.contains("check")) {
		const std::uint64_t frame = from.whole("check", 0);
		if (m_frames == 0 || frame != m_frames - 1) return "a check that is not of the frame before it";
		const json::object* worlds = from.object("worlds");
		if (!worlds) return "a check without worlds";
		state_digest digest;
		for (const auto& [world, components] : *worlds) {
			if (!components.is_object()) return "a check that cannot be read";
			auto& hashes = digest.worlds[std::string{ world.data(), world.size() }];
			for (const auto& [component, value] : components.as_object()) {
				const auto hash = value.is_string() ? from_hex(text_of(value.as_string())) : std::nullopt;
				if (!hash) return "a check that cannot be read";
				hashes[std::string{ component.data(), component.size() }] = *hash;
			}
		}
		for (std::string& type : texts_of(from, "unchecked")) m_unchecked.insert(std::move(type));
		m_checks.insert_or_assign(frame, std::move(digest));
		return bad;
	}
	if (line.contains("mark")) {
		if (from.whole("mark", 0) != m_frames) return "a mark out of its order";
		m_marks.push_back({ m_frames, from.text("text") });
		return bad;
	}
	if (line.contains("end")) {
		if (from.whole("end", 0) != m_frames) return "the end counts other frames than there are";
		m_end_reason = from.text("reason");
		m_ended = true;
		return bad;
	}
	block next;
	if (line.contains("f")) {
		if (from.whole("f", 0) != m_frames) return "a frame out of its order";
		next.change = line;
		++m_frames;
	} else {
		const json::array* run = from.list("dt");
		if (!run) return "a line that is none of a recording's";
		next.run.reserve(run->size());
		for (const json::value& value : *run) {
			const auto dt = fields::real_of(value);
			if (!dt || *dt < 0.f) return "a frame time that is no time";
			next.run.push_back(*dt);
		}
		m_frames += next.run.size();
	}
	if (m_frames > k_recording_max_frames) return std::format("it has more than {} frames", k_recording_max_frames);
	if (!bad.empty()) return bad;
	m_blocks.push_back(std::move(next));
	return {};
}

std::shared_ptr<const gs::recording> gs::recording::read(std::string_view text, std::string& error)
{
	error.clear();
	if (text.size() > k_recording_max_bytes) {
		error = std::format("it is larger than {} MiB", k_recording_max_bytes / (1024 * 1024));
		return nullptr;
	}
	auto out = std::make_shared<recording>();
	recorded_frame checked;
	std::size_t number = 0;
	while (!text.empty()) {
		++number;
		const std::size_t length = text.find('\n');
		if (length == std::string_view::npos) {
			out->m_cut_off = true;
			break;
		}
		const std::string_view line = text.substr(0, length);
		text.remove_prefix(length + 1);
		boost::system::error_code failed;
		const json::value value = json::parse(line, failed);
		std::string problem;
		if (failed || !value.is_object()) {
			problem = "it is no JSON object";
		} else if (number == 1) {
			problem = read_header(value.as_object(), out->m_header);
		} else {
			problem = out->read_line(value.as_object());
			if (problem.empty() && value.as_object().contains("f")) problem = apply_frame(value.as_object(), checked);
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

const gs::state_digest* gs::recording::check_after(std::uint64_t frame) const
{
	const auto it = m_checks.find(frame);
	return it == m_checks.end() ? nullptr : &it->second;
}

const gs::recorded_frame* gs::recording::cursor::next()
{
	while (m_block < m_of->m_blocks.size()) {
		const block& now = m_of->m_blocks[m_block];
		if (now.run.empty()) {
			++m_block;
			if (now.change.empty()) continue;
			apply_frame(now.change, m_frame);
			return &m_frame;
		}
		if (m_in_block < now.run.size()) {
			repeat_frame(m_frame, now.run[m_in_block++]);
			return &m_frame;
		}
		++m_block;
		m_in_block = 0;
	}
	return nullptr;
}
