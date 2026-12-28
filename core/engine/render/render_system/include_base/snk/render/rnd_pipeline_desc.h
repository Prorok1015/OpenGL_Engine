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
#include <glm/vec2.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Render pipeline asset (*.pipeline.desc, EPIC-85 section 3.2, 4 and 5, #1620): declares temporary view targets and
// an ordered list of pass links (each referencing a *.pass.desc via "__parent" with overrides, or inline).
namespace res { class resource_system; }

namespace rnd
{
	// The tag a pipeline desc or a pass `__parent` loads: `engine://<rel>` is served as `res://<rel>` when engine:// is not
	// mounted. A path that leaves the root ("..", a leading '/') stays as it is and fails to load.
	::res::tag resolve_pass_tag(const ::res::resource_system& resources, const ::res::tag& tag);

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

	// In which numbers the views of a pipeline compute light (#2042).
	enum class pipeline_color : std::uint8_t
	{
		// Those of the screen: a pass writes what is shown.
		display,
		// Linear ones: the colours of materials, textures, lights and clears are decoded, those of texts, tints and UI images by
		// their shaders (viewColor of snk_common.glsl), and a pass of the pipeline has to encode the picture for `view.color`.
		// Debug lines and overlays are drawn over that picture and keep theirs.
		linear,
	};
	BOOST_DESCRIBE_ENUM(pipeline_color, display, linear)

	enum class pipeline_target_size_mode : std::uint8_t
	{
		view,
		// A square of `resolution` pixels whatever the view is: a shadow map.
		fixed,
		// A part of the view, made for the view's rectangle alone and drawn whole.
		scaled,
		// The view in `height` rows, or in its own when it has fewer: what a blur makes of it takes the same share of any window.
		fixed_height,
	};
	BOOST_DESCRIBE_ENUM(pipeline_target_size_mode, view, fixed, scaled, fixed_height)

	inline constexpr std::uint32_t k_max_target_resolution = 8192;
	// The width keeps the shape of the view, rounded up to a pixel.
	inline glm::ivec2 fixed_height_extent(const glm::ivec2& view, int height)
	{
		const std::int64_t view_rows = std::max(view.y, 1);
		const std::int64_t rows = std::clamp<std::int64_t>(height, 1, view_rows);
		return { static_cast<int>((std::max(view.x, 1) * rows + view_rows - 1) / view_rows), static_cast<int>(rows) };
	}

	inline constexpr float k_min_target_scale = 1.f / 64.f;
	// Targets a scaled one may go through by `of`.
	inline constexpr std::size_t k_max_target_chain = 16;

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
		bool compare = false;

		constexpr render_targets::sampling to_sampling() const noexcept
		{
			const auto flt = to_driver_filtering(filter);
			return { .min = flt, .mag = flt, .wrap = to_driver_wrapping(wrap), .compare = compare };
		}

		bool operator==(const pipeline_sampler_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pipeline_sampler_desc, (), (filter, wrap, compare))

	struct pipeline_target_desc
	{
		pipeline_target_format format = pipeline_target_format::RGBA8;
		pipeline_target_size_mode size = pipeline_target_size_mode::view;
		std::optional<pipeline_camera_target_slot> camera;
		std::optional<pipeline_sampler_desc> sampler;
		std::uint32_t resolution = 0;
		// Of a scaled target: its part of the side of `of`, a scaled or a fixed_height one, or of the view's rectangle when `of` is empty.
		float scale = 0.f;
		std::string of;
		// Of a fixed_height target, in pixels.
		std::uint32_t height = 0;

		bool operator==(const pipeline_target_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pipeline_target_desc, (), (format, size, camera, sampler, resolution, scale, of, height))

	// A number the passes of a pipeline take from the configuration, declared once in its "settings". Params and conditions name it.
	struct pipeline_setting_desc
	{
		// Of a configuration variable of the renderer: "render/...".
		std::string key;
		// While the variable is not set, or its value is no number from min to max.
		float default_value = 0.f;
		float min = 0.f;
		float max = 1.f;

