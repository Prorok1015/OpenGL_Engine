#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/driver/rnd_render_mode.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <array>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/describe.hpp>
#include <snk/common/common.h>
#include <snk/common/snk_api.h>

// The description of a material, as the renderer takes it. It lives in render because render consumes it (the material
// compiler, the instance cache) and scene already depends on render: a description kept in scene made render include
// scene headers it does not link (#236). Scene authors and edits it, through the aliases of scn_material_desc.h.
namespace rnd
{
	enum class pass_queue { NONE, OPAQUE, TRANSPARENT, MIX };

	BOOST_DESCRIBE_ENUM(pass_queue, NONE, OPAQUE, TRANSPARENT, MIX)

	// The sampler slots of a material. A type of its own, so that the codec below is the material's and a plain
	// std::vector<res::tag> stays a schema array of res_tag in every other desc (#1472).
	struct material_texture_list : std::vector<res::tag>
	{
		using std::vector<res::tag>::vector;
		using std::vector<res::tag>::operator=;
		material_texture_list() = default;
		material_texture_list(std::vector<res::tag> tags) : std::vector<res::tag>(std::move(tags)) {}
	};

	class material_desc;
}

// The schema of the material: keys and hints of the fields, the defaults come from the members of the class. Declared before
// the class so that the serializer generated for schema_desc sees the attributes. The order of the members is the order of
// the keys in the file.
namespace desc
{
	// The sampler slots are positional (diffuse, specular, normal), and a hole in the middle is a null written by the model
	// importer ("samplers": [null, "res://spec.png"]). The array of the schema would refuse a null element and write an
	// empty tag as "", so the list is a custom field: an empty tag is a null in both directions, any element that is not a
	// string reads as an empty tag.
	template<>
	struct json_codec<rnd::material_texture_list> {
		static json::value to_json(const rnd::material_texture_list& tags)
		{
			json::array array;
			array.reserve(tags.size());
			for (const auto& tag : tags)
				array.push_back(tag.is_valid() ? json::value(json::string(tag.view())) : json::value());
			return json::value(std::move(array));
		}

		static bool from_json(rnd::material_texture_list& tags, const json::value& in)
		{
			return from_json(tags, in, read_context{});
		}

		// An element the desc may not refer to (res::reference_problem, #697) reads as an empty tag: the slot stays positional.
		static bool from_json(rnd::material_texture_list& tags, const json::value& in, const read_context& ctx)
		{
			if (!in.is_array())
				return false;
			const std::string_view owner_protocol = ctx.owner ? ctx.owner->get_tag().protocol() : std::string_view{};
			std::vector<res::tag> parsed;
			parsed.reserve(in.as_array().size());
			for (const auto& item : in.as_array()) {
				res::tag element = desc::reference_tag(item, ctx).value_or(res::tag{});
				if (std::string why = res::reference_problem(element, owner_protocol); !why.empty()) {
					res::report_load_warning(res::diagnostic_kind::reference,
						std::format("{}/{}", ctx.field_pointer, parsed.size()), std::move(why));
					element = res::tag{};
				}
				parsed.push_back(std::move(element));
			}
			tags = std::move(parsed);
			return true;
		}
	};

	template<>
	inline constexpr auto field_attrs<rnd::material_desc> = attrs(
		f("defines").tooltip("Shader preprocessor defines"),
		f("samplers_textures").key("/samplers").kind(field_kind::custom).tooltip("Texture tags by sampler slot; an empty slot is null"),
		// A reference only: an inline shader_desc is refused by material_desc::deserialize (#1200).
		f("shader").kind(field_kind::desc_ref).ref("shader_desc").write_if_valid().reference_only().tooltip("Shader program: a .shader.desc tag"),
		f("queue").write_null_if_empty().tooltip("Draw queue: opaque, transparent, or mix for both; null draws in none"),
		f("albedo").key("/uniforms/albedo").color(),
		f("emissive").key("/uniforms/emissive").color(),
		// Written only when it is not the default. It used to be read but never written, so a changed value was lost on save (#321).
		f("shininess").key("/uniforms/shininess").range(0, 1000, 1).write_if_not_default(),
		// 1 keeps the old rule (discard below full alpha), so files written before #1439 draw as they did.
		f("alpha_cutoff").key("/uniforms/alpha_cutoff").range(0, 1, 0.01).write_if_not_default()
			.tooltip("Fragments with alpha below this are discarded; 0 turns the alpha test off"),
		f("render_mode"));

	// Lower-case words in the desc; an unknown word reads as no queue, like null.
	template<>
	struct enum_names<rnd::pass_queue> {
		static constexpr std::string_view name = "pass_queue";
		static constexpr std::array<std::pair<rnd::pass_queue, std::string_view>, 3> overrides{ {
			{ rnd::pass_queue::OPAQUE, "opaque" },
			{ rnd::pass_queue::TRANSPARENT, "transparent" },
			{ rnd::pass_queue::MIX, "mix" },
		} };
		static constexpr rnd::pass_queue fallback = rnd::pass_queue::NONE;
		static constexpr rnd::pass_queue null_value = rnd::pass_queue::NONE;
	};

	// The names of the topologies of the driver; an unknown word reads as TRIANGLE (material_desc::deserialize warns
	// about the ones that were removed from the driver in RHI R4).
	template<>
	struct enum_names<rnd::driver::RENDER_MODE> {
		static constexpr std::string_view name = "render_mode";
		static constexpr rnd::driver::RENDER_MODE fallback = rnd::driver::RENDER_MODE::TRIANGLE;
	};
}

namespace rnd
{
	class SNK_API material_desc : public desc::schema_desc<material_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "material_desc";
		using base_type = desc::desc_base;

		virtual ~material_desc() = default;
		material_desc() = default;
		material_desc(const material_desc&) = default;
		material_desc(material_desc&&) = default;
		material_desc& operator=(const material_desc&) = default;
		material_desc& operator=(material_desc&&) = default;

		// Member-wise, so that the members the schema does not list (ambient, specular) are copied too.
		virtual void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		// Generic read of the schema, after the forms it cannot say (a legacy queue, an inline shader): see rnd_material_desc.cpp.
		virtual void deserialize(desc::desc_system& desc_system, const json::object&) override;

		std::vector<std::string> defines;
		material_texture_list samplers_textures;
		res::res_handle<shader_desc> shader;
		pass_queue queue = pass_queue::OPAQUE;
		ds::color albedo = ds::color(1.0f);
		ds::color emissive = ds::color(0.0f);
		float shininess = 32.0f; // 0.0 -> 1000
		float alpha_cutoff = 1.0f;
		rnd::driver::RENDER_MODE render_mode = rnd::driver::RENDER_MODE::TRIANGLE;

		// Not in the file: neither read nor written.
		ds::color specular = ds::color(1.0f);
		ds::color ambient = ds::color(1.0f);

		BOOST_DESCRIBE_CLASS(material_desc, (), (defines, samplers_textures, shader, queue, albedo, emissive, shininess, alpha_cutoff, render_mode), (), ())
	};
}
