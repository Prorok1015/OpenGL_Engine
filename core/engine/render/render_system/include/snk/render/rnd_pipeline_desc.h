#pragma once
#include <snk/common/common.h>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/driver/rnd_texture_interface.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/resource/resources/res_resource_handle.hpp>

#include <boost/describe.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Render pipeline asset (*.pipeline.desc, EPIC-85 section 3.2, 4 and 5, #1620): declares temporary view targets and
// an ordered list of pass links (each referencing a *.pass.desc via "__parent" with overrides, or inline).
namespace rnd
{
	enum class pipeline_target_format : std::uint8_t
	{
		R8,
		RGB8,
		RGBA8,
		RGBA12,
		RGBA16,
		RGBA16F,
		RGBA32F,
		R32I,
		R32F,
		D32F_S8,
		D24_S8,
		D32,
		D24,
		D16,
		D32F,
	};
	BOOST_DESCRIBE_ENUM(pipeline_target_format, R8, RGB8, RGBA8, RGBA12, RGBA16, RGBA16F, RGBA32F, R32I, R32F,
		D32F_S8, D24_S8, D32, D24, D16, D32F)

	constexpr driver::texture_header::TYPE to_driver_format(pipeline_target_format fmt) noexcept
	{
		switch (fmt) {
		case pipeline_target_format::R8: return driver::texture_header::TYPE::R8;
		case pipeline_target_format::RGB8: return driver::texture_header::TYPE::RGB8;
		case pipeline_target_format::RGBA8: return driver::texture_header::TYPE::RGBA8;
		case pipeline_target_format::RGBA12: return driver::texture_header::TYPE::RGBA12;
		case pipeline_target_format::RGBA16: return driver::texture_header::TYPE::RGBA16;
		case pipeline_target_format::RGBA16F: return driver::texture_header::TYPE::RGBA16F;
		case pipeline_target_format::RGBA32F: return driver::texture_header::TYPE::RGBA32F;
		case pipeline_target_format::R32I: return driver::texture_header::TYPE::R32I;
		case pipeline_target_format::R32F: return driver::texture_header::TYPE::R32F;
		case pipeline_target_format::D32F_S8: return driver::texture_header::TYPE::D32F_S8;
		case pipeline_target_format::D24_S8: return driver::texture_header::TYPE::D24_S8;
		case pipeline_target_format::D32: return driver::texture_header::TYPE::D32;
		case pipeline_target_format::D24: return driver::texture_header::TYPE::D24;
		case pipeline_target_format::D16: return driver::texture_header::TYPE::D16;
		case pipeline_target_format::D32F: return driver::texture_header::TYPE::D32F;
		}
		return driver::texture_header::TYPE::RGBA8;
	}

	constexpr bool is_depth_target_format(pipeline_target_format fmt) noexcept
	{
		switch (fmt) {
		case pipeline_target_format::D32F_S8:
		case pipeline_target_format::D24_S8:
		case pipeline_target_format::D32:
		case pipeline_target_format::D24:
		case pipeline_target_format::D16:
		case pipeline_target_format::D32F:
			return true;
		default:
			return false;
		}
	}

	constexpr bool is_color_target_format(pipeline_target_format fmt) noexcept
	{
		return !is_depth_target_format(fmt);
	}

	enum class pipeline_target_size_mode : std::uint8_t
	{
		view,
	};
	BOOST_DESCRIBE_ENUM(pipeline_target_size_mode, view)

	enum class pipeline_camera_target_slot : std::uint8_t
	{
		depth_target,
		tp_accum_target,
		tp_reveal_target,
	};
	BOOST_DESCRIBE_ENUM(pipeline_camera_target_slot, depth_target, tp_accum_target, tp_reveal_target)

	enum class pipeline_sampler_filter : std::uint8_t
	{
		nearest,
		linear,
	};
	BOOST_DESCRIBE_ENUM(pipeline_sampler_filter, nearest, linear)

	enum class pipeline_sampler_wrap : std::uint8_t
	{
		clamp_to_edge,
		clamp_to_border,
		repeat,
	};
	BOOST_DESCRIBE_ENUM(pipeline_sampler_wrap, clamp_to_edge, clamp_to_border, repeat)

	constexpr driver::texture_header::FILTERING to_driver_filtering(pipeline_sampler_filter f) noexcept
	{
		return f == pipeline_sampler_filter::linear
			? driver::texture_header::FILTERING::LINEAR
			: driver::texture_header::FILTERING::NEAREST;
	}

