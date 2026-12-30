#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_bindings.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/resource/res_diagnostics.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <system_error>
#include <format>
#include <optional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	// The macro an entry defines: its first word ("NAME" or "NAME VALUE").
	std::string_view define_name(std::string_view entry)
	{
		const auto begin = entry.find_first_not_of(" \t");
		if (begin == std::string_view::npos) {
			return {};
		}
		entry.remove_prefix(begin);
		return entry.substr(0, entry.find_first_of(" \t"));
	}

	bool equal_ignoring_case(std::string_view a, std::string_view b)
	{
		return std::ranges::equal(a, b, [](char x, char y) {
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
	}

	std::string unknown_backend_reason(std::string_view name)
	{
		const auto similar = std::ranges::find_if(rnd::k_shader_backends, [&](std::string_view known) { return equal_ignoring_case(known, name); });
		if (similar != std::end(rnd::k_shader_backends)) {
			return std::format("unknown backend '{}': did you mean '{}'?", name, *similar);
		}
		return std::format("unknown backend '{}'", name);
	}

	// The schema read drops a key the structure does not have with a debug line only, and a save then loses it: an override
	// with a misspelt stage would otherwise vanish without a word.
	void check_override_keys(const json::object& data)
	{
		const json::value* backends = data.if_contains("backends");
		if (!backends || !backends->is_object()) {
			return;
		}
		static const std::vector<std::string> known = desc::known_keys(
			*desc::bind_described<rnd::shader_stage_sources>("shader_stage_sources", 1, desc::schema_kind::structure));
		for (const auto& entry : backends->as_object()) {
			if (!entry.value().is_object()) {
				continue;
			}
			const std::string_view backend(entry.key().data(), entry.key().size());
			for (const std::string& key : desc::unknown_keys(known, entry.value().as_object())) {
				res::report_load_warning(res::diagnostic_kind::schema,
					"/backends/" + res::json_pointer_token(backend) + "/" + res::json_pointer_token(key),
					std::format("unknown stage '{}' in the override of '{}'", key, backend));
			}
		}
	}

	void check_pass_entry_keys(const json::object& data)
	{
		const json::value* passes = data.if_contains("passes");
		if (!passes || !passes->is_object()) {
			return;
		}
		static const std::vector<std::string> known = desc::known_keys(
			*desc::bind_described<rnd::shader_pass_entry>("shader_pass_entry", 1, desc::schema_kind::structure));
		for (const auto& entry : passes->as_object()) {
			if (!entry.value().is_object()) {
				continue;
			}
			const std::string_view mode(entry.key().data(), entry.key().size());
			for (const std::string& key : desc::unknown_keys(known, entry.value().as_object())) {
				res::report_load_warning(res::diagnostic_kind::schema,
					"/passes/" + res::json_pointer_token(mode) + "/" + res::json_pointer_token(key),
					std::format("unknown field '{}' in shader pass '{}'", key, mode));
			}
		}
	}

	struct parameter_type_name
	{
		std::string_view word;
		rnd::param_type type;
		bool color;
	};

	constexpr std::array<parameter_type_name, 5> parameter_types{ {
		{ "float", rnd::param_type::f32, false },
		{ "vec2", rnd::param_type::vec2, false },
		{ "vec3", rnd::param_type::vec3, false },
		{ "vec4", rnd::param_type::vec4, false },
		{ "color", rnd::param_type::vec4, true },
	} };

	std::size_t component_count(rnd::param_type type)
	{
		return rnd::param_size(type) / sizeof(float);
	}

	std::string_view type_word(const rnd::shader_parameter& parameter)
	{
		if (parameter.color) {
			return "color";
		}
		return rnd::param_type_name(parameter.type);
	}

	// GLSL's rules for a name of our own: letters, digits and '_', not a digit first, no "gl_" prefix and no "__".
	bool is_glsl_identifier(std::string_view name)
	{
		if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front()))) {
			return false;
		}
		const bool plain = std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
		return plain && !name.starts_with("gl_") && name.find("__") == std::string_view::npos;
	}

	// GLSL 4.50's keywords and reserved words, without the families is_glsl_type_family covers.
	constexpr std::string_view glsl_words[] = {
		"active", "asm", "atomic_uint", "attribute", "bool", "break", "buffer", "case", "cast", "centroid", "class", "coherent",
		"common", "const", "continue", "default", "discard", "do", "double", "else", "enum", "extern", "external", "false",
		"filter", "fixed", "flat", "float", "for", "goto", "half", "highp", "if", "in", "inline", "inout", "input", "int",
		"interface", "invariant", "layout", "long", "lowp", "mediump", "namespace", "noinline", "noperspective", "out",
		"output", "partition", "patch", "precise", "precision", "public", "readonly", "resource", "restrict", "return",
		"sample", "shared", "short", "sizeof", "smooth", "static", "struct", "subroutine", "superp", "switch", "template",
		"this", "true", "typedef", "uint", "uniform", "union", "unsigned", "using", "varying", "void", "volatile", "while",
		"writeonly",
	};

	// GLSL 4.50's built-in functions, without the image* family.
	constexpr std::string_view glsl_functions[] = {
		"abs", "acos", "acosh", "all", "any", "asin", "asinh", "atan", "atanh", "atomicAdd", "atomicAnd", "atomicCompSwap",
		"atomicCounter", "atomicCounterDecrement", "atomicCounterIncrement", "atomicExchange", "atomicMax", "atomicMin",
		"atomicOr", "atomicXor", "barrier", "bitCount", "bitfieldExtract", "bitfieldInsert", "bitfieldReverse", "ceil",
		"clamp", "cos", "cosh", "cross", "dFdx", "dFdxCoarse", "dFdxFine", "dFdy", "dFdyCoarse", "dFdyFine", "degrees",
		"determinant", "distance", "dot", "EmitStreamVertex", "EmitVertex", "EndPrimitive", "EndStreamPrimitive", "equal",
		"exp", "exp2", "faceforward", "findLSB", "findMSB", "floatBitsToInt", "floatBitsToUint", "floor", "fma", "fract",
		"frexp", "fwidth", "fwidthCoarse", "fwidthFine", "greaterThan", "greaterThanEqual", "groupMemoryBarrier",
		"imulExtended", "intBitsToFloat", "interpolateAtCentroid", "interpolateAtOffset", "interpolateAtSample", "inverse",
		"inversesqrt", "isinf", "isnan", "ldexp", "length", "lessThan", "lessThanEqual", "log", "log2", "matrixCompMult",
		"max", "memoryBarrier", "memoryBarrierAtomicCounter", "memoryBarrierBuffer", "memoryBarrierImage",
		"memoryBarrierShared", "min", "mix", "mod", "modf", "noise1", "noise2", "noise3", "noise4", "normalize", "not",
		"notEqual", "outerProduct", "packDouble2x32", "packHalf2x16", "packSnorm2x16", "packSnorm4x8", "packUnorm2x16",
		"packUnorm4x8", "pow", "radians", "reflect", "refract", "round", "roundEven", "sign", "sin", "sinh", "smoothstep",
		"sqrt", "step", "tan", "tanh", "texelFetch", "texelFetchOffset", "texture", "textureGather", "textureGatherOffset",
		"textureGatherOffsets", "textureGrad", "textureGradOffset", "textureLod", "textureLodOffset", "textureOffset",
		"textureProj", "textureProjGrad", "textureProjGradOffset", "textureProjLod", "textureProjLodOffset",
		"textureProjOffset", "textureQueryLevels", "textureQueryLod", "textureSamples", "textureSize", "transpose", "trunc",
		"uaddCarry", "uintBitsToFloat", "umulExtended", "unpackDouble2x32", "unpackHalf2x16", "unpackSnorm2x16",
		"unpackSnorm4x8", "unpackUnorm2x16", "unpackUnorm4x8", "usubBorrow",
	};

	// The global names of the programs a material draws with (scene.vert, scene.frag, z_prepass.*, mix_opaque_trans_scene.frag
	// and what they include), the phong members aside: a member of MaterialParams is global too, so it would be declared
	// twice. RndShaderDescTests checks the list against the files.
	constexpr std::string_view engine_shader_names[] = {
		"aBitangent", "aBonesWeight", "aColor", "aNormal", "aPos", "aTangent", "aTexCoords", "baseColorTxm", "boneCount", "BoneMatrices", "boneOffset",
		"bones", "calcDirectionalLight", "calcPointLight", "calculatePhongModel", "cameraPosition", "culcSkinMatrix", "data", "diffuseTxm",
		"DirectionalLight", "dirLightCount", "dirlights", "drawTint", "emissiveTxm", "fragColor", "fragWeight", "getMaterialColor",
		"getMaterialSpecular", "getMeshMatrix", "getNormalVector", "getTBNMatrix", "GlobalLights", "IndexesBuffer", "linearView", "main",
		"matAlphaCutoff", "matDiffuse", "matEmissive", "MaterialParams", "MaterialUv", "Matrices", "matShininess", "metallicRoughnessTxm",
		"normalTxm", "ObjectData", "objParams", "objSlice", "objSliceUv", "objTint", "objUvRect", "occlusionTxm", "paramMask",
		"pbrAmbient", "pbrBaseColor", "pbrDirect", "pbrEmissive", "pbrMeshNormal", "pbrNormal", "pbrShade", "PbrSurface", "pbrSurface",
		"PiplineStruct", "PointLight", "pointLightCount", "pointLights", "projection", "PS", "samplerUv", "samplerUvRects", "shadowMap",
		"shadowMatrix", "Shadows", "shadowValues", "shadowVisibility", "snkNormal", "snkOitWeight", "specularTxm", "time", "view", "viewColor",
		"viewColorPremultiplied", "world",
	};

	// The macros the engine and the materials define: a member named like one would be replaced by its value. USE_* are
	// the materials' switches.
	constexpr std::string_view engine_define_names[] = { "ALPHA_SPLIT", "ALPHA_TEST", "LIGHTS_ENABLED", "MAX_LIGHT_COUNT", "OPAQUE", "PBR_TRANSPARENT" };

	bool is_digit_in(char c, char low, char high)
	{
		return c >= low && c <= high;
	}

	// vec2..4 with a b/d/i/u/h/f prefix, mat2..4 and matNxM with a d prefix, the sampler and image types.
	bool is_glsl_type_family(std::string_view name)
	{
		std::string_view rest = name;
		if (!rest.empty() && std::string_view{ "bdiuhf" }.find(rest.front()) != std::string_view::npos && rest.substr(1).starts_with("vec")) {
			rest.remove_prefix(1);
		}
		if (rest.size() == 4 && rest.starts_with("vec") && is_digit_in(rest[3], '2', '4')) {
			return true;
		}
		rest = name.starts_with("dmat") ? name.substr(1) : name;
		if (rest.starts_with("mat") && rest.size() >= 4 && is_digit_in(rest[3], '2', '4')
			&& (rest.size() == 4 || (rest.size() == 6 && rest[4] == 'x' && is_digit_in(rest[5], '2', '4')))) {
			return true;
		}
		// sampler2D, isamplerCube, imageBuffer...: the word, then a dimension, Cube or Buffer.
		const std::string_view plain = (name.starts_with("i") || name.starts_with("u")) ? name.substr(1) : name;
		for (const std::string_view family : { std::string_view{ "sampler" }, std::string_view{ "image" } }) {
			if (!plain.starts_with(family)) {
				continue;
			}
			const std::string_view kind = plain.substr(family.size());
			if ((!kind.empty() && is_digit_in(kind.front(), '1', '3')) || kind.starts_with("Cube") || kind.starts_with("Buffer")) {
				return true;
			}
		}
		return false;
	}

	bool starts_with_ignoring_case(std::string_view text, std::string_view prefix)
	{
		return text.size() >= prefix.size() && equal_ignoring_case(text.substr(0, prefix.size()), prefix);
	}

	// Why neither a member of the block nor a macro may be called `name`, or empty.
	std::string taken_name_reason(std::string_view name)
	{
		if (starts_with_ignoring_case(name, "snk_")) {
			return std::format("'{}': names that start with snk_ are the engine's", name);
		}
		if (name.starts_with(rnd::param_reader_prefix) || name.starts_with(rnd::own_param_reader_prefix)) {
			return std::format("'{}': names that start with param_ and own_param_ are the engine's functions", name);
		}
		if (std::ranges::find(glsl_words, name) != std::end(glsl_words) || is_glsl_type_family(name)) {
			return std::format("'{}' is a GLSL keyword", name);
		}
		if (std::ranges::find(glsl_functions, name) != std::end(glsl_functions)) {
			return std::format("'{}' is a GLSL built-in function", name);
		}
		if (std::ranges::find(engine_shader_names, name) != std::end(engine_shader_names)) {
			return std::format("'{}' is a name the engine's shaders already declare", name);
		}
		if (std::ranges::find(engine_define_names, name) != std::end(engine_define_names)) {
			return std::format("'{}' is a macro the engine or a material defines", name);
		}
		return {};
	}

	// Why `name` cannot be a member of the block, or empty.
	std::string reserved_name_reason(std::string_view name)
	{
		if (name.starts_with('_')) {
			return std::format("'{}' starts with _: param_{} would hold __, which GLSL keeps for itself", name, name);
		}
		if (name.starts_with("USE_")) {
			return std::format("'{}' is a macro the engine or a material defines", name);
		}
		return taken_name_reason(name);
	}

	// The macros the engine sets by itself, beside engine_define_names: a map must not turn them on.
	constexpr std::string_view engine_switches[] = { "LINEAR_OUTPUT", "PREMULTIPLIED_TEXTURE", "USE_ANIMATION" };

	// Why `name` cannot be the define of a map, or empty.
	std::string map_define_reason(std::string_view name)
	{
		if (!is_glsl_identifier(name) || name.starts_with("GL_") || name == "defined") {
			return "the define of a sampler is an identifier: letters, digits and _, no gl_ or GL_ prefix, no __, not \"defined\"";
		}
		if (std::ranges::find(engine_switches, name) != std::end(engine_switches) || name.starts_with("PASS_PARAM_")) {
			return std::format("'{}' is a macro the engine sets itself", name);
		}
		return taken_name_reason(name);
	}

	// The value of a float as the file shows it: the double of its shortest text, so 0.01f is written 0.01.
	json::value float_value(float value)
	{
		return json::value(desc::float_json_number(value));
	}

	// A number that is a finite float: 1e39 is none, it would be infinite in the block.
	std::optional<float> number_of(const json::value& value)
	{
		if (!value.is_number()) {
			return std::nullopt;
		}
		const float number = static_cast<float>(value.to_number<double>());
		if (!std::isfinite(number)) {
			return std::nullopt;
		}
		return number;
	}

	// A number for one component, an array of numbers for more.
	std::optional<std::vector<float>> floats_of(const json::value& value)
	{
		if (const auto one = number_of(value)) {
			return std::vector<float>{ *one };
		}
		if (!value.is_array()) {
			return std::nullopt;
		}
		std::vector<float> out;
		for (const json::value& item : value.as_array()) {
			const auto number = number_of(item);
			if (!number) {
				return std::nullopt;
			}
			out.push_back(*number);
		}
		return out;
	}

	json::value floats_value(const std::vector<float>& values, bool as_array)
	{
		if (!as_array && values.size() == 1) {
			return float_value(values.front());
		}
		json::array array;
		array.reserve(values.size());
		for (const float value : values) {
			array.push_back(float_value(value));
		}
		return json::value(std::move(array));
	}

	constexpr std::string_view parameter_keys[] = { "name", "type", "default", "range", "label" };

	std::string_view text_of(const json::string& text)
	{
		return std::string_view(text.data(), text.size());
	}

	// One entry; `taken` holds the names of the usable entries before it. Every problem is reported; an entry that cannot be
	// a member of the block is not usable and keeps its JSON to be written back.
	rnd::shader_parameter read_parameter(const json::value& in, const std::string& pointer, const std::vector<std::string>& taken)
	{
		rnd::shader_parameter out;
		const auto warn = [&](std::string_view where, std::string message) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer + std::string{ where }, std::move(message));
		};
		// Only an entry that is no member is written back as read: a usable one is written from its fields, so an edit of
		// them (the material window, a module) is what the save keeps.
		const auto unusable = [&](std::string_view where, std::string message) {
			warn(where, std::move(message));
			out.usable = false;
			out.written = in;
			return out;
		};
		if (!in.is_object()) {
			return unusable("", "a parameter is an object: {\"name\", \"type\", \"default\"}");
		}
		const json::object& object = in.as_object();
		for (const auto& entry : object) {
			const std::string_view key(entry.key().data(), entry.key().size());
			if (std::ranges::find(parameter_keys, key) == std::end(parameter_keys)) {
				warn("/" + res::json_pointer_token(key), std::format("unknown key '{}' of a parameter", key));
			}
		}
		const json::value* name = object.if_contains("name");
		if (!name || !name->is_string() || !is_glsl_identifier(text_of(name->as_string()))) {
			return unusable("/name", "the name of a parameter is a GLSL identifier: letters, digits and _, no gl_ prefix, no __");
		}
		out.name = std::string(text_of(name->as_string()));
		if (const std::string reason = reserved_name_reason(out.name); !reason.empty()) {
			return unusable("/name", reason);
		}
		if (std::ranges::find(taken, out.name) != taken.end()) {
			return unusable("/name", std::format("the parameter '{}' is declared twice", out.name));
		}
		const json::value* type = object.if_contains("type");
		const auto known = type && type->is_string()
			? std::ranges::find(parameter_types, text_of(type->as_string()), &parameter_type_name::word)
			: parameter_types.end();
		if (known == parameter_types.end()) {
			return unusable("/type", std::format("the type of '{}' is float, vec2, vec3, vec4 or color", out.name));
		}
		out.type = known->type;
		out.color = known->color;
		// phong_model_lib.frag reads these names with their phong types, also in the z prepass of any material.
		const auto phong = std::ranges::find(rnd::phong_params, std::string_view{ out.name }, &rnd::param_decl::name);
		if (phong != std::end(rnd::phong_params) && phong->type != out.type) {
			return unusable("/type", std::format("'{}' is a {} in the engine's phong library", out.name, rnd::param_type_name(phong->type)));
		}
		const std::size_t components = component_count(out.type);
		if (const json::value* value = object.if_contains("default")) {
			const auto floats = floats_of(*value);
			if (!floats || floats->size() != components) {
				return unusable("/default", std::format("the default of '{}' is {} finite number{}", out.name, components, components == 1 ? "" : "s"));
			}
			out.default_value = *floats;
		} else {
			out.default_value.assign(components, 0.0f);
		}
		if (const json::value* range = object.if_contains("range")) {
			const auto floats = floats_of(*range);
			const bool shape = floats && range->is_array() && (floats->size() == 2 || floats->size() == 3);
			if (!shape || (*floats)[0] > (*floats)[1] || (floats->size() == 3 && (*floats)[2] <= 0.0f)) {
				warn("/range", std::format("the range of '{}' is [min, max] or [min, max, step] of finite numbers, min not above max, step above 0", out.name));
			} else {
				out.range = *floats;
				const auto outside = std::ranges::any_of(out.default_value, [&](float v) { return v < out.range[0] || v > out.range[1]; });
				if (outside) {
					warn("/default", std::format("the default of '{}' is outside its range", out.name));
				}
			}
		}
		if (const json::value* label = object.if_contains("label")) {
			if (label->is_string()) {
				out.label = std::string(text_of(label->as_string()));
			} else {
				warn("/label", "a label is a string");
			}
		}
		return out;
	}

	constexpr std::string_view sampler_keys[] = { "slot", "name", "label", "type", "color", "define" };

	// One entry of "samplers"; `slots`, `names` and `defines` hold those of the usable entries before it.
	rnd::shader_sampler read_sampler(const json::value& in, const std::string& pointer, const std::vector<std::uint32_t>& slots,
		const std::vector<std::string>& names, const std::vector<std::string>& defines)
	{
		rnd::shader_sampler out;
		const auto warn = [&](std::string_view where, std::string message) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer + std::string{ where }, std::move(message));
		};
		const auto unusable = [&](std::string_view where, std::string message) {
			warn(where, std::move(message));
			out.usable = false;
			out.written = in;
			return out;
		};
		if (!in.is_object()) {
			return unusable("", "a sampler is an object: {\"slot\", \"name\", \"label\", \"type\", \"color\", \"define\"}");
		}
		const json::object& object = in.as_object();
		for (const auto& entry : object) {
			const std::string_view key(entry.key().data(), entry.key().size());
			if (std::ranges::find(sampler_keys, key) == std::end(sampler_keys)) {
				warn("/" + res::json_pointer_token(key), std::format("unknown key '{}' of a sampler", key));
			}
		}
		const json::value* slot = object.if_contains("slot");
		const std::int64_t* number = slot ? slot->if_int64() : nullptr;
		const std::uint64_t* unsigned_number = slot ? slot->if_uint64() : nullptr;
		const std::int64_t value = number ? *number : unsigned_number && *unsigned_number <= rnd::bindings::material_texture_count ? static_cast<std::int64_t>(*unsigned_number) : -1;
		if (value < 0 || value >= static_cast<std::int64_t>(rnd::bindings::material_texture_count)) {
			return unusable("/slot", std::format("the slot of a sampler is a whole number from 0 to {}", rnd::bindings::material_texture_count - 1));
		}
		out.slot = static_cast<std::uint32_t>(value);
		if (std::ranges::find(slots, out.slot) != slots.end()) {
			return unusable("/slot", std::format("the slot {} is declared twice", out.slot));
		}
		const json::value* name = object.if_contains("name");
		if (!name || !name->is_string() || !is_glsl_identifier(text_of(name->as_string()))) {
			return unusable("/name", "the name of a sampler is an identifier: letters, digits and _, no gl_ prefix, no __");
		}
		out.name = std::string(text_of(name->as_string()));
		if (std::ranges::find(names, out.name) != names.end()) {
			return unusable("/name", std::format("the sampler '{}' is declared twice", out.name));
		}
		if (const json::value* label = object.if_contains("label")) {
			if (label->is_string()) {
				out.label = std::string(text_of(label->as_string()));
			} else {
				warn("/label", "a label is a string");
			}
		}
		if (const json::value* type = object.if_contains("type")) {
			const json::string* text = type->if_string();
			if (text && text_of(*text) == rnd::sampler_type_name(rnd::sampler_type::texture_2d)) {
				out.type = rnd::sampler_type::texture_2d;
			} else if (text && text_of(*text) == rnd::sampler_type_name(rnd::sampler_type::texture_cube)) {
				out.type = rnd::sampler_type::texture_cube;
			} else if (text && text_of(*text) == rnd::sampler_type_name(rnd::sampler_type::normal_map)) {
				out.type = rnd::sampler_type::normal_map;
			} else {
				warn("/type", "the type of a sampler is \"2d\", \"cube\" or \"normal\"; it is read as \"2d\" and the entry is written back as it is");
				out.written = in;
			}
		}
		if (const json::value* color = object.if_contains("color")) {
			if (color->is_bool()) {
				out.color = color->as_bool();
			} else {
				warn("/color", "color is true for a texture of colours, false for one of data; the slot's own is used and the entry is written back as it is");
				out.written = in;
			}
		}
		if (const json::value* define = object.if_contains("define")) {
			const json::string* text = define->if_string();
			std::string reason = text ? map_define_reason(text_of(*text)) : std::string{ "the define of a sampler is a string" };
			if (reason.empty() && std::ranges::find(defines, text_of(*text)) != defines.end()) {
				reason = std::format("the define '{}' is that of another sampler", text_of(*text));
			}
			if (reason.empty()) {
				out.define = std::string(text_of(*text));
			} else {
				warn("/define", reason + "; it is not used and the entry is written back as it is");
				out.written = in;
			}
		}
		return out;
	}

	// "NAME" of "NAME" or "NAME VALUE".
	bool names_macro(const std::vector<std::string>& defines, std::string_view name)
	{
		return std::ranges::any_of(defines, [name](const std::string& define) { return std::string_view{ define }.substr(0, define.find_first_of(" \t")) == name; });
	}

	// Why the define of a map cannot be `name` in this shader, or empty.
	std::string map_define_clash(const rnd::shader_desc& shader, const rnd::material_block& block, std::string_view name)
	{
		const auto holds = [name](const rnd::material_block& in) {
			return std::ranges::find(in.members, name, &rnd::material_block_member::name) != in.members.end();
		};
		// It would replace the member's name.
		if (holds(block) || holds(*rnd::shared_phong_block())) return std::format("'{}' is a parameter of the material", name);
		// It would be on without a map.
		if (names_macro(shader.defines, name)) return std::format("'{}' is one of the shader's own \"defines\"", name);
		// It would turn the code of the pass on in every pass.
		for (const auto& [mode, entry] : shader.passes) {
			if (names_macro(entry.defines, name)) return std::format("'{}' is a define of the pass '{}'", name, mode);
		}
		return {};
	}

	void check_map_defines(rnd::shader_desc& shader, const json::object& data)
	{
		const rnd::material_block block = shader.material();
		const json::value* list = data.if_contains("samplers");
		const json::array* file = list ? list->if_array() : nullptr;
		for (std::size_t index = 0; index < shader.samplers.size(); ++index) {
			rnd::shader_sampler& sampler = shader.samplers[index];
			const std::string clash = sampler.define.empty() ? std::string{} : map_define_clash(shader, block, sampler.define);
			if (clash.empty()) {
				continue;
			}
			res::report_load_warning(res::diagnostic_kind::schema, std::format("/samplers/{}/define", index),
				clash + "; it is not used and the entry is written back as it is");
			if (file && index < file->size()) {
				sampler.written = (*file)[index];
			} else if (sampler.written.is_null()) {
				sampler.written = rnd::shader_samplers_to_json({ sampler }).as_array().front();
			}
			sampler.define.clear();
		}
	}

	void check_stage(const res::tag& stage, const std::string& pointer, std::string_view key, std::string_view extension, bool required)
	{
		if (!stage.is_valid()) {
			if (required) {
				res::report_load_warning(res::diagnostic_kind::schema, pointer, std::format("the {} stage is missing", key));
			}
			return;
		}
		if (stage.extension() != extension) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer,
				std::format("'{}' is not a .{} file, which the {} stage needs", stage.view(), extension, key));
		}
	}
}

