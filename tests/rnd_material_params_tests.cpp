#include <boost/test/unit_test.hpp>
#include <snk/render/shader/rnd_material_params.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

// The MaterialParams block of set 2: where std140 puts its members, and how the explicit params list of a shader
// turns named values into the bytes of the block (no reflection of the GLSL source involved).

namespace {

using namespace rnd;

constexpr bool schema_fits(std::initializer_list<param_decl> decls, std::size_t block_size)
{
	return is_std140_schema(std::span<const param_decl>{ decls.begin(), decls.size() }, block_size);
}

}

BOOST_AUTO_TEST_SUITE(RndMaterialParamsTests)

BOOST_AUTO_TEST_CASE(TheBlockMatchesTheStd140LayoutOfMaterialParams)
{
	// MaterialParams { vec4 albedo; vec4 emissive; float shininess; float alpha_cutoff; } is 48 bytes (a block rounds up to 16).
	static_assert(offsetof(material_params, diffuse_color) == 0);
	static_assert(offsetof(material_params, emissive_color) == 16);
	static_assert(offsetof(material_params, shininess) == 32);
	static_assert(offsetof(material_params, alpha_cutoff) == 36);
	static_assert(sizeof(material_params) == 48);
	BOOST_TEST(sizeof(material_params) % 16 == 0u);
	BOOST_TEST(is_std140_schema(phong_params, sizeof(material_params)));

	BOOST_REQUIRE(std::size(phong_params) == 4u);
	BOOST_TEST(phong_params[0].name == "albedo");
	BOOST_TEST(phong_params[0].offset == offsetof(material_params, diffuse_color));
	BOOST_TEST((phong_params[0].type == param_type::vec4));
	BOOST_TEST(phong_params[1].name == "emissive");
	BOOST_TEST(phong_params[1].offset == offsetof(material_params, emissive_color));
	BOOST_TEST(phong_params[2].name == "shininess");
	BOOST_TEST(phong_params[2].offset == offsetof(material_params, shininess));
	BOOST_TEST((phong_params[2].type == param_type::f32));
	BOOST_TEST(phong_params[3].name == "alpha_cutoff");
	BOOST_TEST(phong_params[3].offset == offsetof(material_params, alpha_cutoff));
	BOOST_TEST((phong_params[3].type == param_type::f32));
	// A material written before #1439 keeps the old rule: discard below full alpha.
	BOOST_TEST(material_params{}.alpha_cutoff == 1.f);
}

BOOST_AUTO_TEST_CASE(Std140AlignmentsAndSizes)
{
	BOOST_TEST(param_alignment(param_type::f32) == 4u);
	BOOST_TEST(param_alignment(param_type::vec2) == 8u);
	BOOST_TEST(param_alignment(param_type::vec3) == 16u);
	BOOST_TEST(param_alignment(param_type::vec4) == 16u);
	BOOST_TEST(param_size(param_type::vec3) == 12u);
	BOOST_TEST(param_size(param_type::vec4) == 16u);
}

