#pragma once
#include <snk/model_codec/res_asset_id.h>
#include <boost/json/fwd.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desc { class desc_system; }

// The direct references of a desc file (EPIC-57 section 6.3, #774): what the editor's asset database keeps for "Used by"
// and asset.usages, and what the game cook walks (EPIC-71).
namespace arf
{
	enum class reference_place : std::uint8_t
	{
		// Any value: what it is, the schema of its owner says (classify_reference).
		value,
		// The "__parent" of a desc, an instance of a prefab included.
		parent,
		// A component of a prefab node given as a tag: "components": {"sky": "res://sky.desc"}.
		component,
	};

	// A reference as the file holds it, before a schema says what it is: every res:// or engine:// string and every
	// {guid, path} object with a guid or such a path. Other schemes (memory://, https://) can name no file of the project. Read without the desc system, on the database's worker thread; the schema is asked when the
	// references are looked at, so the database does not depend on the game module that is loaded.
	struct raw_reference
	{
		std::string json_pointer;
		// As written; empty for a {guid} without a path.
		std::string path;
		std::optional<res::asset_id> guid;
		// The "__type" of the nearest typed object around the value and where that object is; empty: none.
		std::string owner_type;
		std::string owner_pointer;
		reference_place place = reference_place::value;

		bool operator==(const raw_reference&) const = default;
	};

	std::vector<raw_reference> collect_raw_references(const boost::json::value& document);

	// Every other string that is not empty, and every {guid, path} whose path names neither scheme: where the schema takes a
	// reference (takes_reference), it is one that can name no file of a game.
	std::vector<raw_reference> collect_other_strings(const boost::json::value& document);

	enum class usage_kind : std::uint8_t
	{
		// A res_tag or desc_ref field of the schema.
		field,
		parent,
		component,
		// Not a field of a schema (a custom field such as the samplers of a material, the record of a prefab instance, a
		// type without a schema): a string naming one of the engine's protocols, or a {guid, path}.
		loose,
		// The project manifest (start_scene, input_actions).
		manifest,
	};

	std::string_view usage_kind_name(usage_kind kind);

	// The engine's own protocols: a string naming one is meant as a reference even where no schema says so.
	bool is_engine_protocol(std::string_view protocol);

	// What `reference` is by the schema of its owner (null `descs`: no schema is known). Nullopt: no reference, a string
	// of another scheme (https://) where no schema field is.
	std::optional<usage_kind> classify_reference(const raw_reference& reference, const desc::desc_system* descs);

	// Whether a "__parent", a component given as a tag or a field of the schema takes a reference there. Not a string inside
	// the person's own JSON (field_schema::free_json), which may be any text.
	bool takes_reference(const raw_reference& reference, const desc::desc_system& descs);

	// The desc type the schema field that holds `reference` takes (its ref_type); empty when it is no such field or takes
	// any file.
	std::string expected_type(const raw_reference& reference, const desc::desc_system& descs);
}
