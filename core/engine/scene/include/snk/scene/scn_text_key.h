#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/scn_strings.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// A text shown by a key of the string tables (EPIC-76 3.4, 3.6): on an entity with a text_component,
//   "text_key_desc": { "key": "cards.count", "args": { "count": 3 } }
// The system "scn::localize_text" writes the string into localized_text, which is drawn in place of text_component::text
// and is never saved; a world lists the system to have its keys shown.
namespace loc
{
	class localization;

	// The `args` of a text_key: an object of strings and numbers.
	struct text_arguments
	{
		// In the order of the names.
		std::vector<argument> values;
		// What is neither a string nor a number: written back as it was.
		std::map<std::string, json::value, std::less<>> unreadable;

		bool operator==(const text_arguments&) const = default;
	};
}

namespace scn
{
	class text_key_desc;
}

namespace desc
{
	template<>
	struct SNK_API json_codec<loc::text_arguments>
	{
		static json::value to_json(const loc::text_arguments& arguments);
		static bool from_json(loc::text_arguments& arguments, const json::value& in);
	};

	template<>
	inline constexpr auto field_attrs<scn::text_key_desc> = attrs(
		f("key").tooltip("The key of the string in the string tables"),
		f("args").kind(field_kind::custom).keyed().free_json().optional().tooltip("Name to a string or a number, for {name} in the string; count chooses the plural form"));
}

namespace ecs
{
	class system_factory;
}

namespace scn
{
	struct text_key
	{
		std::string key;
		loc::text_arguments args;

		bool operator==(const text_key&) const = default;
	};

	// Derived by "scn::localize_text": the string of a text_key and what it was made from.
	struct localized_text
	{
		std::string text;
		text_key source;
		std::uint64_t generation = 0;
	};

	inline constexpr std::string_view k_localize_text_system = "scn::localize_text";

	class SNK_API text_key_desc : public desc::schema_desc<text_key_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "text_key_desc";
		using base_type = desc::desc_base;
		text_key_desc() = default;
		~text_key_desc() = default;
		text_key_desc(const text_key_desc&) = default;
		text_key_desc(text_key_desc&&) = default;
		text_key_desc& operator=(const text_key_desc&) = default;
		text_key_desc& operator=(text_key_desc&&) = default;

		std::string key;
		loc::text_arguments args;

		BOOST_DESCRIBE_CLASS(text_key_desc, (), (key, args), (), ())
	};

	SNK_API void assemble_text_key(entt::registry& reg, entt::entity e, const text_key_desc& desc, std::string_view name);

	// Registers "scn::localize_text" (post_update, before "scn::ui_grid" and "scn::ui_layout", runs in Edit).
	// `localization` outlives every world that runs it.
	SNK_API void init_localize_text_system(ecs::system_factory& factory, const loc::localization& localization);
}
