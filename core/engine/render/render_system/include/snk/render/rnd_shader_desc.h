#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include <boost/describe.hpp>
#include <snk/common/common.h>
#include <snk/common/snk_api.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_scene_shader_desc.h>

// A shader program as a resource (.shader.desc, #1199): its stages, preprocessor defines and the parameters of its
// MaterialParams block (#1461); a material refers to one through material_desc::shader (#1200).
namespace rnd
{
	// The stages of one program; an empty tag: the stage is not named.
	struct shader_stage_sources
	{
		res::tag vertex;
		res::tag fragment;
		res::tag geometry;
	};
	BOOST_DESCRIBE_STRUCT(shader_stage_sources, (), (vertex, fragment, geometry))

	// One named pass mode in "passes" (EPIC-85 section 4, #1620), e.g. "depth_only" or "shadow".
	struct shader_pass_entry
	{
		std::vector<std::string> defines;

		bool operator==(const shader_pass_entry&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(shader_pass_entry, (), (defines))

	class shader_desc;

	// One entry of "parameters" (#1461): a member of the MaterialParams block the preprocessor writes for
	// #include "snk_material_params.glsl", in the order of the list.
	struct shader_parameter
	{
		// A GLSL identifier, unique in the shader; the material's value is /uniforms/<name>.
		std::string name;
		param_type type = param_type::f32;
		// A vec4 shown and written as "color".
		bool color = false;
		// One float per component of the type.
		std::vector<float> default_value;
		// Empty, or {min, max} or {min, max, step}.
		std::vector<float> range;
		// What the material window shows; empty: the name.
		std::string label;
		// The entry as the file has it when it is no member of the block: written back unchanged, so a save of the desc keeps
		// what the person wrote. Null for a usable entry, which is written from its fields.
		json::value written;
		// False for an entry that is no member of the block: no usable name, a name taken, an unknown type, a phong name of
		// another type, a bad default.
		bool usable = true;

		bool operator==(const shader_parameter&) const = default;
	};

	// The JSON of "parameters" both ways. A read keeps every entry and reports the problems at their pointer (`pointer`
	// is the field's): a name that is no identifier, a GLSL word, a name or macro the engine's shaders use, a second one, an
	// unknown type, a phong name of another type, a default of the wrong size or not finite, a bad range. An entry that is no
	// member is written back as it was read. Exported: what a shader may declare is the engine's to decide, also for a
	// module's read.
	SNK_API json::value shader_parameters_to_json(const std::vector<shader_parameter>& parameters);
	SNK_API bool shader_parameters_from_json(std::vector<shader_parameter>& parameters, const json::value& in, std::string_view pointer);

	// What a sampler of the shader reads (#1553): "2d", "cube" or "normal" in the file, which the editor takes to choose the
	// textures a slot offers. "normal" is a 2D normal map the shader reads with snkNormal of snk_common.glsl only: the cook may
	// pack it without its blue channel (#2103).
	enum class sampler_type : std::uint8_t
	{
		texture_2d,
		texture_cube,
		normal_map,
	};

	// The name of the type in a file: "2d", "cube" or "normal".
	SNK_API std::string_view sampler_type_name(sampler_type type);

	// One entry of "samplers" (#1461 PR 3): what a texture slot of the material is to this shader. The material's
	// textures stay a list by slot.
	struct shader_sampler
	{
		std::uint32_t slot = 0;
		// An identifier, unique in the shader.
		std::string name{};
		// What the material window shows; empty: the name.
		std::string label{};
		// The entry as the file has it when it is not usable, or has a "type", "color" or "define" that is not taken (the
		// sampler stays usable without it), written back unchanged (as for shader_parameter): a value of another version survives a save.
		json::value written{};
		// False for an entry with no slot of the material's (0 .. material_texture_count - 1), a slot or name taken, or a name
		// that is no identifier.
		bool usable = true;
		// "type" of the file, absent: texture_2d. Written only when it is not texture_2d, so a file without it is saved as it was.
		sampler_type type = sampler_type::texture_2d;
		// Whether the texture holds colours, which a linear view decodes, or data. Absent: colours in slots 0 and 1, data in the
		// others.
		std::optional<bool> color{};
		// The macro of the shader that reads the map (#2044): the editor turns it on in a material whose slot is filled and off
		// when it is emptied. Empty: map_define() has what it is then.
		std::string define{};

		bool operator==(const shader_sampler&) const = default;
	};

	// What the texture slots are to a shader that declares no "samplers": Diffuse, Specular and Normal.
	SNK_API const std::vector<shader_sampler>& phong_samplers();
	// The define a texture in `slot` of a material of `shader` (null: none read) goes with: what its sampler names, else that of
	// phong_samplers() for a 2D one, so a shader from before the key works as it did, unless another sampler names it. Empty: none.
	SNK_API std::string_view map_define(const shader_desc* shader, std::uint32_t slot);

	// The JSON of "samplers" both ways; a read keeps every entry and reports the problems at their pointer.
	SNK_API json::value shader_samplers_to_json(const std::vector<shader_sampler>& samplers);
	SNK_API bool shader_samplers_from_json(std::vector<shader_sampler>& samplers, const json::value& in, std::string_view pointer);

	// Whether a mesh drawn with the shader may be left out when its box is outside the view (#2047): `bounds` promises
	// that the vertex stage does not move a vertex out of the box of the geometry. `none`: always drawn.
	enum class shader_culling : std::uint8_t
	{
		none,
		bounds,
	};
	BOOST_DESCRIBE_ENUM(shader_culling, none, bounds)

	// The graphics backends a .shader.desc may name in "backends"; another name is kept with a load warning.
	inline constexpr std::string_view k_shader_backends[] = { "opengl", "vulkan", "d3d12", "metal" };
}

// Declared before the class so that the serializer generated for schema_desc sees the attributes.
namespace desc
{
	template<>
	struct enum_names<rnd::shader_culling>
	{
		static constexpr std::string_view name = "shader_culling";
	};

