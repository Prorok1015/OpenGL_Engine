#pragma once
#include <snk/common/snk_api.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include <glm/glm.hpp>
#include <snk/model_codec/res_tag.h>

namespace rnd
{
	// The std140 block MaterialParams of set 2, slot 0 of the phong shaders, as their .shader.desc declares it
	// (#1461): a typed view of the bytes the material compiler packs for them. The bind group of the material points at a
	// buffer holding the bytes.
	struct material_params
	{
		glm::vec4 diffuse_color{ 1.0f };
		glm::vec4 emissive_color{ 0.0f };
		float shininess = 32.0f;
		float alpha_cutoff = 1.0f;
		float pad0[2]{};	// the block is rounded up to a vec4
	};

	static_assert(offsetof(material_params, diffuse_color) == 0);
	static_assert(offsetof(material_params, emissive_color) == 16);
	static_assert(offsetof(material_params, shininess) == 32);
	static_assert(offsetof(material_params, alpha_cutoff) == 36);
	static_assert(sizeof(material_params) == 48);
	static_assert(alignof(material_params) <= 16);

	enum class param_type : std::uint8_t { f32, vec2, vec3, vec4 };

	// std140 base alignment and size in bytes. A vec3 aligns like a vec4 but is 12 bytes long, so a float can follow it.
	constexpr std::uint32_t param_alignment(param_type type) noexcept
	{
		constexpr std::uint32_t alignments[] = { 4, 8, 16, 16 };
		return alignments[static_cast<std::size_t>(type)];
	}

	constexpr std::uint32_t param_size(param_type type) noexcept
	{
		constexpr std::uint32_t sizes[] = { 4, 8, 12, 16 };
		return sizes[static_cast<std::size_t>(type)];
	}

	// One member of the block, listed by hand: there is no reflection of the GLSL source yet (#123).
	struct param_decl
	{
		std::string_view name;
		param_type type = param_type::f32;
		std::uint32_t offset = 0;
	};

	// True when the members sit where std140 puts them: each at a multiple of its alignment, inside the block,
	// none on another, and the block a multiple of 16 bytes.
	constexpr bool is_std140_schema(std::span<const param_decl> schema, std::size_t block_size) noexcept
	{
		if (block_size == 0 || block_size % 16 != 0) {
			return false;
		}
		for (std::size_t i = 0; i < schema.size(); ++i) {
			const param_decl& a = schema[i];
			if (a.offset % param_alignment(a.type) != 0 || a.offset + param_size(a.type) > block_size) {
				return false;
			}
			for (std::size_t j = i + 1; j < schema.size(); ++j) {
				const param_decl& b = schema[j];
				const bool apart = a.offset + param_size(a.type) <= b.offset || b.offset + param_size(b.type) <= a.offset;
				if (!apart || a.name == b.name) {
					return false;
				}
			}
		}
		return true;
	}

	// The params of the phong shaders (scene, z_prepass, mix_opaque_trans_scene): the "parameters" of their .shader.desc.
	// Also how a shader that declares none is packed, while its block is still written by hand (#1507).
	inline constexpr param_decl phong_params[] = {
		{ "albedo", param_type::vec4, offsetof(material_params, diffuse_color) },
		{ "emissive", param_type::vec4, offsetof(material_params, emissive_color) },
		{ "shininess", param_type::f32, offsetof(material_params, shininess) },
		{ "alpha_cutoff", param_type::f32, offsetof(material_params, alpha_cutoff) },
	};

	static_assert(is_std140_schema(phong_params, sizeof(material_params)));

	using param_value = std::variant<float, glm::vec2, glm::vec3, glm::vec4>;

	struct named_param
	{
		std::string_view name;
		param_value value;
	};

	struct packed_params
	{
		std::vector<std::byte> bytes;
		std::string error;	// empty when every member of the schema got a value of its type

		bool ok() const noexcept { return error.empty(); }
	};

	// Writes `values` into a zeroed block of `block_size` bytes at the offsets the schema gives. A schema member
	// without a value, a value of another type or a value no member asks for is an error: the block would not
	// hold what the shader reads.
	SNK_API packed_params pack_params(std::span<const param_decl> schema, std::size_t block_size, std::span<const named_param> values);

	// One member of the MaterialParams block a .shader.desc declares (#1461), owning its name.
	struct material_block_member
	{
		std::string name;
		param_type type = param_type::f32;
		std::uint32_t offset = 0;
		// Declared as a "color". No part of material_layout_key or of the comparison: the GLSL is the same without it.
		bool color = false;

		bool operator==(const material_block_member& other) const noexcept
		{
			return name == other.name && type == other.type && offset == other.offset;
		}
	};