json::value rnd::shader_parameters_to_json(const std::vector<shader_parameter>& parameters)
{
	json::array array;
	array.reserve(parameters.size());
	for (const shader_parameter& parameter : parameters) {
		if (!parameter.written.is_null()) {
			array.push_back(parameter.written);
			continue;
		}
		json::object object;
		object["name"] = parameter.name;
		object["type"] = type_word(parameter);
		object["default"] = floats_value(parameter.default_value, component_count(parameter.type) > 1);
		if (!parameter.range.empty()) {
			object["range"] = floats_value(parameter.range, true);
		}
		if (!parameter.label.empty()) {
			object["label"] = parameter.label;
		}
		array.push_back(json::value(std::move(object)));
	}
	return json::value(std::move(array));
}

bool rnd::shader_parameters_from_json(std::vector<shader_parameter>& parameters, const json::value& in, std::string_view pointer)
{
	if (!in.is_array()) {
		return false;
	}
	std::vector<shader_parameter> read;
	std::vector<std::string> taken;
	read.reserve(in.as_array().size());
	for (std::size_t index = 0; index < in.as_array().size(); ++index) {
		shader_parameter parameter = read_parameter(in.as_array()[index], std::format("{}/{}", pointer, index), taken);
		if (parameter.usable) {
			taken.push_back(parameter.name);
		}
		read.push_back(std::move(parameter));
	}
	parameters = std::move(read);
	return true;
}

