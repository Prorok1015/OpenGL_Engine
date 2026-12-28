#pragma once
#include <snk/common/common.h>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/driver/rnd_pipeline.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/model_codec/res_tag.h>

#include <boost/describe.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A render pass as data (*.pass.desc, EPIC-85 section 3.2 and 4, #1620): names an engine pass primitive
// ("draw", "fullscreen", "debug_lines") together with its draw filter, shader mode/stages, input targets,
// fixed-function state, output targets and empty-queue rule.
namespace rnd
{
	// The `__version` of a pass_desc node a pipeline writes for its links (pipeline_passes_to_json has no desc system to ask); a test keeps it
	// equal to the schema's current version.
	inline constexpr int k_pass_desc_version = 1;

	enum class pass_filter_queue : std::uint8_t
	{
		opaque,
		transparent,
		all,
		sky,
		// The casters of the packet's shadow, drawn with the light's matrices; nothing while no light casts.
		shadow,
		// What adds its light to the picture (sparks): no order among themselves, after the transparent ones are composed.
		additive,
	};
	BOOST_DESCRIBE_ENUM(pass_filter_queue, opaque, transparent, all, sky, shadow, additive)

	enum class pass_sort_mode : std::uint8_t
	{
		state,
		front_to_back,
		back_to_front,
		hierarchy,
	};
	BOOST_DESCRIBE_ENUM(pass_sort_mode, state, front_to_back, back_to_front, hierarchy)

	enum class pass_shader_source : std::uint8_t
	{
		material,
		shader_pass,
	};
	BOOST_DESCRIBE_ENUM(pass_shader_source, material, shader_pass)

	enum class pass_blend_factor : std::uint8_t
	{
		zero,
		one,
		src_color,
		one_minus_src_color,
		dst_color,
		one_minus_dst_color,
		src_alpha,
		one_minus_src_alpha,
		dst_alpha,
		one_minus_dst_alpha,
	};
	BOOST_DESCRIBE_ENUM(pass_blend_factor, zero, one, src_color, one_minus_src_color, dst_color, one_minus_dst_color,
		src_alpha, one_minus_src_alpha, dst_alpha, one_minus_dst_alpha)

	enum class pass_blend_eq : std::uint8_t
	{
		add,
		subtract,
		reverse_subtract,
		min,
		max,
	};
	BOOST_DESCRIBE_ENUM(pass_blend_eq, add, subtract, reverse_subtract, min, max)

	enum class pass_depth_func : std::uint8_t
	{
		less,
		lequal,
		equal,
		always,
		greater,
		gequal,
		notequal,
		never,
	};
	BOOST_DESCRIBE_ENUM(pass_depth_func, less, lequal, equal, always, greater, gequal, notequal, never)

	enum class pass_cull_mode : std::uint8_t
	{
		none,
		back,
		front,
		front_and_back,
	};
	BOOST_DESCRIBE_ENUM(pass_cull_mode, none, back, front, front_and_back)

	enum class pass_polygon_mode : std::uint8_t
	{
		camera,
		fill,
		line,
	};
	BOOST_DESCRIBE_ENUM(pass_polygon_mode, camera, fill, line)

	enum class pass_load_op : std::uint8_t
	{
		load,
		clear,
		camera,
	};
	BOOST_DESCRIBE_ENUM(pass_load_op, load, clear, camera)

	enum class pass_when_empty : std::uint8_t
	{
		run,
		skip,
	};
	BOOST_DESCRIBE_ENUM(pass_when_empty, run, skip)

	enum class pass_composite_source : std::uint8_t
	{
		overlays,
	};
	BOOST_DESCRIBE_ENUM(pass_composite_source, overlays)

	constexpr driver::blend_state::factor to_driver_blend_factor(pass_blend_factor factor) noexcept
	{
		switch (factor) {
		case pass_blend_factor::zero: return driver::blend_state::factor::ZERO;
		case pass_blend_factor::one: return driver::blend_state::factor::ONE;
		case pass_blend_factor::src_color: return driver::blend_state::factor::SRC_COLOR;
		case pass_blend_factor::one_minus_src_color: return driver::blend_state::factor::ONE_MINUS_SRC_COLOR;
		case pass_blend_factor::dst_color: return driver::blend_state::factor::DST_COLOR;
		case pass_blend_factor::one_minus_dst_color: return driver::blend_state::factor::ONE_MINUS_DST_COLOR;
		case pass_blend_factor::src_alpha: return driver::blend_state::factor::SRC_ALPHA;
		case pass_blend_factor::one_minus_src_alpha: return driver::blend_state::factor::ONE_MINUS_SRC_ALPHA;
		case pass_blend_factor::dst_alpha: return driver::blend_state::factor::DST_ALPHA;
		case pass_blend_factor::one_minus_dst_alpha: return driver::blend_state::factor::ONE_MINUS_DST_ALPHA;
		}
		return driver::blend_state::factor::ONE;
	}