	template<>
	struct json_codec<std::vector<rnd::shader_parameter>> {
		static json::value to_json(const std::vector<rnd::shader_parameter>& parameters)
		{
			return rnd::shader_parameters_to_json(parameters);
		}

		static bool from_json(std::vector<rnd::shader_parameter>& parameters, const json::value& in)
		{
			return rnd::shader_parameters_from_json(parameters, in, {});
		}

		static bool from_json(std::vector<rnd::shader_parameter>& parameters, const json::value& in, const read_context& ctx)
		{
			return rnd::shader_parameters_from_json(parameters, in, ctx.field_pointer);
		}
	};

	template<>
	struct json_codec<std::vector<rnd::shader_sampler>> {
		static json::value to_json(const std::vector<rnd::shader_sampler>& samplers)
		{
			return rnd::shader_samplers_to_json(samplers);
		}

		static bool from_json(std::vector<rnd::shader_sampler>& samplers, const json::value& in)
		{
			return rnd::shader_samplers_from_json(samplers, in, {});
		}

		static bool from_json(std::vector<rnd::shader_sampler>& samplers, const json::value& in, const read_context& ctx)
		{
			return rnd::shader_samplers_from_json(samplers, in, ctx.field_pointer);
		}
	};

	template<>
	inline constexpr auto field_attrs<rnd::shader_stage_sources> = attrs(
		f("vertex").write_if_valid().tooltip("Vertex stage of this backend; empty: the shared one"),
		f("fragment").write_if_valid().tooltip("Fragment stage of this backend; empty: the shared one"),
		f("geometry").write_if_valid().tooltip("Geometry stage of this backend; empty: the shared one"));

	template<>
	inline constexpr auto field_attrs<rnd::shader_pass_entry> = attrs(
		f("defines").tooltip("Preprocessor defines added when a draw pass activates this shader pass mode"));