		bool operator==(const pipeline_setting_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pipeline_setting_desc, (), (key, default_value, min, max))

	inline constexpr std::string_view k_setting_key_prefix = "render/";
	inline constexpr float k_max_setting_value = 1e6f;

	struct pass_view_condition_desc
	{
		std::optional<bool> target_is_texture;
		std::optional<bool> editor_camera;
		std::optional<bool> has_overlays;
		std::optional<bool> main_view;
		std::optional<bool> linear_output;

		bool operator==(const pass_view_condition_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_view_condition_desc, (), (target_is_texture, editor_camera, has_overlays, main_view, linear_output))

	struct view_condition_field
	{
		std::string_view name;
		std::optional<bool> pass_view_condition_desc::* value;
	};

	// The flags of a view a pass may ask for; the place of each is its bit in a view's flags.
	inline constexpr view_condition_field k_view_conditions[] = {
		{ "target_is_texture", &pass_view_condition_desc::target_is_texture },
		{ "editor_camera", &pass_view_condition_desc::editor_camera },
		{ "has_overlays", &pass_view_condition_desc::has_overlays },
		{ "main_view", &pass_view_condition_desc::main_view },
		{ "linear_output", &pass_view_condition_desc::linear_output },
	};

	// What a setting is compared with: a boolean, a number or a string.
	struct setting_value
	{
		boost::json::value value;

		bool operator==(const setting_value&) const = default;
	};

	// The pass runs only while the configuration variable `key` equals `equals`, or while the number `setting` that the pipeline
	// declares is not 0. Read when the pipeline is built, which it is again when the answer changes.
	struct pass_setting_condition_desc
	{
		std::string key;
		setting_value equals;
		std::string setting;
		bool nonzero = false;

		bool operator==(const pass_setting_condition_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_setting_condition_desc, (), (key, equals, setting, nonzero))

	struct pass_when_desc
	{
		std::optional<pass_view_condition_desc> view;
		std::vector<pass_setting_condition_desc> settings;

		bool operator==(const pass_when_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_when_desc, (), (view, settings))

	inline constexpr std::uint32_t k_max_repeat_count = 64;

	// A group of links run `count` times. `swap` is for a group that does not end where it started: after each run the two
	// targets change names and keep the change, so that its first name is always the last result (EPIC-85 section 3.2).
	struct pass_repeat_desc
	{
		std::uint32_t count = 0;
		std::vector<std::string> swap;

		bool operator==(const pass_repeat_desc&) const = default;
	};

	// One element of pipeline_desc::passes as the file says it: a pass_desc node with a unique `name`, an optional
	// `__parent` tag, `enabled`, `when` and the raw pass fields in `overrides` (merged onto the parent by compile_pipeline).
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
		// Set for a group entry ({"repeat": ..., "passes": [...]}), which has no other field of a link.
		std::optional<pass_repeat_desc> repeat;
		std::vector<pipeline_pass_link> group;