	constexpr driver::texture_header::WRAPPING to_driver_wrapping(pipeline_sampler_wrap w) noexcept
	{
		switch (w) {
		case pipeline_sampler_wrap::clamp_to_edge: return driver::texture_header::WRAPPING::CLAMP_TO_EDGE;
		case pipeline_sampler_wrap::clamp_to_border: return driver::texture_header::WRAPPING::CLAMP_TO_BORDER;
		case pipeline_sampler_wrap::repeat: return driver::texture_header::WRAPPING::REPEAT;
		}
		return driver::texture_header::WRAPPING::CLAMP_TO_EDGE;
	}

	struct pipeline_sampler_desc
	{
		pipeline_sampler_filter filter = pipeline_sampler_filter::nearest;
		pipeline_sampler_wrap wrap = pipeline_sampler_wrap::clamp_to_edge;

		constexpr render_targets::sampling to_sampling() const noexcept
		{
			const auto flt = to_driver_filtering(filter);
			return { .min = flt, .mag = flt, .wrap = to_driver_wrapping(wrap) };
		}

		bool operator==(const pipeline_sampler_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pipeline_sampler_desc, (), (filter, wrap))

	struct pipeline_target_desc
	{
		pipeline_target_format format = pipeline_target_format::RGBA8;
		pipeline_target_size_mode size = pipeline_target_size_mode::view;
		std::optional<pipeline_camera_target_slot> camera;
		std::optional<pipeline_sampler_desc> sampler;

		bool operator==(const pipeline_target_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pipeline_target_desc, (), (format, size, camera, sampler))

	struct pass_view_condition_desc
	{
		std::optional<bool> target_is_texture;

		bool operator==(const pass_view_condition_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_view_condition_desc, (), (target_is_texture))

	struct pass_when_desc
	{
		std::optional<pass_view_condition_desc> view;

		bool operator==(const pass_when_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_when_desc, (), (view))

	// One element of pipeline_desc::passes: a pass_desc node with a unique `name`, optional `__parent` tag,
	// `enabled` toggle, `when` condition and raw `overrides` (merged onto the parent pass_desc).
	struct pipeline_pass_link
	{
		std::string name;
		res::tag parent;
		// Preserves an invalid or empty "__parent" text so validation can report its exact pointer.
		std::string raw_parent;
		bool has_parent_key = false;
		bool enabled = true;
		std::optional<pass_when_desc> when;
		json::object overrides;

		bool operator==(const pipeline_pass_link& other) const
		{
			return name == other.name
				&& parent == other.parent
				&& has_parent_key == other.has_parent_key
				&& enabled == other.enabled
				&& when == other.when
				&& overrides == other.overrides;
		}
	};

	// The pass link after merging its `__parent` chain and applying `overrides`.
	struct resolved_pipeline_pass
	{
		std::string name;
		bool enabled = true;
		std::optional<pass_when_desc> when;
		pass_desc pass;

		bool operator==(const resolved_pipeline_pass& other) const
		{
			return name == other.name
				&& enabled == other.enabled
				&& when == other.when
				&& pass.same_data(other.pass);
		}
	};

	// Structured problem reported when loading or validating a pipeline_desc (EPIC-85 section 5, #1620).
	struct pipeline_problem
	{
		static constexpr std::string_view source_name = "render";

		std::string source{ source_name };
		res::tag scope;
		std::string code;
		std::string json_pointer;
		std::string message;

		bool operator==(const pipeline_problem&) const = default;
	};

	SNK_API json::value pipeline_passes_to_json(const std::vector<pipeline_pass_link>& passes);
	SNK_API bool pipeline_passes_from_json(std::vector<pipeline_pass_link>& passes, const json::value& in,
		std::string_view pointer, std::vector<pipeline_problem>* problems = nullptr);

	class pipeline_desc;
}

namespace desc
{
	template<>
	struct enum_names<rnd::pipeline_target_format>
	{
		static constexpr std::string_view name = "pipeline_target_format";
	};

	template<>
	struct enum_names<rnd::pipeline_target_size_mode>
	{
		static constexpr std::string_view name = "pipeline_target_size_mode";
	};

	template<>
	struct enum_names<rnd::pipeline_camera_target_slot>
	{
		static constexpr std::string_view name = "pipeline_camera_target_slot";
	};

	template<>
	struct enum_names<rnd::pipeline_sampler_filter>
	{
		static constexpr std::string_view name = "pipeline_sampler_filter";
	};

	template<>
	struct enum_names<rnd::pipeline_sampler_wrap>
	{
		static constexpr std::string_view name = "pipeline_sampler_wrap";
	};