	template<>
	inline constexpr auto field_attrs<rnd::shader_desc> = attrs(
		f("vertex").write_null_if_empty().tooltip("Vertex stage"),
		f("fragment").write_null_if_empty().tooltip("Fragment stage"),
		f("geometry").write_if_valid().tooltip("Geometry stage; empty: none"),
		f("defines").tooltip("Preprocessor defines, one per entry: NAME or NAME VALUE"),
		// Not if_valid: an empty map is the JSON {}, which if_valid writes; if_not_default leaves it out.
		f("backends").ref("shader_stage_sources").write_if_not_default()
			.tooltip("Stage sources per graphics backend (opengl, vulkan, d3d12, metal) over the shared ones; the runtime does not select a backend yet (#1029)"),
		f("transparent").write_if_not_default()
			.tooltip("The program has a transparent path: without OPAQUE it writes the outputs of the transparent pass (#1440)"),
		// Written only when the list has entries: a file without it keeps its bytes.
		f("parameters").kind(field_kind::custom).write_if_valid()
			.tooltip("The MaterialParams block: name, type (float, vec2, vec3, vec4, color), default, range, label"),
		f("name").write_if_valid().tooltip("What the editor calls the shader; empty: its file name"),
		f("samplers").kind(field_kind::custom).write_if_valid()
			.tooltip("What the material's texture slots are to this shader: slot, name, label, type, color, define"),
		f("passes").ref("shader_pass_entry").write_if_not_default()
			.tooltip("Named pass modes (depth_only, shadow, ...) and their preprocessor defines (#1620)"),
		f("culling").write_if_not_default()
			.tooltip("bounds: a mesh outside the view is not drawn; only for a vertex stage that does not move vertices"));
}

namespace rnd
{
	class SNK_API shader_desc : public desc::schema_desc<shader_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "shader_desc";
		using base_type = desc::desc_base;

		// The program and defines the material compiler builds from the same stages (without its skinning define).
		// `extra_defines` are the material's: the defines are the union of both, sorted, without duplicates. Sorting changes
		// the order of the `#define` lines against the files, and that is intended: the same set always gives the same
		// constant_data, so operator== (order-sensitive) agrees with variant_hash (order-independent). Two entries for the
		// same NAME with different text: the extra (material) one is kept, with a warning.
		shader_config config(const std::vector<std::string>& extra_defines = {}) const;

		// The schema read, then the stages are checked (a missing vertex or fragment, an extension that is not the stage's):
		// load warnings, the values are kept as written.
		virtual void deserialize(desc::desc_system& desc_system, const json::object& data) override;

		// The shared stages with the stages `backend` overrides on top; an unknown or absent backend: the shared stages.
		// Not used by the runtime yet (#1029).
		shader_stage_sources stages_for(std::string_view backend) const;

		// The MaterialParams block of the usable `parameters`, at their std140 offsets; empty when the shader declares none.
		material_block material() const;

		// `name`, else the file name without ".shader.desc".
		std::string display_name() const;
		// The usable entry of `samplers` for `slot`; null when the shader declares none for it.
		const shader_sampler* sampler(std::uint32_t slot) const;
		// The declared pass mode `mode` in `passes`; null when the shader does not declare it (#1620).
		const shader_pass_entry* pass(std::string_view mode) const;

		res::tag vertex;
		res::tag fragment;
		res::tag geometry;
		// Each entry is written as `#define <entry>`: "NAME" or "NAME VALUE" (not "NAME=VALUE", which defines NAME as "=VALUE").
		std::vector<std::string> defines;
		// Backend name -> the stages it replaces (#1203). Last: appended after the fields of #1199.
		std::map<std::string, shader_stage_sources, std::less<>> backends;
		// A material of the transparent or mix queue needs it: the transparent pass blends two outputs a program without
		// it does not write (#1440).
		bool transparent = false;
		// The members of the MaterialParams block (#1461). Last: appended after the fields of #1440.
		std::vector<shader_parameter> parameters;
		// For the editor only (#1461 PR 3). Last: appended after the fields of #1461 PR 1.
		std::string name;
		std::vector<shader_sampler> samplers;
		// Named pass modes (depth_only, shadow, ...) -> defines (#1620). Last: appended after the fields of #1461 PR 3.
		std::map<std::string, shader_pass_entry, std::less<>> passes;
		shader_culling culling = shader_culling::none;

		BOOST_DESCRIBE_CLASS(shader_desc, (), (vertex, fragment, geometry, defines, backends, transparent, parameters, name, samplers, passes, culling), (), ())
	};
}