		bool operator==(const pipeline_pass_link& other) const
		{
			return name == other.name
				&& parent == other.parent
				&& has_parent_key == other.has_parent_key
				&& enabled == other.enabled
				&& when == other.when
				&& overrides == other.overrides
				&& repeat == other.repeat
				&& group == other.group;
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
	struct enum_names<rnd::pipeline_color>
	{
		static constexpr std::string_view name = "pipeline_color";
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
		f("wrap").tooltip("Texture address wrap mode: clamp_to_edge, clamp_to_border or repeat"),
		f("compare").write_if_not_default().tooltip("Depth formats only: a comparing sampler (sampler2DShadow)"));

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_target_desc> = attrs(
		f("format").tooltip("Render target pixel format"),
		f("size").tooltip("Target extent policy: view, fixed with a resolution, scaled with a scale, or fixed_height with a height"),
		f("camera").tooltip("Optional camera_component target override slot (Step 1 compatibility)"),
		f("sampler").ref("pipeline_sampler_desc").tooltip("Sampling parameters when read as a pass input"),
		f("resolution").write_if_not_default().tooltip("The side of a fixed target in pixels"),
		f("scale").write_if_not_default().tooltip("The side of a scaled target as a part of the view's, 1/64 to 1, rounded up to a pixel. Drawn and read whole"),
		f("of").write_if_not_default().tooltip("Another scaled or fixed_height target: scale is a part of its side then, so one number resizes them all"),
		f("height").write_if_not_default().tooltip("The rows of a fixed_height target, never more than the view has. The width keeps the view's shape. Drawn and read whole"));

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_setting_desc> = attrs(
		f("key").tooltip("The configuration variable the number is read from, every frame: render/..."),
		f("default_value").key("/default").tooltip("The number while the variable is not set or does not fit"),
		f("min").tooltip("The smallest value taken"),
		f("max").tooltip("The largest value taken"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_view_condition_desc> = attrs(
		f("target_is_texture").tooltip("Run only when the camera renders to a texture (true) or backbuffer (false)"),
		f("editor_camera").tooltip("Run only for the editor's own cameras, as the Scene View (true), or only for the game's (false)"),
		f("has_overlays").tooltip("Run only for the view the screen displays are laid over (true), or only for the others (false)"),
		f("main_view").tooltip("Run only for the window's camera of the lowest layer (true), or only for the others (false)"),
		f("linear_output").tooltip("Run only for a view whose picture a material of a linear scene reads as light, a monitor (true), or only for the others (false)"));

	template<>
	struct json_codec<rnd::setting_value>
	{
		static json::value to_json(const rnd::setting_value& value) { return value.value; }

		static bool from_json(rnd::setting_value& value, const json::value& in)
		{
			if (!in.is_bool() && !in.is_number() && !in.is_string()) {
				return false;
			}
			value.value = in;
			return true;
		}
	};

	template<>
	inline constexpr auto field_attrs<rnd::pass_setting_condition_desc> = attrs(
		f("key").tooltip("Name of a configuration variable"),
		f("equals").tooltip("The value it must have: a boolean, a number or a string"),
		f("setting").write_if_not_default().tooltip("Instead of key and equals: a number of the pipeline's settings"),
		f("nonzero").write_if_not_default().tooltip("With setting: the pass runs while the number is not 0"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_when_desc> = attrs(
		f("view").ref("pass_view_condition_desc").tooltip("Per-view flags required for this pass to execute"),
		f("settings").ref("pass_setting_condition_desc").write_if_not_default()
			.tooltip("Settings required for this pass to be built. A pass that reads what a switched off pass writes then fails the build"));

	template<>
	inline constexpr auto field_attrs<rnd::pipeline_desc> = attrs(
		f("color").write_if_not_default()
			.tooltip("display: light is computed in the numbers of the screen. linear: colours are decoded, and a pass has to encode the picture for view.color"),
		f("settings").ref("pipeline_setting_desc").write_if_not_default()
			.tooltip("Numbers read from the configuration, by the name a param {\"setting\": name} or a condition gives"),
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
		"clear",
		"composite",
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

		pipeline_color color = pipeline_color::display;
		std::map<std::string, pipeline_target_desc, std::less<>> targets;
		std::vector<pipeline_pass_link> passes;
		std::map<std::string, pipeline_setting_desc, std::less<>> settings;

		BOOST_DESCRIBE_CLASS(pipeline_desc, (), (color, settings, targets, passes), (), ())
	};

	// Problems of the raw file that the parsed pipeline_desc no longer shows (#1620): a root "__parent" (a pipeline has
	// none), keys and values the pipeline_desc / pass_desc / pass_when_desc schemas refuse, a target without "format",
	// and pass links that are no object or carry a bad "__type", "name", "__parent" or "enabled".
	SNK_API std::vector<pipeline_problem> check_pipeline_json(const desc::desc_system& desc_system, const res::tag& scope,
		const json::object& data);

	// The Problems of a pipeline handle that failed to load (missing parent, cycle, a refused field or pass), each with
	// `scope` = its tag and the `/passes/N/...` pointer the load recorded; empty for a loaded one.
	SNK_API std::vector<pipeline_problem> pipeline_problems_of(const res::res_handle<pipeline_desc>& handle);
}
