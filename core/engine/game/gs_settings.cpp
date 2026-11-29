#include <snk/game/gs_settings.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
	constexpr std::string_view k_prefix = "game/";

	std::string text_of(bool value) { return value ? "true" : "false"; }
	std::string text_of(int value) { return std::to_string(value); }
	std::string text_of(float value)
	{
		char buffer[64];
		const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
		return std::string(buffer, result.ptr);
	}
}

struct gs::game_settings::impl {
	using variable = std::variant<std::unique_ptr<cfg::variable<bool>>, std::unique_ptr<cfg::variable<int>>,
		std::unique_ptr<cfg::variable<float>>, std::unique_ptr<cfg::variable<std::string>>>;

	struct entry {
		std::string name;
		variable var;
		setting_meta meta;
		std::string label;
		std::vector<std::string> options;
	};

	entry* find(std::uint32_t id)
	{
		return id >= 1 && id <= entries.size() ? entries[id - 1].get() : nullptr;
	}

	const entry* find(std::uint32_t id) const
	{
		return id >= 1 && id <= entries.size() ? entries[id - 1].get() : nullptr;
	}

	// The id of a setting already declared under the name (0: none); `kind` is the index of its variable.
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

	// 0 when it is refused (logged); `reused` when the name was declared before.
	bool admit(std::string_view name, std::size_t kind, std::uint32_t& reused)
	{
		reused = 0;
		if (const std::string problem = gs::game_settings::name_problem(name); !problem.empty()) {
			egLOG_ERROR("config", "setting '{}' refused: {}", name, problem);
			return false;
		}
		bool other_kind = false;
		reused = existing(std::string{ name }, kind, other_kind);
		if (other_kind) {
			egLOG_ERROR("config", "setting '{}' refused: the name is declared with another kind", name);
			return false;
		}
		if (reused == 0 && entries.size() >= gs::game_settings::k_max_settings) {
			egLOG_ERROR("config", "setting '{}' refused: {} settings are declared", name, gs::game_settings::k_max_settings);
			return false;
		}
		return true;
	}

	void copy_meta(entry& made, const setting_meta& meta)
	{
		made.meta = meta;
		made.label = meta.label ? meta.label : "";
		made.meta.label = made.label.c_str();
		if (meta.options != nullptr) {
			for (std::uint32_t i = 0; i < meta.option_count; ++i) {
				made.options.push_back(meta.options[i] ? meta.options[i] : "");
			}
		}
		made.meta.options = nullptr;
		made.meta.option_count = static_cast<std::uint32_t>(made.options.size());
	}

	std::vector<std::unique_ptr<entry>> entries;
};

gs::game_settings::game_settings() : m_impl(std::make_unique<impl>()) {}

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
	return {};
}

gs::setting_bool gs::game_settings::declare_bool(std::string_view name, bool default_value, const setting_meta& meta)
{
	std::uint32_t reused = 0;
	if (!m_impl->admit(name, 0, reused)) return {};
	if (reused != 0) {
		return { reused, &**std::get<0>(m_impl->find(reused)->var) };
	}
	auto made = std::make_unique<impl::entry>();
	made->name = std::string{ name };
	made->var = std::make_unique<cfg::variable<bool>>(std::string{ k_prefix } + made->name, default_value);
	m_impl->copy_meta(*made, meta);
	const bool* value = &**std::get<0>(made->var);
	m_impl->entries.push_back(std::move(made));
	return { static_cast<std::uint32_t>(m_impl->entries.size()), value };
}

gs::setting_int gs::game_settings::declare_int(std::string_view name, int default_value, const setting_meta& meta)
{
	std::uint32_t reused = 0;
	if (!m_impl->admit(name, 1, reused)) return {};
	if (reused != 0) {
		return { reused, &**std::get<1>(m_impl->find(reused)->var) };
	}
	auto made = std::make_unique<impl::entry>();
	made->name = std::string{ name };
	made->var = std::make_unique<cfg::variable<int>>(std::string{ k_prefix } + made->name, default_value);
	m_impl->copy_meta(*made, meta);
	const int* value = &**std::get<1>(made->var);
	m_impl->entries.push_back(std::move(made));
	return { static_cast<std::uint32_t>(m_impl->entries.size()), value };
}

