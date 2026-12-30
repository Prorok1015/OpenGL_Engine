#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
	constexpr std::string_view k_prefix = "game/";

	// The switches of the game host under game/ (game_host_module.cpp): a player's file that set them would close the game or
	// change its first level (#1902). --set and the config files still do.
	constexpr std::string_view k_host_names[] = { "start_level", "exit_after_level_loaded", "first_picture_wait_seconds" };

	// The kinds of the variable alternatives, in their order.
	cfg::user_setting_kind kind_of(std::size_t index)
	{
		constexpr cfg::user_setting_kind kinds[] = { cfg::user_setting_kind::boolean, cfg::user_setting_kind::integer,
			cfg::user_setting_kind::real, cfg::user_setting_kind::text };
		return kinds[index];
	}

	std::string text_of(bool value) { return value ? "true" : "false"; }
	std::string text_of(int value) { return std::to_string(value); }
	std::string text_of(float value)
	{
		char buffer[64];
		const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
		return std::string(buffer, result.ptr);
	}

	// What a setting accepts, copied from its meta when it is declared.
	struct rules {
		double min = 0.0;
		double max = 0.0;
		double step = 0.0;
		std::vector<std::string> options;

		bool has_range() const { return max > min; }
	};

	// Puts a value inside the rules; false when it cannot be (the caller keeps what it had).
	bool fit(bool&, const rules&, std::string&) { return true; }

	bool fit(int& value, const rules& r, std::string& problem)
	{
		if (r.has_range() && (value < r.min || value > r.max)) {
			const int fitted = static_cast<int>(std::clamp(static_cast<double>(value), r.min, r.max));
			problem = std::format("{} is outside {}..{}, taken as {}", value, r.min, r.max, fitted);
			value = fitted;
		}
		return true;
	}

	bool fit(float& value, const rules& r, std::string& problem)
	{
		if (!std::isfinite(value)) {
			problem = "a number is expected, not NaN or an infinity";
			return false;
		}
		if (r.has_range() && (value < r.min || value > r.max)) {
			const float fitted = static_cast<float>(std::clamp(static_cast<double>(value), r.min, r.max));
			problem = std::format("{} is outside {}..{}, taken as {}", value, r.min, r.max, fitted);
			value = fitted;
		}
		return true;
	}

	bool fit(std::string& value, const rules& r, std::string& problem)
	{
		if (!r.options.empty() && std::ranges::find(r.options, value) == r.options.end()) {
			problem = std::format("'{}' is not one of the options", value);
			return false;
		}
		return true;
	}

	// The engine's variable of a setting: every value a layer puts on it goes through the rules of the meta, so a project file or
	// --set cannot give what set() would not.
	template<class T>
	class setting_variable final : public cfg::variable<T> {
	public:
		setting_variable(std::string name, T default_value, rules r, std::function<void()> changed)
			: cfg::variable<T>(name, std::move(default_value)), m_name(std::move(name)), m_rules(std::move(r)), m_changed(std::move(changed)) {}

		void reset_to_default() override
		{
			m_before = this->cfg::variable<T>::operator*();
			cfg::variable<T>::reset_to_default();
		}

		// Once per replay of the layers, after the last one: one comparison of typed values, whatever the layers wrote in between.
		void layers_applied() override
		{
			if (m_changed && m_before && !(*m_before == this->cfg::variable<T>::operator*())) {
				m_changed();
			}
			m_before.reset();
		}

		void update(const std::filesystem::path& location, std::string_view text) override
		{
			T before = this->cfg::variable<T>::operator*();
			cfg::variable<T>::update(location, text);
			T& now = this->cfg::variable<T>::operator*();
			std::string problem;
			if (!fit(now, m_rules, problem)) {
				now = std::move(before);
				cfg::refuse_value(m_name, problem);
			} else if (!problem.empty()) {
				cfg::warn_wrong_kind(m_name, problem);
			}
		}

	private:
		std::string m_name;
		rules m_rules;
		std::function<void()> m_changed;
		std::optional<T> m_before;
	};

	bool parse_for(std::string_view text, bool& out) { out = text == "true" || text == "1"; return true; }
	bool parse_for(std::string_view text, int& out)
	{
		const auto number = cfg::parse_int(text);
		if (number) out = *number;
		return number.has_value();
	}
	bool parse_for(std::string_view text, float& out)
	{
		const auto number = cfg::parse_float(text);
		if (number) out = *number;
		return number.has_value();
	}
	bool parse_for(std::string_view text, std::string& out) { out = std::string{ text }; return true; }

	template<class T>
	T& value_of(std::unique_ptr<cfg::variable<T>>& variable)
	{
		return **variable;
	}
}