	constexpr driver::blend_state::equation to_driver_blend_equation(pass_blend_eq eq) noexcept
	{
		switch (eq) {
		case pass_blend_eq::add: return driver::blend_state::equation::ADD;
		case pass_blend_eq::subtract: return driver::blend_state::equation::SUBTRACT;
		case pass_blend_eq::reverse_subtract: return driver::blend_state::equation::REVERSE_SUBTRACT;
		case pass_blend_eq::min: return driver::blend_state::equation::MIN;
		case pass_blend_eq::max: return driver::blend_state::equation::MAX;
		}
		return driver::blend_state::equation::ADD;
	}

	constexpr driver::depth_state::func to_driver_depth_func(pass_depth_func fn) noexcept
	{
		switch (fn) {
		case pass_depth_func::less: return driver::depth_state::func::LESS;
		case pass_depth_func::lequal: return driver::depth_state::func::LEQUAL;
		case pass_depth_func::equal: return driver::depth_state::func::EQUAL;
		case pass_depth_func::always: return driver::depth_state::func::ALWAYS;
		case pass_depth_func::greater: return driver::depth_state::func::GREATER;
		case pass_depth_func::gequal: return driver::depth_state::func::GEQUAL;
		case pass_depth_func::notequal: return driver::depth_state::func::NOTEQUAL;
		case pass_depth_func::never: return driver::depth_state::func::NEVER;
		}
		return driver::depth_state::func::LESS;
	}

	constexpr driver::face_culling_state to_driver_cull_state(pass_cull_mode cull) noexcept
	{
		switch (cull) {
		case pass_cull_mode::none: return { false, driver::face_culling_state::mode::BACK };
		case pass_cull_mode::back: return { true, driver::face_culling_state::mode::BACK };
		case pass_cull_mode::front: return { true, driver::face_culling_state::mode::FRONT };
		case pass_cull_mode::front_and_back: return { true, driver::face_culling_state::mode::FRONT_AND_BACK };
		}
		return { false, driver::face_culling_state::mode::BACK };
	}

	inline constexpr std::uint32_t k_all_layers = ~std::uint32_t{ 0 };
	// The mask of a filter's `layers`: "all", or numbers of scn::spatial_layers (0..31) with commas between, "0,5". nullopt for
	// anything else.
	SNK_API std::optional<std::uint32_t> layer_mask_of(std::string_view layers);

	struct pass_filter_desc
	{
		std::optional<pass_filter_queue> queue;
		std::optional<std::string> layers;
		std::optional<pass_sort_mode> sort;

		bool operator==(const pass_filter_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_filter_desc, (), (queue, layers, sort))

	struct pass_shader_desc
	{
		std::optional<pass_shader_source> source;
		std::optional<std::string> shader_pass;
		std::optional<res::tag> vertex;
		std::optional<res::tag> fragment;
		// A .shader.desc whose stages draw every object of a draw pass, with each material's defines and constants.
		std::optional<res::tag> shader_override;

		bool operator==(const pass_shader_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_shader_desc, (), (source, shader_pass, vertex, fragment, shader_override))

	struct pass_input_desc
	{
		std::string name;
		std::optional<std::uint32_t> slot;

		bool operator==(const pass_input_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_input_desc, (), (name, slot))

	struct pass_blend_desc
	{
		std::optional<pass_blend_factor> src;
		std::optional<pass_blend_factor> dst;
		std::optional<pass_blend_eq> eq;
		// The alpha's own factors; either one unset is that of the colour.
		std::optional<pass_blend_factor> alpha_src;
		std::optional<pass_blend_factor> alpha_dst;

