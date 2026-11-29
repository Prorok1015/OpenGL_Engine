#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	// What the material holds for `name`: its four phong fields by name, until a material keeps its values by name (#1461).
	std::optional<rnd::param_value> material_value(const rnd::material_desc& mat, std::string_view name)
	{
		if (name == "albedo") return rnd::param_value{ glm::vec4(mat.albedo) };
		if (name == "emissive") return rnd::param_value{ glm::vec4(mat.emissive) };
		if (name == "shininess") return rnd::param_value{ mat.shininess };
		if (name == "alpha_cutoff") return rnd::param_value{ mat.alpha_cutoff };
		return std::nullopt;
	}

	rnd::param_type type_of(const rnd::param_value& value)
	{
		return static_cast<rnd::param_type>(value.index());
	}

	rnd::param_value value_of(rnd::param_type type, const std::vector<float>& floats)
	{
		const auto at = [&](std::size_t index) { return index < floats.size() ? floats[index] : 0.0f; };
		switch (type) {
		case rnd::param_type::f32: return at(0);
		case rnd::param_type::vec2: return glm::vec2(at(0), at(1));
		case rnd::param_type::vec3: return glm::vec3(at(0), at(1), at(2));
		case rnd::param_type::vec4: return glm::vec4(at(0), at(1), at(2), at(3));
		}
		return 0.0f;
	}

	// The declared default of `name`; zeros when the desc is not at hand.
	rnd::param_value declared_default(const rnd::shader_desc* desc, const rnd::material_block_member& member)
	{
		if (desc) {
			const auto found = std::ranges::find_if(desc->parameters, [&](const rnd::shader_parameter& parameter) {
				return parameter.usable && parameter.name == member.name;
			});
			if (found != desc->parameters.end()) {
				return value_of(member.type, found->default_value);
			}
		}
		return value_of(member.type, {});
	}

	// The block filled with its defaults: the declared ones, phong's for a shader that declares none.
	std::vector<std::byte> default_block(const rnd::material_block& block, const rnd::shader_desc* desc)
	{
		if (block.empty()) {
			const rnd::material_params defaults;
			const auto bytes = std::as_bytes(std::span{ &defaults, 1 });
			return { bytes.begin(), bytes.end() };
		}
		std::vector<rnd::named_param> values;
		values.reserve(block.members.size());
		for (const rnd::material_block_member& member : block.members) {
			values.push_back({ member.name, declared_default(desc, member) });
		}
		const std::vector<rnd::param_decl> decls = rnd::param_decls_of(block);
		rnd::packed_params packed = rnd::pack_params(decls, block.size, values);
		return packed.ok() ? std::move(packed.bytes) : std::vector<std::byte>(block.size, std::byte{ 0 });
	}

	// What a compiler gives (#1461): the bytes of the block of cdata.material (phong's when it is empty), or none for a shader
	// that declares none. A compiler that gives fewer, a module's included, has the rest filled from the declared defaults.
	void fill_material_params(std::vector<std::byte>& bytes, const rnd::material_block& block, const rnd::shader_desc* desc, std::string_view material)
	{
		if (bytes.empty() && block.empty()) {
			return;
		}
		const std::vector<std::byte> defaults = default_block(block, desc);
		if (bytes.size() >= defaults.size()) {
			return;
		}
		egLOG_WARN("render/material", "'{}': the material compiler gave {} bytes of MaterialParams, the block is {}: the rest are the defaults",
			material, bytes.size(), defaults.size());
		bytes.insert(bytes.end(), defaults.begin() + static_cast<std::ptrdiff_t>(bytes.size()), defaults.end());
	}

	// The MaterialParams bytes of `mat` for the block its shader declares; a shader that declares none gets the phong
	// block, which a hand-written MaterialParams still reads (#1507).
	std::vector<std::byte> pack_material_params(const rnd::material_desc& mat, const rnd::material_block& block, const rnd::shader_desc* desc)
	{
		if (block.empty()) {
			const rnd::named_param values[] = {
				{ "albedo", glm::vec4(mat.albedo) },
				{ "emissive", glm::vec4(mat.emissive) },
				{ "shininess", mat.shininess },
				{ "alpha_cutoff", mat.alpha_cutoff },
			};
			rnd::packed_params packed = rnd::pack_params(rnd::phong_params, sizeof(rnd::material_params), values);
			ASSERT_MSG(packed.ok(), "the phong params schema does not match what the material compiler gives: {}", packed.error);
			return std::move(packed.bytes);
		}
		std::vector<rnd::named_param> values;
		values.reserve(block.members.size());
		for (const rnd::material_block_member& member : block.members) {
			std::optional<rnd::param_value> value = material_value(mat, member.name);
			if (value && type_of(*value) != member.type) {
				egLOG_WARN("render/material", "'{}': the shader declares '{}' as a {}, the material gives a {}: the default is used",
					mat.get_tag().view(), member.name, rnd::param_type_name(member.type), rnd::param_type_name(type_of(*value)));
				value.reset();
			}
			values.push_back({ member.name, value ? *value : declared_default(desc, member) });
		}
		const std::vector<rnd::param_decl> decls = rnd::param_decls_of(block);
		rnd::packed_params packed = rnd::pack_params(decls, block.size, values);
		if (!packed.ok()) {
			egLOG_WARN("render/material", "'{}': the MaterialParams block could not be packed: {}", mat.get_tag().view(), packed.error);
			return std::vector<std::byte>(block.size, std::byte{ 0 });
		}
		return std::move(packed.bytes);
	}
}