struct gs::game_settings::impl {
	using variable = std::variant<std::unique_ptr<cfg::variable<bool>>, std::unique_ptr<cfg::variable<int>>,
		std::unique_ptr<cfg::variable<float>>, std::unique_ptr<cfg::variable<std::string>>>;

	struct entry {
		std::uint32_t id = 0;
		// False while the declaration applies the layers: the value it starts with is not a change.
		bool armed = false;
		bool queued = false;
		std::string name;
		variable var;
		rules accepts;
		setting_meta meta;
		std::string label;
		std::string description;
		std::string category;
		std::string declared_default;
	};

	entry* find(std::uint32_t id)
	{
		return id >= 1 && id <= entries.size() ? entries[id - 1].get() : nullptr;
	}

	const entry* find(std::uint32_t id) const
	{
		return id >= 1 && id <= entries.size() ? entries[id - 1].get() : nullptr;
	}

	// 0 when no setting has the name; `other_kind` when one has, of another kind.
	std::uint32_t existing(const std::string& name, std::size_t kind, bool& other_kind) const
	{
		other_kind = false;
		for (std::size_t i = 0; i < entries.size(); ++i) {
			if (entries[i]->name == name) {
				other_kind = entries[i]->var.index() != kind;
				return other_kind ? 0 : static_cast<std::uint32_t>(i + 1);
			}
		}
		return 0;
	}

	// The meta as the rules and the strings it is made of; false (logged) when it does not fit the kind.
	bool read_meta(std::string_view name, std::size_t kind, const setting_meta& meta, rules& out) const
	{
		const auto refuse = [&](const char* why) {
			egLOG_ERROR("config", "setting '{}' refused: {}", name, why);
			return false;
		};
		if (!std::isfinite(meta.min) || !std::isfinite(meta.max) || !std::isfinite(meta.step) || meta.step < 0.0) {
			return refuse("the range and the step must be finite numbers, the step not negative");
		}
		if (meta.flags != 0 || std::ranges::any_of(meta.reserved, [](std::uint64_t word) { return word != 0; })) {
			return refuse("the flags and the reserved words of the meta must be zero");
		}
		if (kind == 2) {
			const double limit = std::numeric_limits<float>::max();
			if (meta.min < -limit || meta.max > limit || meta.min > limit || meta.max < -limit) {
				return refuse("the range of a float setting must be inside the float range");
			}
		}
		out.min = meta.min;
		out.max = meta.max;
		out.step = meta.step;
		if (kind == 1 && out.has_range()) {
			const bool whole = out.min == std::floor(out.min) && out.max == std::floor(out.max);
			const bool inside = out.min >= std::numeric_limits<int>::min() && out.max <= std::numeric_limits<int>::max();
			if (!whole || !inside) return refuse("the range of an int setting must be whole numbers inside the int range");
		}
		if (meta.options != nullptr) {
			for (std::uint32_t i = 0; i < meta.option_count; ++i) {
				out.options.push_back(meta.options[i] ? meta.options[i] : "");
			}
		}
		return true;
	}

	void keep_meta(entry& made, const setting_meta& meta)
	{
		made.meta = meta;
		made.label = meta.label ? meta.label : "";
		made.description = meta.description ? meta.description : "";
		made.category = meta.category ? meta.category : "";
		made.meta.label = made.label.c_str();
		made.meta.description = made.description.c_str();
		made.meta.category = made.category.c_str();
		made.meta.options = nullptr;
		made.meta.option_count = static_cast<std::uint32_t>(made.accepts.options.size());
	}

	// The declaration of a name that is already a setting: the first one stays; a different default or meta is logged.
	void note_redeclaration(const entry& first, const std::string& default_text, const rules& wanted, const setting_meta& meta) const
	{
		const bool same = first.declared_default == default_text && first.accepts.min == wanted.min && first.accepts.max == wanted.max && first.accepts.step == wanted.step
			&& first.accepts.options == wanted.options && first.label == (meta.label ? meta.label : "")
			&& first.description == (meta.description ? meta.description : "") && first.category == (meta.category ? meta.category : "");
		if (!same) {
			egLOG_WARN("config", "setting '{}' is declared again with another default or meta: the first declaration stays", first.name);
		}
	}