		constexpr bool is_enabled() const noexcept
		{
			return src.has_value() || dst.has_value() || alpha_src.has_value() || alpha_dst.has_value();
		}

		constexpr driver::blend_state to_driver() const noexcept
		{
			if (!is_enabled()) {
				return {};
			}
			driver::blend_state out;
			out.enabled = true;
			out.src_factor = to_driver_blend_factor(src.value_or(pass_blend_factor::one));
			out.dst_factor = to_driver_blend_factor(dst.value_or(pass_blend_factor::zero));
			out.blend_eq = to_driver_blend_equation(eq.value_or(pass_blend_eq::add));
			out.separate_alpha = alpha_src.has_value() || alpha_dst.has_value();
			if (out.separate_alpha) {
				out.src_alpha_factor = alpha_src ? to_driver_blend_factor(*alpha_src) : out.src_factor;
				out.dst_alpha_factor = alpha_dst ? to_driver_blend_factor(*alpha_dst) : out.dst_factor;
			}
			return out;
		}

		bool operator==(const pass_blend_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_blend_desc, (), (src, dst, eq, alpha_src, alpha_dst))

	struct pass_depth_desc
	{
		std::optional<bool> test;
		std::optional<bool> write;
		std::optional<pass_depth_func> func;

		constexpr driver::depth_state to_driver() const noexcept
		{
			driver::depth_state out;
			out.enabled = test.value_or(false);
			out.write_mask = write.value_or(false);
			out.test_func = to_driver_depth_func(func.value_or(pass_depth_func::less));
			return out;
		}

		bool operator==(const pass_depth_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_depth_desc, (), (test, write, func))

	struct pass_state_desc
	{
		std::optional<std::vector<pass_blend_desc>> blend;
		std::optional<pass_depth_desc> depth;
		std::optional<pass_cull_mode> cull;
		std::optional<pass_polygon_mode> polygon;

		bool operator==(const pass_state_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_state_desc, (), (blend, depth, cull, polygon))

	struct pass_color_target_desc
	{
		std::string name;
		pass_load_op load = pass_load_op::load;
		std::optional<glm::vec4> clear_value;

		bool operator==(const pass_color_target_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_color_target_desc, (), (name, load, clear_value))

	struct pass_depth_target_desc
	{
		std::optional<std::string> name;
		std::optional<pass_load_op> load;
		std::optional<float> clear_value;

		bool operator==(const pass_depth_target_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_depth_target_desc, (), (name, load, clear_value))

	struct pass_targets_desc
	{
		std::optional<std::vector<pass_color_target_desc>> color;
		std::optional<pass_depth_target_desc> depth;

		bool operator==(const pass_targets_desc&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(pass_targets_desc, (), (color, depth))

	// A param of a pass. A fullscreen pass takes a number or an array of 1 to 4 numbers, read by the shader as a vec4, or
	// {"setting": name}, a number of the pipeline's settings; a pass of a module takes what the schema of its type says.
	struct pass_param_value
	{
		// As the file has it, and as it is written back.
		json::value json;

		// The value as the shader reads it, the numbers it does not have as 0; nullopt when it is no number and no list of 1 to 4.
		SNK_API std::optional<std::array<float, 4>> numbers() const;
		// The name in {"setting": name}; empty for any other value. Points into `json`.
		SNK_API std::string_view setting() const;

		bool operator==(const pass_param_value&) const = default;
	};

	inline constexpr std::size_t k_max_pass_params = 16;

	// The dot tells a pass type of a module ("game.outline") from one of the engine: no engine type has one, and a module's must.
	inline bool is_module_pass_type(std::string_view primitive)
	{
		return primitive.find('.') != std::string_view::npos;
	}

	class pass_desc;
}

namespace desc
{
	template<>
	struct json_codec<rnd::pass_param_value>
	{
		static json::value to_json(const rnd::pass_param_value& value)
		{
			return value.json;
		}

		static bool from_json(rnd::pass_param_value& value, const json::value& in)
		{
			value.json = in;
			return true;
		}
	};

	// By name, as the material's "uniforms": a custom keyed field, since a document cannot hold a map of custom values.
	// A read merges into the values the desc has (its parent's): a name sets or replaces its value, a null takes it away.
	template<>
	struct json_codec<std::map<std::string, rnd::pass_param_value, std::less<>>>
	{
		using params = std::map<std::string, rnd::pass_param_value, std::less<>>;

