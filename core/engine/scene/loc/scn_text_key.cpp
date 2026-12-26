#include <snk/scene/scn_text_key.h>

#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/common/text_escape.h>
#include <snk/ecs/ecs_system.h>
#include <snk/scene/scn_localization.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <limits>
#include <memory_resource>

namespace
{
	constexpr std::size_t k_logged_name_bytes = 120;

	class localize_text_system final : public ecs::system_interface
	{
	public:
		explicit localize_text_system(const loc::localization& localization) : m_localization(localization) {}

		void update(entt::registry& reg)
		{
			drop_texts_without_a_key(reg);
			// While the first tables load a text with a key shows nothing rather than its placeholder for a moment.
			if (m_localization.first_language_pending()) {
				for (const entt::entity entity : reg.view<const scn::text_key>()) {
					if (!reg.all_of<scn::localized_text>(entity)) reg.emplace<scn::localized_text>(entity);
				}
				return;
			}
			if (m_localization.language().empty()) return;

			const std::uint64_t generation = m_localization.generation();
			for (const auto [entity, source] : reg.view<const scn::text_key>().each()) {
				const auto* shown = reg.try_get<scn::localized_text>(entity);
				if (shown && shown->generation == generation && shown->source == source) continue;
				if (!shown) reg.emplace<scn::localized_text>(entity);
				reg.patch<scn::localized_text>(entity, [&](scn::localized_text& written) {
					m_localization.format(written.text, source.key, source.args.values);
					written.source = source;
					written.generation = generation;
				});
			}
		}

	private:
		// A key that was removed, or a project that has no language any more: the text_component shows its own text.
		void drop_texts_without_a_key(entt::registry& reg) const
		{
			const bool no_language = m_localization.language().empty() && !m_localization.first_language_pending();
			std::pmr::vector<entt::entity> stale(ds::frame_allocator());
			const auto shown = reg.view<scn::localized_text>();
			for (const entt::entity entity : shown) {
				if (no_language || !reg.all_of<scn::text_key>(entity)) {
					if (stale.empty()) stale.reserve(shown.size());
					stale.push_back(entity);
				}
			}
			for (const entt::entity entity : stale) reg.remove<scn::localized_text>(entity);
		}

		const loc::localization& m_localization;
	};

	std::optional<loc::argument> argument_of(std::string_view name, const json::value& value)
	{
		loc::argument argument{ std::string{ name }, std::int64_t{ 0 } };
		if (const json::string* text = value.if_string()) {
			argument.value = std::string(*text);
		} else if (const std::int64_t* whole = value.if_int64()) {
			argument.value = *whole;
		} else if (const double* real = value.if_double()) {
			argument.value = *real;
		} else if (const std::uint64_t* large = value.if_uint64(); large && *large <= std::numeric_limits<std::int64_t>::max()) {
			argument.value = static_cast<std::int64_t>(*large);
		} else {
			return std::nullopt;
		}
		return argument;
	}
}

json::value desc::json_codec<loc::text_arguments>::to_json(const loc::text_arguments& arguments)
{
	json::object out;
	for (const loc::argument& argument : arguments.values) {
		std::visit([&](const auto& value) { out[argument.name] = json::value(value); }, argument.value);
	}
	for (const auto& [name, value] : arguments.unreadable) out[name] = value;
	return out;
}

bool desc::json_codec<loc::text_arguments>::from_json(loc::text_arguments& arguments, const json::value& in)
{
	arguments = {};
	const json::object* object = in.if_object();
	if (!object) {
		egLOG_WARN("loc", "text_key_desc: /args: expected an object, the text has no arguments");
		return false;
	}
	for (const auto& member : *object) {
		const std::string_view name = member.key();
		if (std::optional<loc::argument> argument = argument_of(name, member.value())) {
			arguments.values.push_back(std::move(*argument));
		} else {
			egLOG_WARN("loc", "text_key_desc: /args/{}: a string or a number expected",
				text_escape::escaped_text(name, k_logged_name_bytes));
			arguments.unreadable.emplace(name, json::value(member.value(), json::storage_ptr{}));
		}
	}
	std::ranges::sort(arguments.values, {}, &loc::argument::name);
	return true;
}

void scn::assemble_text_key(entt::registry& reg, entt::entity e, const text_key_desc& desc, std::string_view)
{
	reg.emplace_or_replace<text_key>(e, text_key{ desc.key, desc.args });
}

void scn::init_localize_text_system(ecs::system_factory& factory, const loc::localization& localization)
{
	factory.register_system<&localize_text_system::update>(std::string{ k_localize_text_system },
		{ .phase = ecs::phase::post_update, .before = { "scn::ui_grid", "scn::ui_layout" }, .run_in_edit = true },
		std::make_shared<localize_text_system>(localization));
}