	// The common part of the four declarations; null when it is refused (logged).
	template<class T>
	entry* declare(std::string_view name, std::size_t kind, T default_value, const setting_meta& meta, std::uint32_t& id, bool& reused)
	{
		cfg::assert_main_thread();
		id = 0;
		reused = false;
		if (const std::string problem = gs::game_settings::name_problem(name); !problem.empty()) {
			egLOG_ERROR("config", "setting '{}' refused: {}", name, problem);
			return nullptr;
		}
		rules wanted;
		if (!read_meta(name, kind, meta, wanted)) return nullptr;
		bool other_kind = false;
		const std::uint32_t found = existing(std::string{ name }, kind, other_kind);
		if (other_kind) {
			egLOG_ERROR("config", "setting '{}' refused: the name is declared with another kind", name);
			return nullptr;
		}
		std::string problem;
		if (!fit(default_value, wanted, problem)) {
			egLOG_ERROR("config", "setting '{}' refused: its default is wrong: {}", name, problem);
			return nullptr;
		}
		if (!problem.empty()) {
			egLOG_WARN("config", "setting '{}': the default {}", name, problem);
		}
		std::string default_text;
		if constexpr (std::is_same_v<T, std::string>) default_text = default_value; else default_text = text_of(default_value);
		if (found != 0) {
			note_redeclaration(*entries[found - 1], default_text, wanted, meta);
			id = found;
			reused = true;
			return entries[found - 1].get();
		}
		if (entries.size() >= gs::game_settings::k_max_settings) {
			egLOG_ERROR("config", "setting '{}' refused: {} settings are declared", name, gs::game_settings::k_max_settings);
			return nullptr;
		}
		auto made = std::make_unique<entry>();
		made->id = static_cast<std::uint32_t>(entries.size() + 1);
		made->name = std::string{ name };
		made->accepts = wanted;
		made->declared_default = default_text;
		made->var = std::unique_ptr<cfg::variable<T>>(
			std::make_unique<setting_variable<T>>(std::string{ k_prefix } + made->name, std::move(default_value), wanted,
				[this, raw = made.get()] { note_change(*raw); }));
		keep_meta(*made, meta);
		cfg::note_value_kind(std::string{ k_prefix } + made->name, kind_of(kind));
		entries.push_back(std::move(made));
		id = static_cast<std::uint32_t>(entries.size());
		cfg::reapply_layers(std::string{ k_prefix } + entries.back()->name);
		entries.back()->armed = true;
		return entries.back().get();
	}

	// One entry per setting between two takes, however many times the value changed.
	void note_change(entry& changed)
	{
		if (!changed.armed) return;
		++generation;
		if (!changed.queued) {
			changed.queued = true;
			pending.push_back(changed.id);
		}
	}

	// The highest layer whose text gives the value the variable holds (a layer that was refused, or clamped to something
	// else, is not the source).
	setting_source source_of(const entry& found) const
	{
		const std::string full = std::string{ k_prefix } + found.name;
		constexpr std::pair<cfg::value_layer, setting_source> order[] = { { cfg::value_layer::cli, setting_source::command_line },
			{ cfg::value_layer::user, setting_source::user }, { cfg::value_layer::project, setting_source::project } };
		for (const auto& [layer, source] : order) {
			const std::optional<std::string> text = cfg::layer_value(layer, full);
			if (!text) continue;
			const bool gives_current = std::visit([&](const auto& variable) {
				using value_type = std::decay_t<decltype(**variable)>;
				value_type value{};
				if (!parse_for(*text, value)) return false;
				std::string problem;
				return fit(value, found.accepts, problem) && value == **variable;
			}, found.var);
			if (gives_current) return source;
		}
		return setting_source::default_value;
	}

	std::uint64_t generation = 0;
	std::vector<std::uint32_t> pending;

	std::vector<std::unique_ptr<entry>> entries;
	user_settings* file = nullptr;
};

gs::game_settings::game_settings(user_settings* file) : m_impl(std::make_unique<impl>())
{
	m_impl->file = file;
}

gs::game_settings::~game_settings() = default;