std::string_view rnd::sampler_type_name(sampler_type type)
{
	switch (type) {
	case sampler_type::texture_2d: return "2d";
	case sampler_type::texture_cube: return "cube";
	case sampler_type::normal_map: return "normal";
	}
	return "2d";
}

json::value rnd::shader_samplers_to_json(const std::vector<shader_sampler>& samplers)
{
	json::array array;
	array.reserve(samplers.size());
	for (const shader_sampler& sampler : samplers) {
		if (!sampler.written.is_null()) {
			array.push_back(sampler.written);
			continue;
		}
		json::object object;
		object["slot"] = static_cast<std::int64_t>(sampler.slot);
		object["name"] = sampler.name;
		if (!sampler.label.empty()) {
			object["label"] = sampler.label;
		}
		if (sampler.type != sampler_type::texture_2d) {
			object["type"] = std::string(sampler_type_name(sampler.type));
		}
		if (sampler.color) {
			object["color"] = *sampler.color;
		}
		if (!sampler.define.empty()) {
			object["define"] = sampler.define;
		}
		array.push_back(json::value(std::move(object)));
	}
	return json::value(std::move(array));
}

bool rnd::shader_samplers_from_json(std::vector<shader_sampler>& samplers, const json::value& in, std::string_view pointer)
{
	if (!in.is_array()) {
		return false;
	}
	std::vector<shader_sampler> read;
	std::vector<std::uint32_t> slots;
	std::vector<std::string> names;
	std::vector<std::string> defines;
	read.reserve(in.as_array().size());
	for (std::size_t index = 0; index < in.as_array().size(); ++index) {
		shader_sampler sampler = read_sampler(in.as_array()[index], std::format("{}/{}", pointer, index), slots, names, defines);
		if (sampler.usable) {
			slots.push_back(sampler.slot);
			names.push_back(sampler.name);
			if (!sampler.define.empty()) defines.push_back(sampler.define);
		}
		read.push_back(std::move(sampler));
	}
	samplers = std::move(read);
	return true;
}