		// Null when there are none, so that write_if_valid() leaves the key out.
		static json::value to_json(const params& values)
		{
			if (values.empty()) return {};
			json::object out;
			for (const auto& [name, value] : values) out[name] = json_codec<rnd::pass_param_value>::to_json(value);
			return out;
		}

		static bool from_json(params& values, const json::value& in)
		{
			if (in.is_null()) {
				values.clear();
				return true;
			}
			const json::object* object = in.if_object();
			if (!object) return false;
			params read = values;
			for (const auto& member : *object) {
				const std::string name{ member.key() };
				if (name.empty()) return false;
				if (member.value().is_null()) {
					read.erase(name);
				} else if (!json_codec<rnd::pass_param_value>::from_json(read[name], member.value())) {
					return false;
				}
			}
			values = std::move(read);
			return true;
		}
	};

	template<>
	struct enum_names<rnd::pass_filter_queue>
	{
		static constexpr std::string_view name = "pass_filter_queue";
	};

	template<>
	struct enum_names<rnd::pass_sort_mode>
	{
		static constexpr std::string_view name = "pass_sort_mode";
	};

	template<>
	struct enum_names<rnd::pass_shader_source>
	{
		static constexpr std::string_view name = "pass_shader_source";
	};

	template<>
	struct enum_names<rnd::pass_blend_factor>
	{
		static constexpr std::string_view name = "pass_blend_factor";
	};

	template<>
	struct enum_names<rnd::pass_blend_eq>
	{
		static constexpr std::string_view name = "pass_blend_eq";
	};

	template<>
	struct enum_names<rnd::pass_depth_func>
	{
		static constexpr std::string_view name = "pass_depth_func";
	};

	template<>
	struct enum_names<rnd::pass_cull_mode>
	{
		static constexpr std::string_view name = "pass_cull_mode";
	};

	template<>
	struct enum_names<rnd::pass_polygon_mode>
	{
		static constexpr std::string_view name = "pass_polygon_mode";
	};

	template<>
	struct enum_names<rnd::pass_load_op>
	{
		static constexpr std::string_view name = "pass_load_op";
	};

	template<>
	struct enum_names<rnd::pass_when_empty>
	{
		static constexpr std::string_view name = "pass_when_empty";
	};

	template<>
	struct enum_names<rnd::pass_composite_source>
	{
		static constexpr std::string_view name = "pass_composite_source";
	};