std::string gs::game_settings::name_problem(std::string_view name)
{
	if (name.empty()) return "the name is empty";
	if (name.size() > k_max_name_bytes) return std::format("the name is over {} bytes", k_max_name_bytes);
	bool part_start = true;
	for (const char c : name) {
		if (c == '/') {
			if (part_start) return "an empty part ('/' at the start or two in a row)";
			part_start = true;
			continue;
		}
		const bool allowed = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
		if (!allowed) return "only a-z, 0-9, '_' and '/' are allowed";
		part_start = false;
	}
	if (part_start) return "the name ends with '/'";
	if (std::ranges::find(k_host_names, name) != std::end(k_host_names)) return "the name is a switch of the game host";
	return {};
}

gs::setting_bool gs::game_settings::declare_bool(std::string_view name, bool default_value, const setting_meta& meta)
{
	std::uint32_t id = 0;
	bool reused = false;
	impl::entry* made = m_impl->declare<bool>(name, 0, default_value, meta, id, reused);
	return made ? setting_bool{ id, &value_of(std::get<0>(made->var)) } : setting_bool{};
}

gs::setting_int gs::game_settings::declare_int(std::string_view name, int default_value, const setting_meta& meta)
{
	std::uint32_t id = 0;
	bool reused = false;
	impl::entry* made = m_impl->declare<int>(name, 1, default_value, meta, id, reused);
	return made ? setting_int{ id, &value_of(std::get<1>(made->var)) } : setting_int{};
}

gs::setting_float gs::game_settings::declare_float(std::string_view name, float default_value, const setting_meta& meta)
{
	std::uint32_t id = 0;
	bool reused = false;
	impl::entry* made = m_impl->declare<float>(name, 2, default_value, meta, id, reused);
	return made ? setting_float{ id, &value_of(std::get<2>(made->var)) } : setting_float{};
}

gs::setting_text gs::game_settings::declare_text(std::string_view name, std::string_view default_value, const setting_meta& meta)
{
	std::uint32_t id = 0;
	bool reused = false;
	impl::entry* made = m_impl->declare<std::string>(name, 3, std::string{ default_value }, meta, id, reused);
	return made ? setting_text{ id } : setting_text{};
}

namespace {
	std::string full_name(const std::string& name) { return std::string{ k_prefix } + name; }
}

namespace {
	// The entry a handle of `kind` names; null (logged) for an id that is not a setting here or is another kind.
	template<class Entry>
	Entry* checked(Entry* found, std::uint32_t id, std::size_t kind, const char* what)
	{
		if (!found) {
			egLOG_WARN("config", "{}: {} is not a setting of this module", what, id);
			return nullptr;
		}
		if (found->var.index() != kind) {
			egLOG_WARN("config", "{}: '{}' is another kind of setting", what, found->name);
			return nullptr;
		}
		return found;
	}
}

bool gs::game_settings::set(setting_bool setting, bool value)
{
	impl::entry* found = checked(m_impl->find(setting.id), setting.id, 0, "set(bool)");
	if (!found) return false;
	return cfg::set_layer_value(cfg::value_layer::user, full_name(found->name), text_of(value));
}

bool gs::game_settings::set(setting_int setting, int value)
{
	impl::entry* found = checked(m_impl->find(setting.id), setting.id, 1, "set(int)");
	if (!found) return false;
	std::string problem;
	fit(value, found->accepts, problem);
	return cfg::set_layer_value(cfg::value_layer::user, full_name(found->name), text_of(value));
}

bool gs::game_settings::set(setting_float setting, float value)
{
	impl::entry* found = checked(m_impl->find(setting.id), setting.id, 2, "set(float)");
	if (!found) return false;
	std::string problem;
	if (!fit(value, found->accepts, problem)) {
		egLOG_WARN("config", "setting '{}': {}", found->name, problem);
		return false;
	}
	const std::string text = text_of(value);
	if (!cfg::parse_float(text)) {
		egLOG_WARN("config", "setting '{}': {} cannot be read back as a float", found->name, text);
		return false;
	}
	return cfg::set_layer_value(cfg::value_layer::user, full_name(found->name), text);
}