	// The MaterialParams block of a program: what the preprocessor writes for #include "snk_material_params.glsl" and what
	// the material compiler packs. Empty: the program's shader declares no parameters.
	struct material_block
	{
		std::vector<material_block_member> members;
		std::uint32_t size = 0;
		// material_layout_key of the members: two blocks of one key lay an object's own values out alike.
		std::uint64_t layout = 0;
		// The .shader.desc that declared it, for its warnings; not part of the block: two descs that declare the same
		// parameters over the same stages share one program, whose warnings name the first.
		res::tag declared_in;

		bool empty() const noexcept { return members.empty(); }
		bool operator==(const material_block& other) const noexcept { return members == other.members && size == other.size; }
	};

	// The include the preprocessor fills from the declaration instead of reading a file: the name is the engine's, in any
	// folder (#1461).
	inline constexpr std::string_view material_params_include = "snk_material_params.glsl";

	// The members in the order given, at the offsets std140 puts them; the size rounded up to 16. The offsets of `members`
	// are ignored.
	SNK_API material_block layout_material_block(std::vector<material_block_member> members);

	// The members' names, types and offsets as 64-bit FNV-1a: a fixed rule and no std::hash, since a module and the engine
	// compare the results.
	SNK_API std::uint64_t material_layout_key(std::span<const material_block_member> members) noexcept;

	// How much of the block one object may set for itself (#1676): the first vec4s of it, at the same offsets, in
	// object_data::params. A member past them is the material's alone.
	inline constexpr std::uint32_t object_param_vectors = 7;
	inline constexpr std::uint32_t object_param_bytes = object_param_vectors * 16;

	// Where an object's own value of a member lies in object_data::params, and its bit of object_data::param_mask.
	struct object_param_place
	{
		std::uint32_t offset = 0;
		std::uint32_t size = 0;
		std::uint32_t bit = 0;
	};

	// nullopt: the block has no such member, or it lies past object_param_bytes.
	SNK_API std::optional<object_param_place> object_param_place_of(const material_block& block, std::string_view name) noexcept;

	// Decodes the colours of a block's bytes, or of an object's own values of it that `mask` names, for a linear view
	// (rnd_color_space.h).
	SNK_API void decode_block_colors(const material_block& block, std::span<std::byte> bytes);
	SNK_API void decode_object_colors(const material_block& block, std::uint32_t mask, std::span<glm::vec4, object_param_vectors> values);

	// The phong block (phong_params): what #include "snk_material_params.glsl" gives a program that declares no parameters,
	// and how the material compiler packs it, until #1507.
	SNK_API material_block phong_material_block();
	// The same, one for all who hold it.
	SNK_API const std::shared_ptr<const material_block>& shared_phong_block();

	// An object's own values (`mask`, `values` as object_params) of the block `from`, laid out for the block `to`: by name,
	// those `to` has with the same type. Returns the mask of `out`.
	SNK_API std::uint32_t move_object_params(const material_block& from, std::uint32_t mask,
		std::span<const glm::vec4, object_param_vectors> values, const material_block& to, std::span<glm::vec4, object_param_vectors> out);

	// The block as GLSL: a `#define SNK_PARAM_<name> 1` line per member, so a shared library can stand in for a member the
	// block lacks (#ifndef), then `SNK_UBO(2, 0) uniform MaterialParams { vec4 albedo; ... };` on one line, then material_readers_glsl. The include is
	// numbered as a file of its own, so the lines after it keep their numbers. Empty for an empty block: GLSL has no empty
	// uniform block.
	SNK_API std::string material_block_glsl(const material_block& block);

	// What a shader reads the members with: own_param_<name>(), whether the object sets it, and param_<name>(), the object's
	// value, else the material's; for a member an object cannot set, the material's. Macros, so ObjectData (snk_common.glsl)
	// may come after the include: it has to be there where they are used. The material's value goes through a function
	// (snk_material_<name>): a local variable named as the member would take its place in a macro. Part of material_block_glsl.
	SNK_API std::string material_readers_glsl(const material_block& block);

	inline constexpr std::string_view param_reader_prefix = "param_";
	inline constexpr std::string_view own_param_reader_prefix = "own_param_";

	// The macro material_block_glsl defines for a member: SNK_PARAM_<name>.
	inline constexpr std::string_view material_param_macro_prefix = "SNK_PARAM_";

	// The schema pack_params takes for `block`; the names point into it.
	SNK_API std::vector<param_decl> param_decls_of(const material_block& block);

	// "float", "vec2", "vec3", "vec4".
	SNK_API std::string_view param_type_name(param_type type) noexcept;
}