rnd::material_shader_state rnd::read_material_shader(const material_desc& mat)
{
	material_shader_state state;
	state.desc = mat.shader.get();
	state.failed = !state.desc && mat.shader.has_error();
	return state;
}

rnd::shader_config rnd::default_material_compiler::compile(const material_desc& mat, const material_compile_context& ctx)
{
	ASSERT_MSG(ctx.textures, "material_compile_context.textures must be set");

	// --- runtime_data: resolve the samplers, pack the MaterialParams block ---
	rnd::shader_config::runtime_data rdata;
	rdata.samplers.resize(mat.samplers_textures.size());
	for (std::size_t idx = 0; idx < mat.samplers_textures.size(); ++idx)
	{
		if (mat.samplers_textures[idx].is_valid()) {
			rdata.samplers[idx] = ctx.textures->require(mat.samplers_textures[idx]);
		} else {
			rdata.samplers[idx] = texture_id{};
		}
	}

	// --- constant_data: the program and defines of the shader desc, with the material's defines ---
	// An empty program is not drawn (no stage loads). build_compiled_material rebuilds while the shader is still loading.
	rnd::shader_config::constant_data cdata;
	const material_shader_state shader = ctx.shader ? *ctx.shader : read_material_shader(mat);
	if (shader.desc) {
		cdata = shader.desc->config(mat.defines).cdata;
	} else {
		cdata.defines = mat.defines;
		// A shader that failed to load is reported by material_instance_cache, once per material (#1273).
		if (!mat.shader.is_valid()) {
			egLOG_WARN("render/material", "'{}' has no shader, it is not drawn", mat.get_tag().view());
		}
	}

	rdata.material_params = pack_material_params(mat, cdata.material, shader.desc.get());

	// --- former extractor mutations, now driven by the compile context ---
	if (ctx.has_skinning) {
		cdata.defines.push_back("USE_ANIMATION");
	}

	return rnd::shader_config{ cdata, rdata };
}

namespace
{
	bool defines_name(const std::vector<std::string>& defines, std::string_view name)
	{
		return std::ranges::any_of(defines, [name](const std::string& define) {
			return define == name || (define.size() > name.size() && define.starts_with(name) && define[name.size()] == ' ');
		});
	}

	// Here and not in a compiler, so a module's own compiler keeps the test too (#1439). A cutoff of 0 discards nothing, and a
	// shader that splits by alpha itself has no use for it: neither gets a variant of its own.
	void add_alpha_test(rnd::shader_config::constant_data& cdata, const rnd::material_desc& mat)
	{
		if (mat.alpha_cutoff <= 0.0f || defines_name(cdata.defines, rnd::k_alpha_split_define) || defines_name(cdata.defines, rnd::k_alpha_test_define)) {
			return;
		}
		cdata.defines.emplace_back(rnd::k_alpha_test_define);
	}
}

std::shared_ptr<rnd::compiled_material> rnd::build_compiled_material(
	material_compiler_interface& compiler, shader_config_cache& variants, texture_manager& textures,
	std::shared_ptr<const material_desc> mat, bool skinned)
{
	ASSERT_MSG(mat, "build_compiled_material needs a loaded material");
	const material_shader_state shader = read_material_shader(*mat);
	return build_compiled_material(compiler, variants, textures, std::move(mat), skinned, shader);
}

std::shared_ptr<rnd::compiled_material> rnd::build_compiled_material(
	material_compiler_interface& compiler, shader_config_cache& variants, texture_manager& textures,
	std::shared_ptr<const material_desc> mat, bool skinned, const material_shader_state& shader)
{
	ASSERT_MSG(mat, "build_compiled_material needs a loaded material");
	auto out = std::make_shared<compiled_material>();
	out->source = mat;
	out->skinned = skinned;
	out->texture_generation = textures.generation();

	rnd::shader_config cfg = compiler.compile(*mat, material_compile_context{ &textures, skinned, shader });
	fill_material_params(cfg.rdata.material_params, cfg.cdata.material, shader.desc.get(), mat->get_tag().view());
	add_alpha_test(cfg.cdata, *mat);
	out->base = variants.intern(cfg.cdata);
	out->opaque = variants.intern(cfg.cdata, pass_define_opaque);
	out->runtime = std::move(cfg.rdata);

	// A failed shader is final: rebuilding would only log the same error every frame.
	if (mat->shader.is_valid() && !shader.desc && !shader.failed) {
		out->complete = false;
	}
	for (std::size_t idx = 0; idx < mat->samplers_textures.size(); ++idx) {
		if (mat->samplers_textures[idx].is_valid() && !textures.is_ready(out->runtime.samplers[idx])) {
			out->complete = false;
		}
	}
	return out;
}
