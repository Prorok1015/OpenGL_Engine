#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/rnd_color_space.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <type_traits>
#include <glm/gtc/type_ptr.hpp>

namespace {
	using namespace rnd;

	param_type type_of(const param_value& value)
	{
		switch (value.index()) {
		case 0: return param_type::f32;
		case 1: return param_type::vec2;
		case 2: return param_type::vec3;
		default: return param_type::vec4;
		}
	}

	std::string_view type_name(param_type type)
	{
		return rnd::param_type_name(type);
	}

	std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment)
	{
		return (value + alignment - 1) / alignment * alignment;
	}

	void write_value(std::byte* at, const param_value& value)
	{
		std::visit([at](const auto& v) {
			using value_type = std::decay_t<decltype(v)>;
			if constexpr (std::is_same_v<value_type, float>) {
				std::memcpy(at, &v, sizeof(float));
			} else {
				std::memcpy(at, glm::value_ptr(v), sizeof(value_type));
			}
		}, value);
	}

	void decode_color(std::byte* at)
	{
		glm::vec4 color;
		std::memcpy(&color, at, sizeof(color));
		color = rnd::linear_of(color);
		std::memcpy(at, &color, sizeof(color));
	}
}

rnd::packed_params rnd::pack_params(std::span<const param_decl> schema, std::size_t block_size, std::span<const named_param> values)
{
	packed_params result;
	if (!is_std140_schema(schema, block_size)) {
		result.error = std::format("the params schema does not fit a std140 block of {} bytes\n", block_size);
		return result;
	}
	result.bytes.assign(block_size, std::byte{ 0 });

	for (const param_decl& decl : schema) {
		const auto found = std::find_if(values.begin(), values.end(), [&](const named_param& v) { return v.name == decl.name; });
		if (found == values.end()) {
			result.error += std::format("no value for '{}'\n", decl.name);
		} else if (type_of(found->value) != decl.type) {
			result.error += std::format("'{}' is a {} in the schema, the value is a {}\n", decl.name, type_name(decl.type), type_name(type_of(found->value)));
		} else {
			write_value(result.bytes.data() + decl.offset, found->value);
		}
	}
	for (const named_param& value : values) {
		const bool declared = std::any_of(schema.begin(), schema.end(), [&](const param_decl& d) { return d.name == value.name; });
		if (!declared) {
			result.error += std::format("'{}' is not in the schema\n", value.name);
		}
	}
	return result;
}

std::string_view rnd::param_type_name(param_type type) noexcept
{
	switch (type) {
	case param_type::f32: return "float";
	case param_type::vec2: return "vec2";
	case param_type::vec3: return "vec3";
	case param_type::vec4: return "vec4";
	}
	return "?";
}

rnd::material_block rnd::layout_material_block(std::vector<material_block_member> members)
{
	material_block block;
	std::uint32_t end = 0;
	for (material_block_member& member : members) {
		member.offset = align_up(end, param_alignment(member.type));
		end = member.offset + param_size(member.type);
	}
	block.members = std::move(members);
	block.size = block.members.empty() ? 0 : align_up(end, 16);
	block.layout = material_layout_key(block.members);
	return block;
}

std::uint64_t rnd::material_layout_key(std::span<const material_block_member> members) noexcept
{
	std::uint64_t key = 0xcbf29ce484222325ull;
	const auto add = [&key](std::uint8_t byte) {
		key ^= byte;
		key *= 0x100000001b3ull;
	};
	for (const material_block_member& member : members) {
		for (const char c : member.name) {
			add(static_cast<std::uint8_t>(c));
		}
		add(0);
		add(static_cast<std::uint8_t>(member.type));
		for (std::uint32_t shift = 0; shift < 32; shift += 8) {
			add(static_cast<std::uint8_t>(member.offset >> shift));
		}
	}
	return key;
}

std::optional<rnd::object_param_place> rnd::object_param_place_of(const material_block& block, std::string_view name) noexcept
{
	for (std::size_t i = 0; i < block.members.size(); ++i) {
		const material_block_member& member = block.members[i];
		if (member.name != name) {
			continue;
		}
		const std::uint32_t size = param_size(member.type);
		if (member.offset + size > object_param_bytes) {
			return std::nullopt;
		}
		// At most 28 floats lie in those bytes, so the index is a bit of the mask.
		return object_param_place{ member.offset, size, static_cast<std::uint32_t>(i) };
	}
	return std::nullopt;
}