const std::vector<rnd::shader_sampler>& rnd::phong_samplers()
{
	// The normal map has no define here: a mesh without tangents has no normal at all under USE_NORMAL_MAP, so a person turns
	// that one on.
	static const std::vector<shader_sampler> samplers{
		{ .slot = bindings::diffuse_slot, .name = "diffuse", .label = "Diffuse", .define = "USE_TXM_AS_DIFFUSE" },
		{ .slot = bindings::specular_slot, .name = "specular", .label = "Specular", .define = "USE_SPECULAR_MAP" },
		{ .slot = bindings::normal_slot, .name = "normal", .label = "Normal" },
	};
	return samplers;
}

std::string_view rnd::map_define(const shader_desc* shader, std::uint32_t slot)
{
	const shader_sampler* sampler = shader ? shader->sampler(slot) : nullptr;
	if (sampler && (!sampler->define.empty() || sampler->type == sampler_type::texture_cube)) {
		return sampler->define;
	}
	const auto& phong = phong_samplers();
	const auto found = std::ranges::find(phong, slot, &shader_sampler::slot);
	if (found == phong.end() || (shader && std::ranges::any_of(shader->samplers, [&](const shader_sampler& other) {
		return other.usable && other.define == found->define;
	}))) {
		return {};
	}
	return found->define;
}