	template<>
	struct json_codec<std::vector<rnd::pipeline_pass_link>>
	{
		static json::value to_json(const std::vector<rnd::pipeline_pass_link>& passes)
		{
			return rnd::pipeline_passes_to_json(passes);
		}

		static bool from_json(std::vector<rnd::pipeline_pass_link>& passes, const json::value& in)
		{
			return rnd::pipeline_passes_from_json(passes, in, {}, nullptr);
		}

		static bool from_json(std::vector<rnd::pipeline_pass_link>& passes, const json::value& in, const read_context& ctx)
		{
			return rnd::pipeline_passes_from_json(passes, in, ctx.field_pointer, nullptr);
		}
	};

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_sampler_desc> = attrs(
		f("filter").tooltip("Texture filter when sampled: nearest or linear"),
		f("wrap").tooltip("Texture address wrap mode: clamp_to_edge, clamp_to_border or repeat"));

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_target_desc> = attrs(
		f("format").tooltip("Render target pixel format"),
		f("size").tooltip("Target extent policy: 'view' in Step 1"),
		f("camera").tooltip("Optional camera_component target override slot (Step 1 compatibility)"),
		f("sampler").ref("pipeline_sampler_desc").tooltip("Sampling parameters when read as a pass input"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_view_condition_desc> = attrs(
		f("target_is_texture").tooltip("Run only when the camera renders to a texture (true) or backbuffer (false)"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_when_desc> = attrs(
		f("view").ref("pass_view_condition_desc").tooltip("Per-view flags required for this pass to execute"));

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_desc> = attrs(
		f("targets").ref("pipeline_target_desc").write_if_not_default()
			.tooltip("Temporary per-view render targets declared by this pipeline"),
		f("passes").kind(field_kind::custom)
			.tooltip("Ordered pass links (__type: pass_desc, name, __parent, enabled, when, and overrides)"));
}

namespace rnd
{
	inline constexpr std::string_view k_default_pipeline_primitives[] = {
		"draw",
		"fullscreen",
		"debug_lines",
	};

	class SNK_API pipeline_desc : public desc::schema_desc<pipeline_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "pipeline_desc";
		using base_type = desc::desc_base;

		pipeline_desc() = default;
		pipeline_desc(const pipeline_desc&) = default;
		pipeline_desc(pipeline_desc&&) = default;
		pipeline_desc& operator=(const pipeline_desc&) = default;
		pipeline_desc& operator=(pipeline_desc&&) = default;
		~pipeline_desc() override = default;

		void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		void deserialize(desc::desc_system& desc_system, const json::object& data) override;

		const resolved_pipeline_pass* find_resolved_pass(std::string_view pass_name) const;

		std::map<std::string, pipeline_target_desc, std::less<>> targets;
		std::vector<pipeline_pass_link> passes;

		// Populated when resolved against parent pass_descs (pipeline_desc_adapter or resolve_pipeline_passes).
		std::vector<resolved_pipeline_pass> resolved_passes;
		// Syntax / schema errors collected while parsing `targets` and `passes`.
		std::vector<pipeline_problem> parse_problems;

		BOOST_DESCRIBE_CLASS(pipeline_desc, (), (targets, passes), (), ())
	};

	using pass_lookup_fn = std::function<const pass_desc*(const res::tag& parent_tag, std::string* failure_code, std::string* failure_reason)>;

	// Merges every pass link in `pipeline.passes` over its `__parent` (resolved via `find_pass`) into `pipeline.resolved_passes`.
	// Returns any missing-parent, cycle or override-merge problems with `/passes/N/...` JSON pointers.
	SNK_API std::vector<pipeline_problem> resolve_pipeline_passes(desc::desc_system& desc_sys, pipeline_desc& pipeline,
		const pass_lookup_fn& find_pass);

	// Validates `pipeline` (unique pass names, known primitives, target existence & format compatibility,
	// `view.depth` rejected unless `when.view.target_is_texture == false`, and reader/writer `when.view` coverage).
	SNK_API std::vector<pipeline_problem> validate_pipeline(const pipeline_desc& pipeline,
		std::span<const std::string_view> known_primitives = k_default_pipeline_primitives);

	// Extracts structured render pipeline Problems (`source == "render"`, `scope == handle tag`, `/passes/N/...` JSON pointers)
	// from either a failed load handle (missing parent, cycle, validation error) or a loaded pipeline handle.
	SNK_API std::vector<pipeline_problem> pipeline_problems_of(const res::res_handle<pipeline_desc>& handle,
		std::span<const std::string_view> known_primitives = k_default_pipeline_primitives);
}