BOOST_AUTO_TEST_CASE(ASchemaThatStd140WouldNotLayOutIsRefused)
{
	// Fine: a float may sit in the fourth component behind a vec3.
	BOOST_TEST(schema_fits({ { "a", param_type::vec3, 0 }, { "b", param_type::f32, 12 } }, 16));
	BOOST_TEST(schema_fits({ { "a", param_type::vec2, 8 }, { "b", param_type::vec2, 0 } }, 16));

	static_assert(!schema_fits({ { "a", param_type::vec4, 8 } }, 32));	// a vec4 starts at a multiple of 16
	static_assert(!schema_fits({ { "a", param_type::vec2, 4 } }, 16));	// a vec2 at a multiple of 8
	static_assert(!schema_fits({ { "a", param_type::vec4, 0 }, { "b", param_type::f32, 12 } }, 16));	// on top of each other
	static_assert(!schema_fits({ { "a", param_type::vec3, 0 }, { "b", param_type::vec3, 8 } }, 32));
	static_assert(!schema_fits({ { "a", param_type::vec4, 16 } }, 16));	// past the end
	static_assert(!schema_fits({ { "a", param_type::f32, 0 } }, 20));	// block not a multiple of 16
	static_assert(!schema_fits({ { "a", param_type::f32, 0 } }, 0));
	static_assert(!schema_fits({ { "a", param_type::f32, 0 }, { "a", param_type::f32, 4 } }, 16));	// one name twice
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(NamedValuesLandAtTheOffsetsOfTheSchema)
{
	const named_param values[] = {
		{ "shininess", 64.f },
		{ "alpha_cutoff", 0.25f },
		{ "albedo", glm::vec4{ 0.1f, 0.2f, 0.3f, 0.4f } },
		{ "emissive", glm::vec4{ 0.5f, 0.6f, 0.7f, 0.8f } },
	};
	const packed_params packed = pack_params(phong_params, sizeof(material_params), values);
	BOOST_TEST(packed.ok());
	BOOST_REQUIRE(packed.bytes.size() == sizeof(material_params));

	material_params expected;
	expected.diffuse_color = { 0.1f, 0.2f, 0.3f, 0.4f };
	expected.emissive_color = { 0.5f, 0.6f, 0.7f, 0.8f };
	expected.shininess = 64.f;
	expected.alpha_cutoff = 0.25f;
	BOOST_TEST(std::memcmp(packed.bytes.data(), &expected, sizeof(expected)) == 0);
	// The padding behind the floats stays zero.
	for (std::size_t i = offsetof(material_params, alpha_cutoff) + sizeof(float); i < packed.bytes.size(); ++i) {
		BOOST_REQUIRE(packed.bytes[i] == std::byte{ 0 });
	}
}

BOOST_AUTO_TEST_CASE(SmallerTypesFillTheirOwnBytesOnly)
{
	const param_decl schema[] = {
		{ "scale", param_type::vec2, 0 },
		{ "bias", param_type::vec2, 8 },
		{ "tint", param_type::vec3, 16 },
		{ "alpha", param_type::f32, 28 },
	};
	const named_param values[] = {
		{ "scale", glm::vec2{ 1.f, 2.f } },
		{ "bias", glm::vec2{ 3.f, 4.f } },
		{ "tint", glm::vec3{ 5.f, 6.f, 7.f } },
		{ "alpha", 8.f },
	};
	const packed_params packed = pack_params(schema, 32, values);
	BOOST_REQUIRE(packed.ok());
	float floats[8];
	BOOST_REQUIRE(packed.bytes.size() == sizeof(floats));
	std::memcpy(floats, packed.bytes.data(), sizeof(floats));
	for (int i = 0; i < 8; ++i) {
		BOOST_TEST(floats[i] == static_cast<float>(i + 1));
	}
}

BOOST_AUTO_TEST_CASE(AValueTheSchemaDoesNotMatchIsAnError)
{
	const named_param missing[] = { { "albedo", glm::vec4{ 1.f } }, { "shininess", 1.f }, { "alpha_cutoff", 1.f } };
	packed_params packed = pack_params(phong_params, sizeof(material_params), missing);
	BOOST_TEST(!packed.ok());
	BOOST_TEST(packed.error.find("no value for 'emissive'") != std::string::npos);

	const named_param wrong_type[] = { { "albedo", glm::vec3{ 1.f } }, { "emissive", glm::vec4{ 1.f } }, { "shininess", 1.f }, { "alpha_cutoff", 1.f } };
	packed = pack_params(phong_params, sizeof(material_params), wrong_type);
	BOOST_TEST(!packed.ok());
	BOOST_TEST(packed.error.find("'albedo' is a vec4") != std::string::npos);

	const named_param extra[] = { { "albedo", glm::vec4{ 1.f } }, { "emissive", glm::vec4{ 1.f } }, { "shininess", 1.f }, { "alpha_cutoff", 1.f }, { "roughness", 0.5f } };
	packed = pack_params(phong_params, sizeof(material_params), extra);
	BOOST_TEST(!packed.ok());
	BOOST_TEST(packed.error.find("'roughness' is not in the schema") != std::string::npos);

	const named_param all[] = { { "albedo", glm::vec4{ 1.f } }, { "emissive", glm::vec4{ 1.f } }, { "shininess", 1.f } };
	const param_decl overlapping[] = { { "a", param_type::vec4, 0 }, { "b", param_type::vec4, 8 } };
	packed = pack_params(overlapping, 32, all);
	BOOST_TEST(!packed.ok());
	BOOST_TEST(packed.bytes.empty());
}

// #1461: the block a .shader.desc declares is laid out by the engine as std140 does it: a vec3 aligns like a vec4 and a
// float may follow it in its last four bytes; the block rounds up to 16.
BOOST_AUTO_TEST_CASE(ADeclaredBlockIsLaidOutAsStd140Does)
{
	const material_block block = layout_material_block({
		{ "a", param_type::f32, 99 }, { "b", param_type::vec3, 0 }, { "c", param_type::f32, 0 }, { "d", param_type::vec2, 0 },
	});
	BOOST_REQUIRE(block.members.size() == 4u);
	BOOST_TEST(block.members[0].offset == 0u);
	BOOST_TEST(block.members[1].offset == 16u);
	BOOST_TEST(block.members[2].offset == 28u);
	BOOST_TEST(block.members[3].offset == 32u);
	BOOST_TEST(block.size == 48u);
	const std::vector<param_decl> decls = param_decls_of(block);
	BOOST_TEST(is_std140_schema(decls, block.size));

	BOOST_TEST(layout_material_block({}).empty());
	BOOST_TEST(layout_material_block({}).size == 0u);
}

// The phong parameters laid out are the phong schema: material_params stays a view of the same bytes.
BOOST_AUTO_TEST_CASE(ThePhongDeclarationIsThePhongSchema)
{
	const material_block block = phong_material_block();
	BOOST_TEST(block.size == sizeof(material_params));
	BOOST_REQUIRE(block.members.size() == std::size(phong_params));
	for (std::size_t i = 0; i < block.members.size(); ++i) {
		BOOST_TEST(block.members[i].name == phong_params[i].name);
		BOOST_TEST(block.members[i].offset == phong_params[i].offset);
	}
}

// A macro per member, so a library can stand in for a member the block lacks, then the block on one line; nothing for an
// empty block (GLSL has no empty block).
BOOST_AUTO_TEST_CASE(TheBlockIsAMacroPerMemberAndOneLineOfGlsl)
{
	const material_block block = layout_material_block({ { "albedo", param_type::vec4, 0 }, { "glow", param_type::f32, 0 } });
	BOOST_TEST(material_block_glsl(block) == "#define SNK_PARAM_albedo 1\n#define SNK_PARAM_glow 1\n"
		"SNK_UBO(2, 0) uniform MaterialParams { vec4 albedo; float glow; };\n" + material_readers_glsl(block));
	BOOST_TEST(material_block_glsl(material_block{}).empty());
	BOOST_TEST(material_readers_glsl(material_block{}).empty());
}

// #1676: the object's block mirrors the material's: a member at offset 16 * i + 4 * c is component c of objParams[i].
BOOST_AUTO_TEST_CASE(TheReadersTakeTheObjectsValue_FromTheMembersOwnOffset)
{
	const material_block block = layout_material_block({ { "shift", param_type::vec3, 0 }, { "glow", param_type::f32, 0 },
		{ "heat", param_type::f32, 0 }, { "scale", param_type::vec2, 0 } });
	BOOST_TEST(material_readers_glsl(block) ==
		"vec3 snk_material_shift() { return shift; }\n#define own_param_shift() ((paramMask & 1u) != 0u)\n"
		"#define param_shift() (own_param_shift() ? objParams[0].xyz : snk_material_shift())\n"
		"float snk_material_glow() { return glow; }\n#define own_param_glow() ((paramMask & 2u) != 0u)\n"
		"#define param_glow() (own_param_glow() ? objParams[0].w : snk_material_glow())\n"
		"float snk_material_heat() { return heat; }\n#define own_param_heat() ((paramMask & 4u) != 0u)\n"
		"#define param_heat() (own_param_heat() ? objParams[1].x : snk_material_heat())\n"
		"vec2 snk_material_scale() { return scale; }\n#define own_param_scale() ((paramMask & 8u) != 0u)\n"
		"#define param_scale() (own_param_scale() ? objParams[1].zw : snk_material_scale())\n");
}

BOOST_AUTO_TEST_CASE(AMemberPastTheObjectsBytes_IsTheMaterialsAlone)
{
	std::vector<material_block_member> members(object_param_vectors, { "v", param_type::vec4, 0 });
	for (std::size_t i = 0; i < members.size(); ++i) members[i].name += std::to_string(i);
	members.push_back({ "last", param_type::f32, 0 });
	const material_block block = layout_material_block(std::move(members));
	BOOST_TEST(object_param_place_of(block, "v6").has_value());
	BOOST_TEST(object_param_place_of(block, "v6")->offset + object_param_place_of(block, "v6")->size == object_param_bytes);
	BOOST_TEST(!object_param_place_of(block, "last").has_value());
	BOOST_TEST(!object_param_place_of(block, "none").has_value());
	BOOST_TEST(material_readers_glsl(block).find("? objParams[7]") == std::string::npos);
	BOOST_TEST(material_readers_glsl(block).find("#define own_param_last() false\n#define param_last() snk_material_last()\n") != std::string::npos);
}

// Every float of the object's bytes has a bit of the 32.
BOOST_AUTO_TEST_CASE(AsManyFloatsAsFit_HaveABitEach)
{
	std::vector<material_block_member> members;
	for (std::uint32_t i = 0; i < object_param_bytes / 4; ++i) members.push_back({ "f" + std::to_string(i), param_type::f32, 0 });
	const material_block block = layout_material_block(std::move(members));
	const auto last = object_param_place_of(block, block.members.back().name);
	BOOST_REQUIRE(last.has_value());
	BOOST_TEST(last->bit == 27u);
}

// The key is a fixed rule over names, types and offsets: a module and the engine compare it.
BOOST_AUTO_TEST_CASE(TheLayoutKey_TellsNamesApart_WhereSizesAndOffsetsAgree)
{
	const material_block glow = layout_material_block({ { "glow", param_type::f32, 0 }, { "tone", param_type::vec4, 0 } });
	const material_block heat = layout_material_block({ { "heat", param_type::f32, 0 }, { "tone", param_type::vec4, 0 } });
	BOOST_TEST(glow.size == heat.size);
	BOOST_TEST(glow.members[1].offset == heat.members[1].offset);
	BOOST_TEST(glow.layout != heat.layout);
	BOOST_TEST(glow.layout == layout_material_block({ { "glow", param_type::f32, 0 }, { "tone", param_type::vec4, 0 } }).layout);
	BOOST_TEST(material_layout_key({}) == 0xcbf29ce484222325ull);
	const material_block_member one[] = { { "a", param_type::f32, 0 } };
	BOOST_TEST(material_layout_key(one) == 0x5c880fd49f2df32cull);
}

// #1676: values written for one block are drawn by another by name; a name of another type, or none, is left out.
BOOST_AUTO_TEST_CASE(AnObjectsValues_MoveToAnotherBlockByName)
{
	const material_block from = layout_material_block({ { "glow", param_type::f32, 0 }, { "tone", param_type::vec4, 0 }, { "heat", param_type::f32, 0 },
		{ "kind", param_type::vec2, 0 } });
	const material_block to = layout_material_block({ { "tone", param_type::vec4, 0 }, { "kind", param_type::f32, 0 }, { "glow", param_type::f32, 0 },
		{ "new", param_type::f32, 0 } });
	glm::vec4 values[object_param_vectors]{};
	values[0].x = 3.0f;
	values[1] = glm::vec4{ 1.0f, 2.0f, 3.0f, 4.0f };
	values[2].x = 5.0f;
	glm::vec4 out[object_param_vectors]{};
	BOOST_TEST(move_object_params(from, 0b1111u, values, to, out) == 0b0101u);
	BOOST_TEST((out[0] == glm::vec4{ 1.0f, 2.0f, 3.0f, 4.0f }));
	BOOST_TEST((out[1] == glm::vec4{ 0.0f, 3.0f, 0.0f, 0.0f }));
	// Only what the object set.
	glm::vec4 one[object_param_vectors]{};
	BOOST_TEST(move_object_params(from, 0b0010u, values, to, one) == 0b0001u);
	BOOST_TEST(one[1].y == 0.0f);
}

// #2042: a linear view reads what is declared a colour decoded, the alpha as it is, and nothing else changed.
BOOST_AUTO_TEST_CASE(TheColorsOfABlock_AreDecoded_AndOfAnObjectOnlyThoseItSet)
{
	const material_block block = layout_material_block({ { "tone", param_type::vec4, 0, true }, { "axis", param_type::vec4, 0 },
		{ "glow", param_type::vec4, 0, true } });
	const glm::vec4 half{ 0.5f, 0.0f, 1.0f, 0.5f };
	glm::vec4 values[object_param_vectors]{ half, half, half };
	const auto is_decoded = [](const glm::vec4& value) {
		return std::abs(value.x - 0.21404f) < 1e-4f && value.y == 0.0f && std::abs(value.z - 1.0f) < 1e-5f && value.w == 0.5f;
	};
	decode_object_colors(block, 0b011u, values);
	BOOST_TEST(is_decoded(values[0]));
	BOOST_TEST(values[0].z == 1.0f);
	BOOST_TEST((values[1] == half));
	BOOST_TEST((values[2] == half));

	std::vector<std::byte> bytes(block.size);
	for (std::size_t i = 0; i < 3; ++i) std::memcpy(bytes.data() + i * sizeof(half), &half, sizeof(half));
	decode_block_colors(block, bytes);
	std::memcpy(values, bytes.data(), bytes.size());
	BOOST_TEST(is_decoded(values[0]));
	BOOST_TEST((values[1] == half));
	BOOST_TEST(is_decoded(values[2]));

	const material_block phong = phong_material_block();
	BOOST_TEST(phong.members[0].color);
	BOOST_TEST(phong.members[1].color);
	BOOST_TEST(!phong.members[2].color);
}

BOOST_AUTO_TEST_SUITE_END()