bool gs::game_settings::set(setting_text setting, std::string_view value)
{
	impl::entry* found = checked(m_impl->find(setting.id), setting.id, 3, "set(text)");
	if (!found) return false;
	std::string text{ value };
	if (const std::string why = user_setting_text_problem(text); !why.empty()) {
		egLOG_WARN("config", "setting '{}': {}", found->name, why);
		return false;
	}
	std::string problem;
	if (!fit(text, found->accepts, problem)) {
		egLOG_WARN("config", "setting '{}': {}", found->name, problem);
		return false;
	}
	return cfg::set_layer_value(cfg::value_layer::user, full_name(found->name), text);
}

bool gs::game_settings::reset(std::uint32_t id)
{
	impl::entry* found = m_impl->find(id);
	if (!found) {
		egLOG_WARN("config", "reset: {} is not a setting of this module", id);
		return false;
	}
	cfg::clear_layer_value(cfg::value_layer::user, full_name(found->name));
	return true;
}

bool gs::game_settings::save()
{
	cfg::assert_main_thread();
	return m_impl->file != nullptr && m_impl->file->save_if_changed();
}

bool gs::game_settings::pinned_by_command_line(std::uint32_t id) const
{
	const impl::entry* found = m_impl->find(id);
	return found && cfg::layer_value(cfg::value_layer::cli, full_name(found->name)).has_value();
}

std::size_t gs::game_settings::copy_text(setting_text setting, char* destination, std::size_t capacity) const
{
	cfg::assert_main_thread();
	const impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 3) return 0;
	const std::string& text = **std::get<3>(found->var);
	if (destination != nullptr && capacity > 0) {
		const std::size_t copied = std::min(text.size(), capacity - 1);
		std::memcpy(destination, text.data(), copied);
		destination[copied] = '\0';
	}
	return text.size();
}

std::uint64_t gs::game_settings::generation() const
{
	cfg::assert_main_thread();
	return m_impl->generation;
}

std::uint32_t gs::game_settings::count() const
{
	cfg::assert_main_thread();
	return static_cast<std::uint32_t>(m_impl->entries.size());
}

bool gs::game_settings::describe(std::uint32_t id, setting_info& info) const
{
	const impl::entry* found = m_impl->find(id);
	if (!found) {
		egLOG_WARN("config", "describe: {} is not a setting of this module", id);
		return false;
	}
	info = setting_info{};
	info.kind = static_cast<setting_kind>(found->var.index());
	info.source = m_impl->source_of(*found);
	std::memcpy(info.name, found->name.data(), std::min(found->name.size(), sizeof(info.name) - 1));
	info.label = found->label.c_str();
	info.description = found->description.c_str();
	info.category = found->category.c_str();
	info.min = found->accepts.min;
	info.max = found->accepts.max;
	info.step = found->accepts.step;
	info.option_count = static_cast<std::uint32_t>(found->accepts.options.size());
	return true;
}

std::size_t gs::game_settings::copy_value(std::uint32_t id, char* destination, std::size_t capacity) const
{
	cfg::assert_main_thread();
	const impl::entry* found = m_impl->find(id);
	if (!found) return 0;
	const std::string text = std::visit([](const auto& variable) {
		const auto& value = **variable;
		if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>) return value;
		else return text_of(value);
	}, found->var);
	if (destination != nullptr && capacity > 0) {
		const std::size_t copied = std::min(text.size(), capacity - 1);
		std::memcpy(destination, text.data(), copied);
		destination[copied] = '\0';
	}
	return text.size();
}

const char* gs::game_settings::option(std::uint32_t id, std::uint32_t index) const
{
	cfg::assert_main_thread();
	const impl::entry* found = m_impl->find(id);
	if (!found || index >= found->accepts.options.size()) return nullptr;
	return found->accepts.options[index].c_str();
}

std::size_t gs::game_settings::take_changes(setting_changed* destination, std::size_t capacity)
{
	cfg::assert_main_thread();
	std::size_t written = 0;
	std::size_t index = 0;
	for (; index < m_impl->pending.size() && written < capacity; ++index) {
		impl::entry* found = m_impl->find(m_impl->pending[index]);
		if (!found) continue;
		found->queued = false;
		setting_changed event;
		std::memcpy(event.name, found->name.data(), std::min(found->name.size(), sizeof(event.name) - 1));
		destination[written++] = event;
	}
	m_impl->pending.erase(m_impl->pending.begin(), m_impl->pending.begin() + static_cast<std::ptrdiff_t>(index));
	return written;
}

std::size_t gs::game_settings::pending_changes() const
{
	cfg::assert_main_thread();
	return m_impl->pending.size();
}