	template<>
	inline constexpr auto field_attrs<rnd::pass_filter_desc> = attrs(
		f("queue").tooltip("Draw queue: opaque, transparent, all, sky or shadow"),
		f("layers").tooltip("Layers the pass draws: 'all', or layer numbers 0 to 31 with commas between, as '0,5'"),
		f("sort").tooltip("Draw sort order: state, front_to_back, back_to_front or hierarchy"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_shader_desc> = attrs(
		f("source").tooltip("Shader source for draw passes: material or shader_pass"),
		f("shader_pass").tooltip("Named shader pass mode declared in .shader.desc passes"),
		f("vertex").tooltip("Vertex shader stage for fullscreen passes"),
		f("fragment").tooltip("Fragment shader stage for fullscreen passes"),
		f("shader_override").filter("shader.desc").tooltip("One shader for every object of a draw pass"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_input_desc> = attrs(
		f("name").tooltip("Pipeline target name sampled by this pass"),
		f("slot").tooltip("Optional explicit sampler slot; defaults to array index"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_blend_desc> = attrs(
		f("src").tooltip("Source blend factor; omit both src and dst to disable blending"),
		f("dst").tooltip("Destination blend factor"),
		f("eq").tooltip("Blend equation; defaults to add"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_depth_desc> = attrs(
		f("test").tooltip("Enable depth test"),
		f("write").tooltip("Enable depth write"),
		f("func").tooltip("Depth comparison function"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_state_desc> = attrs(
		f("blend").ref("pass_blend_desc").tooltip("Per-MRT color blend states"),
		f("depth").ref("pass_depth_desc").tooltip("Depth test and write state"),
		f("cull").tooltip("Face culling mode: none, back, front or front_and_back"),
		f("polygon").tooltip("Polygon rasterization mode: camera or fill"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_color_target_desc> = attrs(
		f("name").tooltip("Target name: view.color or a declared pipeline target"),
		f("load").tooltip("Attachment load op: load, clear or camera"),
		f("clear_value").color().tooltip("RGBA clear value when load is clear, as the screen has it. A linear pipeline decodes it, but for view.color"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_depth_target_desc> = attrs(
		f("name").tooltip("Target name: view.depth or a declared depth pipeline target"),
		f("load").tooltip("Attachment load op: load, clear or camera"),
		f("clear_value").tooltip("Depth clear value when load is clear"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_targets_desc> = attrs(
		f("color").ref("pass_color_target_desc").tooltip("MRT color attachments in draw buffer order"),
		f("depth").ref("pass_depth_target_desc").tooltip("Depth attachment"));

	template<>
	inline constexpr auto field_attrs<rnd::pass_desc> = attrs(
		f("primitive").tooltip("Engine pass primitive or registered pass type name"),
		f("filter").ref("pass_filter_desc").tooltip("Draw packet filter and sort"),
		f("shader").ref("pass_shader_desc").tooltip("Shader selection or fullscreen stages"),
		f("inputs").ref("pass_input_desc").tooltip("Pipeline targets sampled as inputs"),
		f("state").ref("pass_state_desc").tooltip("Fixed-function pipeline state"),
		f("targets").ref("pass_targets_desc").tooltip("Color and depth render target attachments"),
		f("when_empty").tooltip("Whether a draw pass with no matching draws still runs (clears) or is skipped"),
		f("source").tooltip("What a composite pass lays over the view: overlays (the screen displays, by their z)"),
		f("params").kind(field_kind::custom).keyed().write_if_valid().tooltip("Uniform values of a fullscreen pass by name (vec4 pass_params[16], slot PASS_PARAM_<name>), or the params of a module's pass type"),
		f("encodes").tooltip("A fullscreen pass of a linear pipeline: its shader turns the linear colours of its inputs into those of the screen"));
}

namespace rnd
{
	class SNK_API pass_desc : public desc::schema_desc<pass_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "pass_desc";
		using base_type = desc::desc_base;

		pass_desc() = default;
		pass_desc(const pass_desc&) = default;
		pass_desc(pass_desc&&) = default;
		pass_desc& operator=(const pass_desc&) = default;
		pass_desc& operator=(pass_desc&&) = default;
		~pass_desc() override = default;

		void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		void deserialize(desc::desc_system& desc_system, const json::object& data) override;

		bool same_data(const pass_desc& other) const
		{
			return primitive == other.primitive
				&& filter == other.filter
				&& shader == other.shader
				&& inputs == other.inputs
				&& state == other.state
				&& targets == other.targets
				&& when_empty == other.when_empty
				&& source == other.source
				&& params == other.params
				&& encodes == other.encodes;
		}

		std::optional<std::string> primitive;
		std::optional<pass_filter_desc> filter;
		std::optional<pass_shader_desc> shader;
		std::optional<std::vector<pass_input_desc>> inputs;
		std::optional<pass_state_desc> state;
		std::optional<pass_targets_desc> targets;
		std::optional<pass_when_empty> when_empty;
		std::optional<pass_composite_source> source;
		// By name, merged by name over a __parent's; the shader's slot of each is its place in this order.
		std::map<std::string, pass_param_value, std::less<>> params;
		std::optional<bool> encodes;

		BOOST_DESCRIBE_CLASS(pass_desc, (), (primitive, filter, shader, inputs, state, targets, when_empty, source, params, encodes), (), ())
	};

	// Expands the shorthands the schema has no form for: "inputs": ["accum"] (and "target" for "name"), "blend": "none"
	// or a single blend object, a scalar color clear_value.
	SNK_API json::object normalize_pass_json(const json::object& data);

	// Checks the pass fields of normalized `data` ("__" keys skipped) against the registered pass_desc schema: an unknown
	// key or a value that does not fit is `{json_pointer, reason}`; empty when every field fits.
	SNK_API std::optional<std::pair<std::string, std::string>> check_pass_fields(const desc::desc_system& desc_system,
		const json::object& data);

	// The same of the params of a pass merged over its parents, which say its type: a pass of an engine type takes numbers. A
	// pass without a type is not judged.
	SNK_API std::optional<std::pair<std::string, std::string>> check_pass_params(const pass_desc& pass);
}