std::string rnd::shader_desc::display_name() const
{
	if (!name.empty()) {
		return name;
	}
	std::string file{ get_tag().name() };
	constexpr std::string_view suffix = ".shader.desc";
	if (file.ends_with(suffix)) {
		file.resize(file.size() - suffix.size());
	}
	return file;
}

const rnd::shader_sampler* rnd::shader_desc::sampler(std::uint32_t slot) const
{
	const auto found = std::ranges::find_if(samplers, [&](const shader_sampler& s) { return s.usable && s.slot == slot; });
	return found != samplers.end() ? &*found : nullptr;
}

rnd::material_block rnd::shader_desc::material() const
{
	std::vector<material_block_member> members;
	members.reserve(parameters.size());
	for (const shader_parameter& parameter : parameters) {
		if (parameter.usable) {
			members.push_back({ parameter.name, parameter.type, 0, parameter.color });
		}
	}
	material_block block = layout_material_block(std::move(members));
	block.declared_in = get_tag();
	return block;
}

rnd::shader_config rnd::shader_desc::config(const std::vector<std::string>& extra_defines) const
{
	shader_config out;
	out.cdata.material = material();
	out.cdata.program = shader_config::shader_program_data::build();
	out.cdata.program.set_vertex_shader(vertex);
	out.cdata.program.set_fragment_shader(fragment);
	out.cdata.program.set_geometry_shader(geometry);

	std::vector<std::string> merged;
	merged.reserve(defines.size() + extra_defines.size());
	for (const std::string& own : defines) {
		const std::string_view name = define_name(own);
		const auto conflict = std::ranges::find_if(extra_defines, [&](const std::string& extra) {
			return extra != own && define_name(extra) == name;
		});
		if (conflict != extra_defines.end()) {
			egLOG_WARN("render/shader", "'{}': the define '{}' of the shader and '{}' of the material name the same macro, the material's is used",
				get_tag().view(), own, *conflict);
			continue;
		}
		merged.push_back(own);
	}
	merged.insert(merged.end(), extra_defines.begin(), extra_defines.end());
	std::ranges::sort(merged);
	const auto [first, last] = std::ranges::unique(merged);
	merged.erase(first, last);
	out.cdata.defines = std::move(merged);
	return out;
}