void rnd::decode_block_colors(const material_block& block, std::span<std::byte> bytes)
{
	for (const material_block_member& member : block.members) {
		if (member.color && member.type == param_type::vec4 && member.offset + sizeof(glm::vec4) <= bytes.size()) {
			decode_color(bytes.data() + member.offset);
		}
	}
}

void rnd::decode_object_colors(const material_block& block, std::uint32_t mask, std::span<glm::vec4, object_param_vectors> values)
{
	for (const material_block_member& member : block.members) {
		if (!member.color || member.type != param_type::vec4) {
			continue;
		}
		const std::optional<object_param_place> place = object_param_place_of(block, member.name);
		if (place && (mask & (1u << place->bit)) != 0) {
			decode_color(std::as_writable_bytes(values).data() + place->offset);
		}
	}
}

rnd::material_block rnd::phong_material_block()
{
	std::vector<material_block_member> members;
	members.reserve(std::size(phong_params));
	for (const param_decl& decl : phong_params) {
		members.push_back({ std::string{ decl.name }, decl.type, 0, decl.type == param_type::vec4 });
	}
	return layout_material_block(std::move(members));
}

const std::shared_ptr<const rnd::material_block>& rnd::shared_phong_block()
{
	static const std::shared_ptr<const material_block> block = std::make_shared<const material_block>(phong_material_block());
	return block;
}

std::uint32_t rnd::move_object_params(const material_block& from, std::uint32_t mask, std::span<const glm::vec4, object_param_vectors> values,
	const material_block& to, std::span<glm::vec4, object_param_vectors> out)
{
	const auto source = std::as_bytes(values);
	const auto target = std::as_writable_bytes(out);
	std::uint32_t moved = 0;
	for (const material_block_member& member : from.members) {
		const std::optional<object_param_place> was = object_param_place_of(from, member.name);
		if (!was || (mask & (1u << was->bit)) == 0) {
			continue;
		}
		const auto same = std::ranges::find(to.members, member.name, &material_block_member::name);
		const std::optional<object_param_place> now = object_param_place_of(to, member.name);
		if (!now || same->type != member.type) {
			continue;
		}
		std::ranges::copy(source.subspan(was->offset, was->size), target.subspan(now->offset, now->size).begin());
		moved |= 1u << now->bit;
	}
	return moved;
}

std::string rnd::material_block_glsl(const material_block& block)
{
	if (block.empty()) {
		return {};
	}
	std::string text;
	for (const material_block_member& member : block.members) {
		text += std::format("#define {}{} 1\n", material_param_macro_prefix, member.name);
	}
	text += "SNK_UBO(2, 0) uniform MaterialParams {";
	for (const material_block_member& member : block.members) {
		text += std::format(" {} {};", param_type_name(member.type), member.name);
	}
	text += " };\n";
	text += material_readers_glsl(block);
	return text;
}

std::string rnd::material_readers_glsl(const material_block& block)
{
	if (block.empty()) {
		return {};
	}
	std::string text;
	for (const material_block_member& member : block.members) {
		text += std::format("{1} snk_material_{0}() {{ return {0}; }}\n", member.name, param_type_name(member.type));
		const std::optional<object_param_place> place = object_param_place_of(block, member.name);
		if (!place) {
			text += std::format("#define {1}{0}() false\n#define {2}{0}() snk_material_{0}()\n", member.name, own_param_reader_prefix, param_reader_prefix);
			continue;
		}
		constexpr std::string_view components = "xyzw";
		text += std::format("#define {1}{0}() ((paramMask & {3}u) != 0u)\n#define {2}{0}() ({1}{0}() ? objParams[{4}].{5} : snk_material_{0}())\n",
			member.name, own_param_reader_prefix, param_reader_prefix, 1u << place->bit, place->offset / 16,
			components.substr(place->offset % 16 / 4, place->size / 4));
	}
	return text;
}

std::vector<rnd::param_decl> rnd::param_decls_of(const material_block& block)
{
	std::vector<param_decl> decls;
	decls.reserve(block.members.size());
	for (const material_block_member& member : block.members) {
		decls.push_back({ member.name, member.type, member.offset });
	}
	return decls;
}