gs::setting_float gs::game_settings::declare_float(std::string_view name, float default_value, const setting_meta& meta)
{
	std::uint32_t reused = 0;
	if (!m_impl->admit(name, 2, reused)) return {};
	if (reused != 0) {
		return { reused, &**std::get<2>(m_impl->find(reused)->var) };
	}
	auto made = std::make_unique<impl::entry>();
	made->name = std::string{ name };
	made->var = std::make_unique<cfg::variable<float>>(std::string{ k_prefix } + made->name, default_value);
	m_impl->copy_meta(*made, meta);
	const float* value = &**std::get<2>(made->var);
	m_impl->entries.push_back(std::move(made));
	return { static_cast<std::uint32_t>(m_impl->entries.size()), value };
}

gs::setting_text gs::game_settings::declare_text(std::string_view name, std::string_view default_value, const setting_meta& meta)
{
	std::uint32_t reused = 0;
	if (!m_impl->admit(name, 3, reused)) return {};
	if (reused != 0) {
		return { reused };
	}
	auto made = std::make_unique<impl::entry>();
	made->name = std::string{ name };
	made->var = std::make_unique<cfg::variable<std::string>>(std::string{ k_prefix } + made->name, std::string{ default_value });
	m_impl->copy_meta(*made, meta);
	m_impl->entries.push_back(std::move(made));
	return { static_cast<std::uint32_t>(m_impl->entries.size()) };
}

namespace {
	template<class Number>
	Number clamped(Number value, double min, double max)
	{
		if (!(max > min)) return value;
		return static_cast<Number>(std::clamp(static_cast<double>(value), min, max));
	}
}

bool gs::game_settings::set(setting_bool setting, bool value)
{
	impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 0) return false;
	return cfg::set_layer_value(cfg::value_layer::user, std::string{ k_prefix } + found->name, text_of(value));
}

bool gs::game_settings::set(setting_int setting, int value)
{
	impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 1) return false;
	return cfg::set_layer_value(cfg::value_layer::user, std::string{ k_prefix } + found->name,
		text_of(clamped(value, found->meta.min, found->meta.max)));
}

bool gs::game_settings::set(setting_float setting, float value)
{
	impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 2) return false;
	return cfg::set_layer_value(cfg::value_layer::user, std::string{ k_prefix } + found->name,
		text_of(clamped(value, found->meta.min, found->meta.max)));
}

bool gs::game_settings::set(setting_text setting, std::string_view value)
{
	impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 3) return false;
	if (!found->options.empty() && std::ranges::find(found->options, std::string{ value }) == found->options.end()) {
		egLOG_WARN("config", "setting '{}': '{}' is not one of its options", found->name, value);
		return false;
	}
	return cfg::set_layer_value(cfg::value_layer::user, std::string{ k_prefix } + found->name, value);
}

bool gs::game_settings::reset(std::uint32_t id)
{
	impl::entry* found = m_impl->find(id);
	if (!found) return false;
	cfg::clear_layer_value(cfg::value_layer::user, std::string{ k_prefix } + found->name);
	return true;
}

std::size_t gs::game_settings::copy_text(setting_text setting, char* destination, std::size_t capacity) const
{
	const impl::entry* found = m_impl->find(setting.id);
	if (!found || found->var.index() != 3 || destination == nullptr || capacity == 0) return 0;
	const std::string& text = **std::get<3>(found->var);
	const std::size_t copied = std::min(text.size(), capacity - 1);
	std::memcpy(destination, text.data(), copied);
	destination[copied] = '\0';
	return text.size();
}