void rnd::shader_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	desc::schema_desc<shader_desc, desc::schema_kind::desc>::deserialize(desc_system, data);
	// The promise is about a vertex stage: one of its own does not inherit what a __parent said of another.
	if ((data.contains("vertex") || data.contains("geometry")) && !data.contains("culling")) culling = shader_culling::none;
	check_stage(vertex, "/vertex", "vertex", "vert", true);
	check_stage(fragment, "/fragment", "fragment", "frag", true);
	check_stage(geometry, "/geometry", "geometry", "geom", false);
	check_override_keys(data);
	check_pass_entry_keys(data);
	check_map_defines(*this, data);
	for (const auto& [name, stages] : backends) {
		const std::string pointer = "/backends/" + res::json_pointer_token(name);
		if (std::ranges::find(k_shader_backends, std::string_view{ name }) == std::end(k_shader_backends)) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer, unknown_backend_reason(name));
		}
		if (!stages.vertex.is_valid() && !stages.fragment.is_valid() && !stages.geometry.is_valid()) {
			res::report_load_warning(res::diagnostic_kind::schema, pointer, "the override names no stage");
			continue;
		}
		check_stage(stages.vertex, pointer + "/vertex", "vertex", "vert", false);
		check_stage(stages.fragment, pointer + "/fragment", "fragment", "frag", false);
		check_stage(stages.geometry, pointer + "/geometry", "geometry", "geom", false);
	}
}

rnd::shader_stage_sources rnd::shader_desc::stages_for(std::string_view backend) const
{
	shader_stage_sources out{ .vertex = vertex, .fragment = fragment, .geometry = geometry };
	const auto found = backends.find(backend);
	if (found == backends.end()) {
		return out;
	}
	const shader_stage_sources& over = found->second;
	if (over.vertex.is_valid()) {
		out.vertex = over.vertex;
	}
	if (over.fragment.is_valid()) {
		out.fragment = over.fragment;
	}
	if (over.geometry.is_valid()) {
		out.geometry = over.geometry;
	}
	return out;
}

const rnd::shader_pass_entry* rnd::shader_desc::pass(std::string_view mode) const
{
	const auto found = passes.find(mode);
	return found == passes.end() ? nullptr : &found->second;
}
