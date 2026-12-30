#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <boost/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_dynamic.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_json_schema.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/desc/desc_schema_ops.h>
#include <format>
#include <stdexcept>

namespace json = boost::json;

// #2251: a game's document with a list of its own structures, as desc_system.h says to write it.
namespace ops_test {
	struct card_entry
	{
		std::string name;
		int power = 0;
	};
	BOOST_DESCRIBE_STRUCT(card_entry, (), (name, power))

	class card_deck;
	class unnamed_deck;
}

template<>
inline constexpr auto desc::field_attrs<ops_test::card_deck> = desc::attrs(desc::f("cards").ref("ops.card_entry"));

namespace ops_test {
	class card_deck : public desc::schema_desc<card_deck>
	{
	public:
		static constexpr std::string_view __type = "ops.card_deck";
		std::vector<card_entry> cards;
		BOOST_DESCRIBE_CLASS(card_deck, (), (cards), (), ())
	};

	class unnamed_deck : public desc::schema_desc<unnamed_deck>
	{
	public:
		static constexpr std::string_view __type = "ops.unnamed_deck";
		std::vector<card_entry> cards;
		BOOST_DESCRIBE_CLASS(unnamed_deck, (), (cards), (), ())
	};
}

namespace ops_test {

	enum class mode { off, on, automatic };
	BOOST_DESCRIBE_ENUM(mode, off, on, automatic)

	struct inner
	{
		float scale = 1.0f;
		bool flag = false;
	};
	BOOST_DESCRIBE_STRUCT(inner, (), (scale, flag))

	class widget : public desc::schema_desc<widget, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.widget";

		glm::vec3 position{ 0.0f, 1.0f, 2.0f };
		std::string label = "widget";
		mode state = mode::on;
		std::vector<int> ids{ 1, 2 };
		inner nested;
		float fov = 90.0f;
		res::tag texture;
		std::uint32_t count = 3;
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };

		BOOST_DESCRIBE_CLASS(widget, (), (position, label, state, ids, nested, fov, texture, count, rotation), (), ())
	};

	class keyed : public desc::schema_desc<keyed, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.keyed";
		using base_type = desc::desc_base;

		std::map<std::string, int> counts;
		std::unordered_map<std::string, std::string> names;
		std::map<std::string, inner> parts;
		std::optional<float> gain;
		std::optional<std::string> note;
		std::optional<mode> preferred;

		BOOST_DESCRIBE_CLASS(keyed, (), (counts, names, parts, gain, note, preferred), (), ())
	};

	// A list of structures, each checked by the structure's schema (S56-8).
	class listed : public desc::schema_desc<listed, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.listed";
		using base_type = desc::desc_base;

		std::vector<inner> parts;

		BOOST_DESCRIBE_CLASS(listed, (), (parts), (), ())
	};

	struct box
	{
		int value = 0;
	};

	class optional_holder : public desc::schema_desc<optional_holder, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.optional_holder";

		std::optional<inner> part;
		std::optional<box> boxed;

		BOOST_DESCRIBE_CLASS(optional_holder, (), (part, boxed), (), ())
	};

	class settings_doc : public desc::schema_desc<settings_doc>
	{
	public:
		static constexpr std::string_view __type = "ops.settings_doc";

		std::map<std::string, int> limits;
		std::optional<float> gain;

		BOOST_DESCRIBE_CLASS(settings_doc, (), (limits, gain), (), ())
	};

	class attr_optional_desc : public desc::schema_desc<attr_optional_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.attr_optional";

		float level = 7.0f;
		std::string label = "x";

		BOOST_DESCRIBE_CLASS(attr_optional_desc, (), (level, label), (), ())
	};

	// Write policies for the keys a legacy format needs: an explicit null for "nothing", a key that is read but never written.
	enum class queue { none, opaque, mix };
	BOOST_DESCRIBE_ENUM(queue, none, opaque, mix)

	class legacy : public desc::schema_desc<legacy, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.legacy";

		res::tag shader;
		res::tag plain;
		queue pass = queue::opaque;
		float shininess = 32.0f;
		float gloss = 1.0f;
		std::vector<std::string> defines;
		queue strict = queue::opaque; // the enum has a null_value, the field no write_null_if_empty

		BOOST_DESCRIBE_CLASS(legacy, (), (shader, plain, pass, shininess, gloss, defines, strict), (), ())
	};

	// A value that remembers which desc it was read for: the codec takes the read_context.
	struct tagged
	{
		std::string text;
	};

	struct ctx_inner
	{
		tagged value;
	};
	BOOST_DESCRIBE_STRUCT(ctx_inner, (), (value))

	class ctx_holder : public desc::schema_desc<ctx_holder>
	{
	public:
		static constexpr std::string_view __type = "ops.ctx_holder";

		tagged direct;
		ctx_inner nested;
		std::vector<tagged> list;

		BOOST_DESCRIBE_CLASS(ctx_holder, (), (direct, nested, list), (), ())
	};

	// Documents (EPIC-56): a custom field with a codec, and one without.
	class codec_doc : public desc::schema_desc<codec_doc>
	{
	public:
		static constexpr std::string_view __type = "ops.codec_doc";

		int hp = 4;
		tagged direct;

		BOOST_DESCRIBE_CLASS(codec_doc, (), (hp, direct), (), ())
	};

	class table_doc : public desc::schema_desc<table_doc>
	{
	public:
		static constexpr std::string_view __type = "ops.table_doc";

		int hp = 4;
		std::map<std::string, std::vector<int>> table;

		BOOST_DESCRIBE_CLASS(table_doc, (), (hp, table), (), ())
	};

	// A desc other descs point to, and one that points to it.
	class target : public desc::schema_desc<target>
	{
	public:
		static constexpr std::string_view __type = "ops.target";
		using base_type = desc::desc_base; // resource_system finds the desc adapter through base_type

		int hp = 1;

		BOOST_DESCRIBE_CLASS(target, (), (hp), (), ())
	};

	class holder : public desc::schema_desc<holder, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ops.holder";

		int hp = 5;
		res::res_handle<target> link;
		res::res_handle<target> extra;

		BOOST_DESCRIBE_CLASS(holder, (), (hp, link, extra), (), ())
	};

	class sibling : public desc::schema_desc<sibling>
	{
	public:
		static constexpr std::string_view __type = "ops.sibling";

		std::string label = "sibling";
		int extra = 7;

		BOOST_DESCRIBE_CLASS(sibling, (), (label, extra), (), ())
	};

}

namespace desc {

	template<>
	struct enum_names<ops_test::mode>
	{
		static constexpr std::string_view name = "ops_mode";
		static constexpr std::array<std::pair<ops_test::mode, std::string_view>, 1> overrides{ { { ops_test::mode::on, "ON" } } };
		static constexpr ops_test::mode fallback = ops_test::mode::off;
	};

	template<>
	struct enum_names<ops_test::queue>
	{
		static constexpr std::string_view name = "ops_queue";
		static constexpr ops_test::queue null_value = ops_test::queue::none;
	};

	template<>
	inline constexpr auto field_attrs<ops_test::legacy> = attrs(
		f("shader").write_null_if_empty(),
		f("pass").write_null_if_empty(),
		f("shininess").key("/uniforms/shininess").write_never(),
		f("gloss").key("/uniforms/gloss"),
		f("defines").write_null_if_empty());

	template<>
	struct json_codec<ops_test::box>
	{
		static json::value to_json(const ops_test::box& value) { return json::value(value.value); }

		static bool from_json(ops_test::box& value, const json::value& in)
		{
			if (!in.is_int64()) {
				return false;
			}
			value.value = static_cast<int>(in.as_int64());
			return true;
		}
	};

	template<>
	struct json_codec<ops_test::tagged>
	{
		static json::value to_json(const ops_test::tagged& value) { return json::value(value.text); }

		static bool from_json(ops_test::tagged& value, const json::value& in, const read_context& ctx)
		{
			if (!in.is_string()) {
				return false;
			}
			value.text = std::string{ in.as_string() } + "@" + (ctx.owner ? std::string{ ctx.owner->get_tag().view() } : std::string{ "none" });
			return true;
		}
	};

	template<>
	inline constexpr auto field_attrs<ops_test::holder> = attrs(
		f("link").kind(field_kind::desc_ref).ref("ops.target").write_if_valid(),
		f("extra").kind(field_kind::desc_ref).ref("ops.target").write_null_if_empty());

	template<>
	inline constexpr auto field_attrs<ops_test::keyed> = attrs(f("parts").ref("ops.inner"));

	template<>
	inline constexpr auto field_attrs<ops_test::listed> = attrs(f("parts").ref("ops.inner"));

	template<>
	inline constexpr auto field_attrs<ops_test::attr_optional_desc> = attrs(f("level").optional(), f("label").optional());

	template<>
	inline constexpr auto field_attrs<ops_test::widget> = attrs(
		f("fov").key("/camera/fov").range(1, 179),
		f("texture").alias("/tex").write_if_valid(),
		f("count").write_if_not_default(),
		f("state").ref("ops_mode"),
		f("nested").ref("ops.inner"));

}

namespace {

	json::object parse(const char* text)
	{
		return json::parse(text).as_object();
	}

	json::object serialized(const desc::desc_base& value)
	{
		json::object out;
		value.serialize(out);
		return out;
	}

	struct ops_fixture : test_util::ram_res_env
	{
		ops_fixture() : ds(*rs) {}

		std::shared_ptr<desc::dynamic_desc> spawn(std::string_view type)
		{
			return std::dynamic_pointer_cast<desc::dynamic_desc>(ds.create_instance(type, res::tag{}));
		}

		desc::desc_system ds;
	};

	// ops_fixture with the desc adapter, so that desc references load from the ram store.
	struct ref_fixture : ops_fixture
	{
		ref_fixture()
		{
			rs->registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO, std::ref(*rs), std::ref(ds));
			ds.register_desc<ops_test::target>("ops.target");
			ds.register_component_desc<ops_test::holder>("ops.holder");
			ds.register_desc<ops_test::ctx_holder>("ops.ctx_holder");
		}

		std::shared_ptr<ops_test::holder> spawn_holder()
		{
			return std::dynamic_pointer_cast<ops_test::holder>(ds.create_instance("ops.holder", tag_of("owner.desc")));
		}
	};

	constexpr const char* k_inner_schema = R"({
		"name": "ops.inner", "kind": "struct",
		"fields": [ { "name": "scale", "kind": "f32", "default": 1.0 }, { "name": "flag", "kind": "bool", "default": false } ]
	})";

	constexpr const char* k_mode_enum = R"({ "name": "ops_mode", "items": { "off": 0, "ON": 1, "automatic": 2 }, "fallback": 0 })";

	constexpr const char* k_health_schema = R"({
		"name": "mymod.health", "kind": "component",
		"fields": [
			{ "name": "hp", "kind": "f32", "default": 100, "range": [0, 1000] },
			{ "name": "label", "key": "/info/label", "kind": "string", "default": "unit", "read_aliases": ["/name"] },
			{ "name": "state", "kind": "enumeration", "ref_type": "ops_mode", "default": "ON" },
			{ "name": "ids", "kind": "array", "element": "i32", "default": [1, 2] },
			{ "name": "nested", "kind": "structure", "ref_type": "ops.inner" },
			{ "name": "pos", "kind": "vec3", "default": [0, 1, 2] },
			{ "name": "level", "kind": "u32", "default": 3, "write": "if_not_default" },
			{ "name": "owner", "kind": "res_tag", "default": "", "write": "if_valid" }
		]
	})";

	void register_health(desc::desc_system& ds)
	{
		ds.schemas().add_enum(desc::parse_enum_schema(parse(k_mode_enum)));
		ds.register_schema(desc::parse_type_schema(parse(k_inner_schema)));
		ds.register_schema(desc::parse_type_schema(parse(k_health_schema), &ds.schemas()));
	}

}

BOOST_AUTO_TEST_SUITE(DescSchemaOpsTests)

BOOST_FIXTURE_TEST_CASE(RoundTripNeedsNoHandwrittenCode, ops_fixture)
{
	ops_test::widget source;
	source.position = { 3.0f, 4.0f, 5.0f };
	source.label = "roundtrip";
	source.state = ops_test::mode::automatic;
	source.ids = { 9, 8, 7 };
	source.nested.scale = 2.5f;
	source.nested.flag = true;
	source.fov = 60.0f;
	source.texture = res::tag{ "res://a/b.png" };
	source.count = 11;
	source.rotation = glm::quat{ 0.0f, 0.0f, 1.0f, 0.0f };

	const json::object written = serialized(source);

	ops_test::widget copy;
	copy.deserialize(ds, written);

	BOOST_TEST((copy.position == source.position));
	BOOST_TEST(copy.label == "roundtrip");
	BOOST_TEST((copy.state == ops_test::mode::automatic));
	BOOST_TEST((copy.ids == source.ids));
	BOOST_TEST(copy.nested.scale == 2.5f);
	BOOST_TEST(copy.nested.flag);
	BOOST_TEST(copy.fov == 60.0f);
	BOOST_TEST(copy.texture.view() == "res://a/b.png");
	BOOST_TEST(copy.count == 11u);
	BOOST_TEST((copy.rotation == source.rotation));
	BOOST_TEST(desc::equal(ops_test::widget::binding(), &source, &copy));
	BOOST_TEST(json::value(serialized(copy)) == json::value(written));
}

BOOST_AUTO_TEST_CASE(SerializeFollowsSchemaOrderKeysAndEnumNames)
{
	ops_test::widget value;
	value.fov = 45.0f;
	const json::object written = serialized(value);

	std::vector<std::string> keys;
	for (const auto& member : written) {
		keys.emplace_back(member.key());
	}
	const std::vector<std::string> expected{ "position", "label", "state", "ids", "nested", "camera", "rotation" };
	BOOST_TEST(keys == expected, boost::test_tools::per_element());

	BOOST_TEST(written.at("state").as_string() == "ON");
	BOOST_TEST(written.at("camera").at("fov").as_double() == 45.0);
}

BOOST_AUTO_TEST_CASE(WritePoliciesIfValidAndIfNotDefault)
{
	ops_test::widget value;
	json::object written = serialized(value);
	BOOST_TEST(!written.contains("texture"));
	BOOST_TEST(!written.contains("count"));

	value.texture = res::tag{ "res://t.png" };
	value.count = 4;
	written = serialized(value);
	BOOST_TEST(written.at("texture").as_string() == "res://t.png");
	BOOST_TEST(written.at("count").as_uint64() == 4u);

	value.count = 3;
	BOOST_TEST(!serialized(value).contains("count"));
}

BOOST_AUTO_TEST_CASE(AlwaysPolicyWritesTheDefaultValueToo)
{
	ops_test::widget value;
	const json::object written = serialized(value);
	BOOST_TEST(written.at("label").as_string() == "widget");
	BOOST_TEST(written.at("nested").at("scale").as_double() == 1.0);
}

BOOST_FIXTURE_TEST_CASE(AliasIsReadWhenTheKeyIsAbsent, ops_fixture)
{
	ops_test::widget value;
	value.deserialize(ds, parse(R"({ "tex": "res://legacy.png" })"));
	BOOST_TEST(value.texture.view() == "res://legacy.png");

	value.deserialize(ds, parse(R"({ "tex": "res://other.png", "texture": "res://current.png" })"));
	BOOST_TEST(value.texture.view() == "res://current.png");
}

BOOST_FIXTURE_TEST_CASE(MissingKeysLeaveFieldsUntouchedAndBadValuesAreKept, ops_fixture)
{
	ops_test::widget value;
	value.label = "kept";
	value.fov = 33.0f;
	value.deserialize(ds, parse(R"({ "camera": { "fov": "wide" }, "ids": [1, "x"], "count": -4, "unknown": 1 })"));

	BOOST_TEST(value.label == "kept");
	BOOST_TEST(value.fov == 33.0f);
	BOOST_TEST((value.ids == std::vector<int>{ 1, 2 }));
	BOOST_TEST(value.count == 3u);
}

BOOST_FIXTURE_TEST_CASE(EnumReadsNamesWithFallbackAndIntegers, ops_fixture)
{
	ops_test::widget value;
	value.deserialize(ds, parse(R"({ "state": "automatic" })"));
	BOOST_TEST((value.state == ops_test::mode::automatic));

	value.deserialize(ds, parse(R"({ "state": "no_such_mode" })"));
	BOOST_TEST((value.state == ops_test::mode::off));

	value.deserialize(ds, parse(R"({ "state": 1 })"));
	BOOST_TEST((value.state == ops_test::mode::on));

	value.state = ops_test::mode::automatic;
	value.deserialize(ds, parse(R"({ "state": true })"));
	BOOST_TEST((value.state == ops_test::mode::automatic));
}

BOOST_FIXTURE_TEST_CASE(ParentCopyPlusOverridesKeepsUntouchedFields, ops_fixture)
{
	ops_test::widget parent;
	parent.position = { 7.0f, 7.0f, 7.0f };
	parent.label = "parent";
	parent.nested.scale = 4.0f;
	parent.nested.flag = true;

	ops_test::widget child;
	parent.copy_to(child);
	child.deserialize(ds, parse(R"({ "label": "child", "nested": { "scale": 5.0 } })"));

	BOOST_TEST((child.position == parent.position));
	BOOST_TEST(child.label == "child");
	BOOST_TEST(child.nested.scale == 5.0f);
	BOOST_TEST(child.nested.flag);
	BOOST_TEST(parent.label == "parent");
}

BOOST_AUTO_TEST_CASE(SchemaOnlyTypeIsSpawnedThroughTheFactoryMap)
{
	ops_fixture fx;
	register_health(fx.ds);

	BOOST_REQUIRE(fx.ds.is_registered("mymod.health"));
	const auto& components = fx.ds.get_component_type_names();
	BOOST_TEST((std::ranges::find(components, std::string{ "mymod.health" }) != components.end()));

	auto health = fx.spawn("mymod.health");
	BOOST_REQUIRE(health);
	BOOST_TEST(health->get_type() == "mymod.health");
	BOOST_TEST(health->get("/hp").as_double() == 100.0);
	BOOST_TEST(health->get("/info/label").as_string() == "unit");
	BOOST_TEST(health->get("/state").as_string() == "ON");
	BOOST_TEST(health->get("/ids").as_array().size() == 2u);
	BOOST_TEST(health->get("/pos").as_array().size() == 3u);
	BOOST_TEST(health->get("/nested").at("scale").as_double() == 1.0);
	BOOST_TEST(health->get("/missing").is_null());

	BOOST_TEST(health->set("/hp", json::value(250)));
	BOOST_TEST(!health->set("/hp", json::value("lots")));
	BOOST_TEST(health->get("/hp").as_double() == 250.0);

	health->deserialize(fx.ds, parse(R"({
		"name": "legacy", "state": "automatic", "ids": [5, 6, 7], "pos": [1, 2, 3],
		"nested": { "scale": 3.0 }, "level": 9, "owner": "res://who.desc"
	})"));
	const json::object written = serialized(*health);
	BOOST_TEST(written.at("info").at("label").as_string() == "legacy");
	BOOST_TEST(written.at("state").as_string() == "automatic");
	BOOST_TEST(written.at("ids").as_array().size() == 3u);
	BOOST_TEST(written.at("nested").at("scale").as_double() == 3.0);
	BOOST_TEST(written.at("nested").at("flag").as_bool() == false);
	BOOST_TEST(written.at("level").as_uint64() == 9u);
	BOOST_TEST(written.at("owner").as_string() == "res://who.desc");
	BOOST_TEST(written.at("hp").as_double() == 250.0);

	auto reloaded = fx.spawn("mymod.health");
	reloaded->deserialize(fx.ds, written);
	BOOST_TEST(json::value(serialized(*reloaded)) == json::value(written));

	fx.ds.unregister_desc("mymod.health");
	BOOST_TEST(!fx.ds.is_registered("mymod.health"));
	BOOST_CHECK(fx.ds.create_instance("mymod.health", res::tag{}) == nullptr);
}

BOOST_AUTO_TEST_CASE(SchemaOnlyDefaultsHonorWritePolicies)
{
	ops_fixture fx;
	register_health(fx.ds);
	auto health = fx.spawn("mymod.health");
	const json::object written = serialized(*health);
	BOOST_TEST(!written.contains("level"));
	BOOST_TEST(!written.contains("owner"));
	BOOST_TEST(written.contains("hp"));
}

BOOST_AUTO_TEST_CASE(SchemaOnlyTypeWithAnUnknownNestedSchemaGetsNoFactory)
{
	ops_fixture fx;
	desc::schema_registry resolve;
	resolve.add(desc::parse_type_schema(parse(k_inner_schema)));
	fx.ds.register_schema(desc::parse_type_schema(parse(k_health_schema), &resolve));
	BOOST_CHECK(fx.ds.find_schema("mymod.health") != nullptr);
	BOOST_TEST(!fx.ds.is_registered("mymod.health"));
}

BOOST_AUTO_TEST_CASE(DescribedTypeRegisteredThroughTheSystemKeepsItsFactory)
{
	ops_fixture fx;
	fx.ds.register_component_desc<ops_test::widget>("ops.widget");
	BOOST_TEST(fx.ds.is_registered("ops.widget"));
	BOOST_TEST(fx.ds.get_component_type_names().size() == 1u);

	auto instance = fx.ds.create_instance("ops.widget", res::tag{});
	BOOST_REQUIRE(instance);
	BOOST_CHECK(dynamic_cast<ops_test::widget*>(instance.get()) != nullptr);
}

BOOST_AUTO_TEST_CASE(WriteNullIfEmptyWritesAnExplicitNullAndReadsItBack)
{
	ops_test::legacy value;
	value.shader = res::tag{};
	value.pass = ops_test::queue::none;
	json::object written = serialized(value);
	BOOST_REQUIRE(written.contains("shader"));
	BOOST_TEST(written.at("shader").is_null());
	BOOST_REQUIRE(written.contains("pass"));
	BOOST_TEST(written.at("pass").is_null());

	value.shader = res::tag{ "shd://obj.geom" };
	value.pass = ops_test::queue::mix;
	written = serialized(value);
	BOOST_TEST(written.at("shader").as_string() == "shd://obj.geom");
	BOOST_TEST(written.at("pass").as_string() == "mix");

	// Back from the null the fields are empty again, without a warning for the null.
	ops_test::legacy back;
	back.shader = res::tag{ "shd://old.glsl" };
	back.pass = ops_test::queue::mix;
	desc::deserialize(ops_test::legacy::binding(), &back, parse(R"({ "shader": null, "pass": null })"));
	BOOST_TEST((back.shader == res::tag{}));
	BOOST_TEST((back.pass == ops_test::queue::none));

	BOOST_TEST(json::value(serialized(back)) == json::value(parse(R"({ "shader": null, "plain": "", "pass": null, "uniforms": { "gloss": 1.0 }, "defines": null, "strict": "opaque" })")));

	// An empty array is written as null as well, and the null empties it again.
	back.defines = { "USE_A", "USE_B" };
	written = serialized(back);
	BOOST_REQUIRE(written.at("defines").is_array());
	BOOST_TEST(written.at("defines").as_array().size() == 2u);
	desc::deserialize(ops_test::legacy::binding(), &back, parse(R"({ "defines": null })"));
	BOOST_TEST(back.defines.empty());
	BOOST_TEST(serialized(back).at("defines").is_null());
}

BOOST_AUTO_TEST_CASE(NullIsOnlyAcceptedWhereTheSchemaDeclaresIt)
{
	ops_test::legacy value;
	value.plain = res::tag{ "res://plain.png" };
	desc::deserialize(ops_test::legacy::binding(), &value, parse(R"({ "plain": null })"));
	BOOST_TEST(value.plain.view() == "res://plain.png");

	// A null the enum has no mapping for does not fit either.
	ops_test::widget widget;
	widget.state = ops_test::mode::automatic;
	desc::deserialize(ops_test::widget::binding(), &widget, parse(R"({ "state": null })"));
	BOOST_TEST((widget.state == ops_test::mode::automatic));

	// The enum of "strict" has a null_value too, but the field does not declare the policy.
	ops_test::legacy strict;
	strict.strict = ops_test::queue::mix;
	desc::deserialize(ops_test::legacy::binding(), &strict, parse(R"({ "strict": null })"));
	BOOST_TEST((strict.strict == ops_test::queue::mix));

	// A null array without the policy does not fit either: a plain std::vector field keeps its items.
	ops_test::widget widget_with_ids;
	desc::deserialize(ops_test::widget::binding(), &widget_with_ids, parse(R"({ "ids": null })"));
	BOOST_TEST((widget_with_ids.ids == std::vector<int>{ 1, 2 }));

	const auto queue = ops_test::legacy::binding().ops[2].enumeration;
	BOOST_REQUIRE(queue);
	BOOST_REQUIRE(queue->null_value.has_value());
	BOOST_TEST(*queue->null_value == static_cast<std::int64_t>(ops_test::queue::none));
	BOOST_TEST(!desc::enum_from_json(*queue, json::value()).has_value());
	BOOST_TEST(desc::json_fits(desc::field_kind::enumeration, desc::field_kind::boolean, queue.get(), json::value(), true));
	BOOST_TEST(!desc::json_fits(desc::field_kind::enumeration, desc::field_kind::boolean, queue.get(), json::value()));
}

BOOST_AUTO_TEST_CASE(OverrideRecordsMayCarryNullWhereTheSchemaWritesIt)
{
	const auto& schema = *ops_test::legacy::binding().schema;
	desc::schema_registry registry;
	registry.add_enum(desc::make_enum_schema<ops_test::queue>());

	const json::value base = parse(R"({ "shader": "shd://a.glsl", "plain": "res://p.png", "pass": "mix", "strict": "mix" })");
	const json::value edited = parse(R"({ "shader": null, "plain": null, "pass": null, "strict": null })");
	const auto changes = desc::diff(schema, base, edited, &registry);
	BOOST_REQUIRE_EQUAL(changes.size(), 4u);

	for (const auto& change : changes) {
		BOOST_TEST(change.value.is_null());
		const bool declared = change.pointer == "/shader" || change.pointer == "/pass";
		const auto status = desc::validate_override(schema, change, &registry);
		BOOST_TEST_INFO(change.pointer);
		BOOST_TEST((status == (declared ? desc::override_status::valid : desc::override_status::bad_value)));
	}
}

BOOST_AUTO_TEST_CASE(NeverWrittenKeyIsReadCopiedAndComparedButNotWritten)
{
	const auto* schema_field = ops_test::legacy::binding().schema->find_field("/uniforms/shininess");
	BOOST_REQUIRE(schema_field);
	BOOST_TEST((schema_field->write == desc::write_policy::never));
	BOOST_TEST(!schema_field->read_only);

	ops_test::legacy value;
	desc::deserialize(ops_test::legacy::binding(), &value, parse(R"({ "uniforms": { "shininess": 8.0, "gloss": 2.0 } })"));
	BOOST_TEST(value.shininess == 8.0f);
	BOOST_TEST(value.gloss == 2.0f);

	const json::object written = serialized(value);
	BOOST_REQUIRE(written.contains("uniforms"));
	BOOST_TEST(!written.at("uniforms").as_object().contains("shininess"));
	BOOST_TEST(written.at("uniforms").at("gloss").as_double() == 2.0);

	ops_test::legacy copy;
	desc::copy(ops_test::legacy::binding(), &value, ops_test::legacy::binding(), &copy);
	BOOST_TEST(copy.shininess == 8.0f);
	BOOST_TEST(desc::equal(ops_test::legacy::binding(), &value, &copy));
	copy.shininess = 9.0f;
	BOOST_TEST(!desc::equal(ops_test::legacy::binding(), &value, &copy));
}

// #826: what a blob keeps of its input (string, array, res_tag fields) lives in the default resource, not in the input's:
// a module may hand in JSON parsed with any resource of its own (its own Boost.JSON on MSVC), freed when it returns.
BOOST_FIXTURE_TEST_CASE(BlobHandlesLiveInTheDefaultResource_NotInTheInputs, ops_fixture)
{
	register_health(ds);
	auto health = spawn("mymod.health");
	BOOST_REQUIRE(health);
	{
		json::monotonic_resource arena;
		const json::value in = json::parse(R"({ "info": { "label": "from the arena" }, "ids": [4, 5, 6], "owner": "res://a.desc" })",
			json::storage_ptr(&arena));
		health->deserialize(ds, in.as_object());
	}
	BOOST_REQUIRE(!health->blob().handles.empty());
	for (const json::value& handle : health->blob().handles) {
		BOOST_TEST((handle.storage().get() == json::storage_ptr().get()));
	}
	BOOST_TEST((health->get("/info/label") == json::value("from the arena")));
	BOOST_TEST(serialized(*health).at("ids").as_array().size() == 3u);
}

// #826: a schema parsed from JSON in a resource of the caller's keeps its defaults in the default resource.
BOOST_AUTO_TEST_CASE(SchemaDefaultsLiveInTheDefaultResource_NotInTheSchemasJson)
{
	desc::type_schema schema;
	{
		json::monotonic_resource arena;
		const json::value raw = json::parse(R"({ "name": "ops.arena_defaults", "kind": "component",
			"fields": [ { "name": "label", "kind": "string", "default": "from the arena" },
			            { "name": "ids", "kind": "array", "element": "i32", "default": [1, 2, 3] } ] })", json::storage_ptr(&arena));
		schema = desc::parse_type_schema(raw.as_object());
	}
	BOOST_REQUIRE(schema.fields.size() == 2u);
	for (const desc::field_schema& field : schema.fields) {
		BOOST_TEST_INFO(field.name);
		BOOST_TEST((field.default_value.storage().get() == json::storage_ptr().get()));
	}
	BOOST_TEST(schema.fields[0].default_value.as_string() == "from the arena");
	BOOST_TEST(schema.fields[1].default_value.as_array().size() == 3u);
}

BOOST_FIXTURE_TEST_CASE(RuntimeSchemasHonorNullIfEmptyAndNever, ops_fixture)
{
	ds.schemas().add_enum(desc::parse_enum_schema(parse(R"({ "name": "ops_queue2", "items": { "none": 0, "opaque": 1 }, "null_item": "none" })")));
	ds.register_schema(desc::parse_type_schema(parse(R"({
		"name": "mymod.legacy", "kind": "component",
		"fields": [
			{ "name": "shader", "kind": "res_tag", "default": "", "write": "null_if_empty" },
			{ "name": "queue", "kind": "enumeration", "ref_type": "ops_queue2", "default": "opaque", "write": "null_if_empty" },
			{ "name": "old", "kind": "f32", "default": 5, "write": "never" },
			{ "name": "defs", "kind": "array", "element": "string", "default": ["X"], "write": "null_if_empty" },
			{ "name": "strict", "kind": "enumeration", "ref_type": "ops_queue2", "default": "opaque" }
		]
	})"), &ds.schemas()));

	auto first = spawn("mymod.legacy");
	auto second = spawn("mymod.legacy");
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(second);

	json::object written = serialized(*first);
	BOOST_TEST(written.at("shader").is_null());
	BOOST_TEST(written.at("queue").as_string() == "opaque");
	BOOST_TEST(!written.contains("old"));

	BOOST_TEST(written.at("defs").as_array().size() == 1u);

	first->deserialize(ds, parse(R"({ "queue": null, "old": 7, "defs": null, "strict": null })"));
	written = serialized(*first);
	BOOST_TEST(written.at("queue").is_null());
	BOOST_TEST(written.at("defs").is_null());
	BOOST_TEST(written.at("strict").as_string() == "opaque"); // no policy: the null does not fit
	BOOST_TEST(!written.contains("old"));
	BOOST_TEST(first->get("/old") == json::value(7.0));

	first->copy_to(*second);
	BOOST_TEST(second->get("/old") == json::value(7.0));
}

BOOST_FIXTURE_TEST_CASE(DescRefReadsATagAndWritesIt, ref_fixture)
{
	const res::tag child = put("child.desc", R"({ "__type": "ops.target", "hp": 7 })");
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);

	owner->deserialize(ds, parse(("{ \"link\": \"" + child.string() + "\" }").c_str()));
	BOOST_REQUIRE(owner->link.is_valid());
	BOOST_TEST((owner->link.get_tag() == child));
	const auto loaded = owner->link.get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->hp == 7);

	const json::object written = serialized(*owner);
	BOOST_REQUIRE(written.contains("link"));
	BOOST_TEST(std::string_view{ written.at("link").as_string() } == child.view());
}

// #758: the object form of a reference reads like its path, in a desc_ref field and in a res_tag field; the file keeps
// writing the path string until the references are written with their guid (EPIC-57).
BOOST_FIXTURE_TEST_CASE(AReferenceObjectReadsLikeItsPath, ref_fixture)
{
	const res::tag child = put("child.desc", R"({ "__type": "ops.target", "hp": 4 })");
	const std::string path = child.string();
	for (const std::string& form : { "{ \"path\": \"" + path + "\" }",
			"{ \"guid\": \"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f\", \"path\": \"" + path + "\" }" }) {
		auto owner = spawn_holder();
		BOOST_REQUIRE(owner);
		owner->deserialize(ds, parse(("{ \"link\": " + form + " }").c_str()));
		BOOST_REQUIRE_MESSAGE(owner->link.is_valid(), form);
		BOOST_TEST((owner->link.get_tag() == child));
		BOOST_TEST(std::string_view{ serialized(*owner).at("link").as_string() } == child.view());
	}

	register_health(ds);
	auto health = spawn("mymod.health");
	BOOST_REQUIRE(health);
	health->deserialize(ds, parse(R"({ "owner": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f", "path": "res://who.desc" } })"));
	BOOST_TEST(serialized(*health).at("owner").as_string() == "res://who.desc");
}

BOOST_FIXTURE_TEST_CASE(AReferenceObjectThatIsNotOneKeepsTheHandle, ref_fixture)
{
	const res::tag child = put("child.desc", R"({ "__type": "ops.target", "hp": 3 })");
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);
	owner->deserialize(ds, parse(("{ \"link\": \"" + child.string() + "\" }").c_str()));
	BOOST_REQUIRE(owner->link.is_valid());

	owner->deserialize(ds, parse(R"({ "link": { "guid": "not-a-guid", "path": "memory://t/x.desc" } })"));
	BOOST_TEST((owner->link.get_tag() == child));
	owner->deserialize(ds, parse(R"({ "link": { "path": "memory://t/x.desc", "extra": 1 } })"));
	BOOST_TEST((owner->link.get_tag() == child));
	owner->deserialize(ds, parse(R"({ "link": {} })"));
	BOOST_TEST((owner->link.get_tag() == child));
}

// get_field_desc used to assert on such data; now the field gets a refused handle and the problem is reported.
BOOST_FIXTURE_TEST_CASE(GetFieldDescRefusesWhatIsNotAReference, ref_fixture)
{
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);
	const auto handle = ds.get_field_desc<ops_test::target>(*owner, json::value(5), "/link");
	BOOST_TEST(!handle.get_tag().is_valid());
	BOOST_TEST(!handle.is_ready());
	const auto bad_type = ds.get_field_desc<ops_test::target>(*owner, json::value(parse(R"({ "__type": 5 })")), "/link");
	BOOST_TEST(!bad_type.get_tag().is_valid());
	BOOST_TEST(!bad_type.is_ready());
}

BOOST_FIXTURE_TEST_CASE(DescRefReadsAnInlineObjectUnderADeterministicMemoryTag, ref_fixture)
{
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);

	const json::object data = parse(R"({ "link": { "__type": "ops.target", "hp": 9 } })");
	owner->deserialize(ds, data);

	const res::tag expected = ds.make_mem_tag_deterministic(*owner, "ops.target", data.at("link"));
	BOOST_REQUIRE(owner->link.is_valid());
	BOOST_TEST((owner->link.get_tag() == expected));
	BOOST_TEST(ram->files.contains(expected));
	const auto loaded = owner->link.get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->hp == 9);

	// The same object again finds the stored copy and gives the same tag.
	auto again = spawn_holder();
	again->deserialize(ds, data);
	BOOST_TEST((again->link.get_tag() == expected));
	BOOST_TEST(ram->files.size() == 1u);

	// The reference is saved as the inline object again: the memory copy does not exist in the next process.
	const json::object written = serialized(*owner);
	BOOST_REQUIRE(written.at("link").is_object());
	BOOST_TEST(written.at("link").at("__type").as_string() == "ops.target");
	BOOST_TEST(written.at("link").at("hp").as_int64() == 9);
}

BOOST_AUTO_TEST_CASE(InlineDescRefSurvivesASaveIntoAFreshSystem)
{
	json::object saved;
	{
		ref_fixture first;
		auto owner = first.spawn_holder();
		BOOST_REQUIRE(owner);
		owner->deserialize(first.ds, parse(R"({ "link": { "__type": "ops.target", "hp": 9 } })"));
		saved = serialized(*owner);
	}
	BOOST_REQUIRE(saved.at("link").is_object());

	ref_fixture second;
	auto reloaded = second.spawn_holder();
	BOOST_REQUIRE(reloaded);
	reloaded->deserialize(second.ds, saved);
	BOOST_REQUIRE(reloaded->link.is_valid());
	const auto loaded = reloaded->link.get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->hp == 9);
	BOOST_TEST(json::value(serialized(*reloaded)) == json::value(saved));
}

BOOST_FIXTURE_TEST_CASE(DescRefNullClearsOnlyWhereTheFieldDeclaresIt, ref_fixture)
{
	const res::tag child = put("child.desc", R"({ "__type": "ops.target", "hp": 3 })");
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);
	owner->deserialize(ds, parse(("{ \"link\": \"" + child.string() + "\", \"extra\": \"" + child.string() + "\" }").c_str()));
	BOOST_REQUIRE(owner->link.is_valid());
	BOOST_REQUIRE(owner->extra.is_valid());

	owner->deserialize(ds, parse(R"({ "link": null, "extra": null })"));
	BOOST_TEST(owner->link.is_valid()); // no policy: kept
	BOOST_TEST(!owner->extra.is_valid());
	BOOST_TEST(serialized(*owner).at("extra").is_null());
}

BOOST_FIXTURE_TEST_CASE(InlineDescRefNeedsAnOwnerWithATag, ref_fixture)
{
	auto owner = std::dynamic_pointer_cast<ops_test::holder>(ds.create_instance("ops.holder", res::tag{}));
	BOOST_REQUIRE(owner);
	owner->deserialize(ds, parse(R"({ "link": { "__type": "ops.target", "hp": 9 } })"));
	BOOST_TEST(!owner->link.is_valid());
	BOOST_TEST(ram->files.empty());
}

BOOST_FIXTURE_TEST_CASE(ReadContextReachesCodecsInNestedStructsAndArrayElements, ref_fixture)
{
	auto owner = std::dynamic_pointer_cast<ops_test::ctx_holder>(ds.create_instance("ops.ctx_holder", tag_of("ctx.desc")));
	BOOST_REQUIRE(owner);
	owner->deserialize(ds, parse(R"({ "direct": "a", "nested": { "value": "b" }, "list": ["c", "d"] })"));

	const std::string at = "@" + std::string{ owner->get_tag().view() };
	BOOST_TEST(owner->direct.text == "a" + at);
	BOOST_TEST(owner->nested.value.text == "b" + at);
	BOOST_REQUIRE_EQUAL(owner->list.size(), 2u);
	BOOST_TEST(owner->list[0].text == "c" + at);
	BOOST_TEST(owner->list[1].text == "d" + at);

	// Without a context the codec sees none.
	ops_test::ctx_holder bare;
	desc::deserialize(ops_test::ctx_holder::binding(), &bare, parse(R"({ "direct": "a", "nested": { "value": "b" }, "list": ["c"] })"));
	BOOST_TEST(bare.direct.text == "a@none");
	BOOST_TEST(bare.nested.value.text == "b@none");
	BOOST_REQUIRE_EQUAL(bare.list.size(), 1u);
	BOOST_TEST(bare.list[0].text == "c@none");
}

BOOST_FIXTURE_TEST_CASE(DescRefKeepsItsHandleWhenTheValueDoesNotFit, ref_fixture)
{
	const res::tag child = put("child.desc", R"({ "__type": "ops.target", "hp": 3 })");
	auto owner = spawn_holder();
	BOOST_REQUIRE(owner);
	BOOST_TEST(!serialized(*owner).contains("link")); // not set: write_if_valid leaves the key out

	owner->deserialize(ds, parse(("{ \"link\": \"" + child.string() + "\" }").c_str()));
	BOOST_REQUIRE(owner->link.is_valid());

	owner->deserialize(ds, parse(R"({ "link": 5 })"));
	BOOST_TEST((owner->link.get_tag() == child));
	owner->deserialize(ds, parse(R"({ "link": { "hp": 1 } })")); // an object without __type
	BOOST_TEST((owner->link.get_tag() == child));
	owner->deserialize(ds, parse(R"({ "link": null })"));
	BOOST_TEST((owner->link.get_tag() == child));

	// Without a desc_system and an owner in the context a reference cannot be resolved.
	desc::deserialize(ops_test::holder::binding(), owner.get(), parse(R"({ "link": "memory://t/other.desc" })"));
	BOOST_TEST((owner->link.get_tag() == child));

	owner->deserialize(ds, parse(R"({ "link": "" })"));
	BOOST_TEST(!owner->link.is_valid());
}

BOOST_AUTO_TEST_CASE(DescRefIsTheKindOfTheFieldInTheSchema)
{
	const auto& schema = *ops_test::holder::binding().schema;
	const auto* link = schema.find_field("/link");
	BOOST_REQUIRE(link);
	BOOST_TEST((link->kind == desc::field_kind::desc_ref));
	BOOST_TEST(link->ref_type == "ops.target");
	BOOST_TEST((link->write == desc::write_policy::if_valid));
	BOOST_TEST(link->default_value.is_null());
	BOOST_TEST((desc::json_fits(desc::field_kind::desc_ref, desc::field_kind::boolean, nullptr, parse(R"({ "__type": "x" })"))));
	BOOST_TEST(!desc::json_fits(desc::field_kind::desc_ref, desc::field_kind::boolean, nullptr, parse(R"({ "hp": 1 })")));
}

BOOST_AUTO_TEST_CASE(CopyBetweenSameSchemaIsMemberWise)
{
	ops_fixture fx;
	register_health(fx.ds);
	auto a = fx.spawn("mymod.health");
	auto b = fx.spawn("mymod.health");
	a->set("/hp", json::value(5));
	a->set("/ids", json::parse("[4, 5, 6]"));
	a->set("/nested", json::parse(R"({ "scale": 8.0, "flag": true })"));
	a->copy_to(*b);
	BOOST_TEST(json::value(serialized(*a)) == json::value(serialized(*b)));
}

BOOST_AUTO_TEST_CASE(CopyBetweenDifferentSchemasGoesThroughJsonOnCommonKeys)
{
	ops_fixture fx;
	fx.ds.register_desc<ops_test::widget>("ops.widget");
	fx.ds.register_desc<ops_test::sibling>("ops.sibling");

	auto widget = std::dynamic_pointer_cast<ops_test::widget>(fx.ds.create_instance("ops.widget", res::tag{}));
	auto sibling = std::dynamic_pointer_cast<ops_test::sibling>(fx.ds.create_instance("ops.sibling", res::tag{}));
	widget->label = "from widget";

	widget->copy_to(*sibling);
	BOOST_TEST(sibling->label == "from widget");
	BOOST_TEST(sibling->extra == 7);

	sibling->label = "from sibling";
	sibling->extra = 70;
	sibling->copy_to(*widget);
	BOOST_TEST(widget->label == "from sibling");
	BOOST_TEST(widget->fov == 90.0f);
}

BOOST_AUTO_TEST_CASE(CopyBetweenDynamicAndCppTypesGoesThroughJson)
{
	ops_fixture fx;
	fx.ds.register_schema(desc::parse_type_schema(parse(R"({
		"name": "ops.mini", "fields": [ { "name": "label", "kind": "string", "default": "mini" }, { "name": "only_here", "kind": "i32", "default": 1 } ]
	})")));
	fx.ds.register_desc<ops_test::sibling>("ops.sibling");
	auto mini = fx.spawn("ops.mini");
	auto sibling = std::dynamic_pointer_cast<ops_test::sibling>(fx.ds.create_instance("ops.sibling", res::tag{}));

	mini->set("/label", json::value("from mini"));
	mini->set("/only_here", json::value(5));
	mini->copy_to(*sibling);
	BOOST_TEST(sibling->label == "from mini");
	BOOST_TEST(sibling->extra == 7);

	sibling->label = "from sibling";
	sibling->extra = 70;
	sibling->copy_to(*mini);
	BOOST_TEST(mini->get("/label").as_string() == "from sibling");
	BOOST_TEST(mini->get("/only_here").as_int64() == 5);
}

BOOST_AUTO_TEST_CASE(DiffUsesFloatToleranceAndRecordsChangedFieldsOnly)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	const json::value base = json::parse(R"({ "position": [0, 1, 2], "label": "a", "camera": { "fov": 90.0 }, "ids": [1, 2], "count": 3 })");

	json::value edited = base;
	edited.as_object()["camera"].as_object()["fov"] = 90.000001;
	BOOST_TEST(desc::diff(schema, base, edited).empty());

	edited.as_object()["camera"].as_object()["fov"] = 75.0;
	edited.as_object()["position"] = json::parse("[0, 1, 2.5]");
	edited.as_object()["ids"] = json::parse("[1, 2, 3]");
	const auto changes = desc::diff(schema, base, edited);
	BOOST_REQUIRE_EQUAL(changes.size(), 3u);
	BOOST_TEST(changes[0].pointer == "/position");
	BOOST_TEST(changes[0].value.as_array().size() == 3u);
	BOOST_TEST(changes[1].pointer == "/ids");
	BOOST_TEST(changes[1].value.as_array().size() == 3u);
	BOOST_TEST(changes[2].pointer == "/camera/fov");
	BOOST_TEST(changes[2].value.as_double() == 75.0);
}

BOOST_AUTO_TEST_CASE(DiffSeesSmallFloatChangesAndIgnoresFloat32RoundTrip)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	const json::value base = json::parse(R"({ "position": [0.0001, 1, 2], "camera": { "fov": 0.0001 } })");

	// 0.0001 -> 0.000095 differs by 5e-6 absolute, which is 5% of the value: it must be recorded
	json::value edited = base;
	edited.as_object()["position"] = json::parse("[0.000095, 1, 2]");
	const auto typed = desc::diff(schema, base, edited);
	BOOST_REQUIRE_EQUAL(typed.size(), 1u);
	BOOST_TEST(typed[0].pointer == "/position");

	edited = base;
	edited.as_object()["camera"].as_object()["fov"] = 0.000095;
	const auto nested_change = desc::diff(schema, base, edited);
	BOOST_REQUIRE_EQUAL(nested_change.size(), 1u);
	BOOST_TEST(nested_change[0].pointer == "/camera/fov");

	// the same float32 value written as a double and read back is not a change
	const float stored = 0.0001f;
	json::value round_trip = base;
	round_trip.as_object()["position"].as_array()[0] = static_cast<double>(stored);
	round_trip.as_object()["camera"].as_object()["fov"] = static_cast<double>(stored);
	BOOST_TEST(desc::diff(schema, base, round_trip).empty());
}

BOOST_AUTO_TEST_CASE(JsonEqualToleranceIsRelativeToTheValues)
{
	BOOST_TEST(!desc::json_equal(json::value(0.0001), json::value(0.000095), desc::float_relative_tolerance));
	BOOST_TEST(desc::json_equal(json::value(0.0001), json::value(static_cast<double>(0.0001f)), desc::float_relative_tolerance));
	BOOST_TEST(desc::json_equal(json::value(1000.0), json::value(1000.0005), desc::float_relative_tolerance));
	BOOST_TEST(!desc::json_equal(json::value(0.0), json::value(1e-9), desc::float_relative_tolerance));
}

BOOST_AUTO_TEST_CASE(DiffRecursesIntoStructuresThroughTheRegistry)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));

	const json::value base = json::parse(R"({ "nested": { "scale": 1.0, "flag": false } })");
	const json::value edited = json::parse(R"({ "nested": { "scale": 2.0, "flag": false } })");

	const auto with_schema = desc::diff(schema, base, edited, &registry);
	BOOST_REQUIRE_EQUAL(with_schema.size(), 1u);
	BOOST_TEST(with_schema[0].pointer == "/nested/scale");

	const auto without_schema = desc::diff(schema, base, edited);
	BOOST_REQUIRE_EQUAL(without_schema.size(), 1u);
	BOOST_TEST(without_schema[0].pointer == "/nested/scale");
	BOOST_TEST(without_schema[0].value.as_double() == 2.0);

	BOOST_TEST(desc::diff(schema, base, base, &registry).empty());
}

BOOST_AUTO_TEST_CASE(ValidateOverrideAcceptsFieldsAndWarnsAboutStaleOnes)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add_enum(desc::make_enum_schema<ops_test::mode>());
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));

	using desc::override_status;
	const auto check = [&](const char* pointer, const char* value) {
		return desc::validate_override(schema, desc::json_change{ pointer, json::parse(value) }, &registry);
	};

	BOOST_TEST((check("/label", "\"x\"") == override_status::valid));
	BOOST_TEST((check("/camera/fov", "12") == override_status::valid));
	BOOST_TEST((check("/camera/fov", "\"wide\"") == override_status::bad_value));
	BOOST_TEST((check("/tex", "\"res://a\"") == override_status::valid));
	BOOST_TEST((check("/nested/scale", "2.5") == override_status::valid));
	BOOST_TEST((check("/nested/gone", "1") == override_status::stale));
	BOOST_TEST((check("/ids/1", "5") == override_status::valid));
	BOOST_TEST((check("/ids/1", "\"five\"") == override_status::bad_value));
	BOOST_TEST((check("/position/2", "0.5") == override_status::valid));
	BOOST_TEST((check("/position/3", "0.5") == override_status::stale));
	BOOST_TEST((check("/state", "\"ON\"") == override_status::valid));
	BOOST_TEST((check("/no_such_field", "1") == override_status::stale));
	BOOST_TEST((check("/label/deeper", "1") == override_status::stale));

	desc::json_change record{ "/no_such_field", json::value(1) };
	desc::validate_override(schema, record, &registry);
	BOOST_TEST(record.pointer == "/no_such_field");
	BOOST_TEST(record.value.as_int64() == 1);
}

BOOST_AUTO_TEST_CASE(IsFieldContainerNamesThePrefixesOfFieldKeysOnly)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add_enum(desc::make_enum_schema<ops_test::mode>());
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));

	BOOST_TEST(desc::is_field_container(schema, "/camera", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/camera/fov", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/camera/gone", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/cam", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/label", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/no_such_field", &registry));
	// A structure field is a field, not a container; its leaves belong to the nested schema.
	BOOST_TEST(!desc::is_field_container(schema, "/nested", &registry));
	BOOST_TEST(!desc::is_field_container(schema, "/nested/scale", &registry));
}

namespace {
	// "outer" has a structure field "/inner" whose schema keys its fields under a container: "/pose/x", "/pose/y".
	struct nested_containers
	{
		nested_containers()
		{
			desc::type_schema inner;
			inner.name = "inner.posed";
			for (const char* name : { "x", "y" }) {
				desc::field_schema field;
				field.name = name;
				field.key = std::string("/pose/") + name;
				field.kind = desc::field_kind::f32;
				inner.fields.push_back(field);
			}
			registry.add(inner);
			desc::field_schema holder;
			holder.name = "inner";
			holder.key = "/inner";
			holder.kind = desc::field_kind::structure;
			holder.ref_type = "inner.posed";
			outer.name = "outer";
			outer.fields = { holder };
		}

		desc::schema_registry registry;
		desc::type_schema outer;
	};
}

BOOST_AUTO_TEST_CASE(IsFieldContainerLooksIntoStructureFields)
{
	nested_containers env;
	BOOST_TEST(desc::is_field_container(env.outer, "/inner/pose", &env.registry));
	BOOST_TEST(!desc::is_field_container(env.outer, "/inner/pose/x", &env.registry));
	BOOST_TEST(!desc::is_field_container(env.outer, "/inner/gone", &env.registry));
	BOOST_TEST(!desc::is_field_container(env.outer, "/inner/pose", nullptr)); // without the nested schema nothing is known
}

BOOST_AUTO_TEST_CASE(CheckOverrideObjectValidatesTheLeavesOfStructureFieldsAndContainers)
{
	const auto schema = desc::schema_generator<ops_test::widget>::make("ops.widget", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add_enum(desc::make_enum_schema<ops_test::mode>());
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	using desc::override_status;
	const auto check = [&](const char* patch, const char* current = nullptr) {
		const json::object current_object = current ? json::parse(current).as_object() : json::object{};
		return desc::check_override_object(schema, json::parse(patch).as_object(), current ? &current_object : nullptr, &registry);
	};

	BOOST_TEST((check(R"({"nested":{"scale":2.5}})").status == override_status::valid));
	BOOST_TEST((check(R"({"nested":{}})").status == override_status::valid));
	BOOST_TEST((check(R"({"nested":{"scale":null}})").status == override_status::valid));
	// An undeclared key, or a value of the wrong type, inside a structure field is refused, with its full path.
	auto evil = check(R"({"nested":{"evil":1}})");
	BOOST_TEST((evil.status == override_status::stale));
	BOOST_TEST(evil.pointer == "/nested/evil");
	auto wrong = check(R"({"nested":{"scale":"x"}})");
	BOOST_TEST((wrong.status == override_status::bad_value));
	BOOST_TEST(wrong.pointer == "/nested/scale");
	// the same through validate_override: a whole structure value is no longer taken on its word
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/nested", json::parse(R"({"evil":1})") }, &registry) == override_status::stale));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/nested", json::parse(R"({"scale":2.5})") }, &registry) == override_status::valid));
	// a container, a leaf and the escaping of a key
	BOOST_TEST((check(R"({"camera":{"fov":12}})").status == override_status::valid));
	BOOST_TEST(check(R"({"camera":{"gone":1}})").pointer == "/camera/gone");
	BOOST_TEST(check(R"({"a/b~c":1})").pointer == "/a~1b~0c");
	// the leaf is checked with the merged value when there is one
	BOOST_TEST((check(R"({"label":"x"})", R"({"label":5})").status == override_status::bad_value));
	// silent: nothing about it is logged (the check returns the reason instead)
	BOOST_TEST((check(R"({"no_such_field":1})").status == override_status::stale));
}

BOOST_AUTO_TEST_CASE(CheckOverrideObjectDescendsThroughContainersInsideStructureFields)
{
	nested_containers env;
	using desc::override_status;
	const auto check = [&](const char* patch) {
		return desc::check_override_object(env.outer, json::parse(patch).as_object(), nullptr, &env.registry);
	};
	BOOST_TEST((check(R"({"inner":{"pose":{"x":1,"y":2}}})").status == override_status::valid));
	const auto gone = check(R"({"inner":{"pose":{"z":1}}})");
	BOOST_TEST((gone.status == override_status::stale));
	BOOST_TEST(gone.pointer == "/inner/pose/z");
	BOOST_TEST((check(R"({"inner":{"pose":{"x":"no"}}})").status == override_status::bad_value));
}

BOOST_AUTO_TEST_CASE(JsonEqualComparesNumbersByValueWithinTolerance)
{
	BOOST_TEST(desc::json_equal(json::value(1), json::value(1.0)));
	BOOST_TEST(desc::json_equal(json::value(std::uint64_t{ 5 }), json::value(std::int64_t{ 5 })));
	BOOST_TEST(!desc::json_equal(json::value(1.0), json::value(1.001), 1e-5));
	BOOST_TEST(desc::json_equal(json::value(1.0), json::value(1.0000001), 1e-5));
	BOOST_TEST(!desc::json_equal(json::value(std::int64_t{ 4 }), json::value(std::uint64_t{ 5 }), 1.0));
	BOOST_TEST(!desc::json_equal(json::parse("[1, 2]"), json::parse("[1, 2, 3]")));
}

BOOST_AUTO_TEST_CASE(EnumSchemaConvertsBothWaysWithFallback)
{
	const auto schema = desc::make_enum_schema<ops_test::mode>();
	BOOST_TEST(desc::enum_to_json(schema, 1).as_string() == "ON");
	BOOST_TEST(desc::enum_to_json(schema, 99).as_int64() == 99);
	BOOST_TEST(desc::enum_from_json(schema, json::value("automatic")).value() == 2);
	BOOST_TEST(desc::enum_from_json(schema, json::value("nope")).value() == 0);
	BOOST_TEST(!desc::enum_from_json(schema, json::value(99)).has_value());

	desc::enum_schema strict;
	strict.items.push_back({ "a", 1 });
	BOOST_TEST(!desc::enum_from_json(strict, json::value("b")).has_value());
}

BOOST_AUTO_TEST_CASE(RegisterDocumentMarksAPlainDescAndListsIt)
{
	ops_fixture fx;
	BOOST_TEST(fx.ds.document_types().empty());
	BOOST_TEST(fx.ds.register_document<ops_test::sibling>("ops.sibling"));
	fx.ds.register_desc<ops_test::target>("ops.target");
	BOOST_REQUIRE(fx.ds.find_schema("ops.sibling") != nullptr);
	BOOST_TEST(fx.ds.find_schema("ops.sibling")->is_document);
	BOOST_TEST(!fx.ds.find_schema("ops.target")->is_document);
	BOOST_TEST(fx.ds.is_registered("ops.sibling"));
	BOOST_CHECK((fx.ds.document_types() == std::vector<std::string>{ "ops.sibling" }));
}

BOOST_AUTO_TEST_CASE(MarkDocumentMarksATypeRegisteredBefore)
{
	ops_fixture fx;
	fx.ds.register_desc<ops_test::sibling>("ops.sibling");
	BOOST_TEST(fx.ds.mark_document("ops.sibling"));
	BOOST_CHECK_MESSAGE(fx.ds.mark_document("ops.sibling"), "marking twice keeps it a document");
	BOOST_TEST(fx.ds.find_schema("ops.sibling")->is_document);
	fx.ds.unregister_desc("ops.sibling");
	BOOST_TEST(fx.ds.document_types().empty());
}

BOOST_AUTO_TEST_CASE(ADocumentMayHaveACustomFieldWithACodec_NotOneWithout)
{
	ops_fixture fx;
	BOOST_TEST(fx.ds.register_document<ops_test::codec_doc>("ops.codec_doc"));
	BOOST_TEST(fx.ds.find_schema("ops.codec_doc")->is_document);

	BOOST_TEST(!fx.ds.register_document<ops_test::table_doc>("ops.table_doc"));
	BOOST_CHECK_MESSAGE(fx.ds.is_registered("ops.table_doc"), "a refused type stays an ordinary desc");
	BOOST_TEST(!fx.ds.find_schema("ops.table_doc")->is_document);
	BOOST_CHECK_MESSAGE(!fx.ds.mark_document("ops.table_doc"), "a map of lists has no schema kind, so a document has nothing to say about it");
}

BOOST_AUTO_TEST_CASE(ACustomFieldInAStructureOrAListRefusesTheDocument)
{
	ops_fixture fx;
	fx.ds.register_desc<ops_test::ctx_holder>("ops.ctx_holder");
	const std::string_view codecs[] = { "direct", "list" };
	BOOST_CHECK_MESSAGE(!fx.ds.mark_document("ops.ctx_holder", codecs), "a structure without a registered schema, and a list of custom values, are not described");
	BOOST_TEST(fx.ds.document_types().empty());
}

BOOST_AUTO_TEST_CASE(AListOfStructuresIsADocumentWhenItNamesTheirSchema)
{
	ops_fixture fx;
	BOOST_REQUIRE(fx.ds.register_schema(desc::schema_generator<ops_test::card_entry>::make("ops.card_entry", 1, desc::schema_kind::structure)));
	BOOST_TEST(fx.ds.register_document<ops_test::card_deck>("ops.card_deck"));
	BOOST_TEST(!fx.ds.register_document<ops_test::unnamed_deck>("ops.unnamed_deck"));

	auto deck = std::dynamic_pointer_cast<ops_test::card_deck>(fx.ds.create_instance("ops.card_deck", res::tag{}));
	BOOST_REQUIRE(deck);
	deck->deserialize(fx.ds, boost::json::parse(R"({"cards":[{"name":"a","power":7}]})").as_object());
	BOOST_REQUIRE_EQUAL(deck->cards.size(), 1u);
	BOOST_TEST(deck->cards[0].name == "a");
	BOOST_TEST(deck->cards[0].power == 7);
}

BOOST_AUTO_TEST_CASE(ADocumentIsAPlainDescNotAComponent)
{
	ops_fixture fx;
	BOOST_TEST(!fx.ds.register_document<ops_test::widget>("ops.widget"));
	BOOST_TEST(fx.ds.is_registered("ops.widget"));
	BOOST_TEST(!fx.ds.find_schema("ops.widget")->is_document);

	BOOST_CHECK_MESSAGE(!fx.ds.mark_document("ops.nothing"), "an unknown type");
}

BOOST_AUTO_TEST_CASE(AStructureWithoutASchemaRefusesTheDocument)
{
	ops_fixture fx;
	desc::schema_registry resolve;
	resolve.add(desc::parse_type_schema(parse(k_inner_schema)));
	fx.ds.register_schema(desc::parse_type_schema(parse(R"({
		"name": "mymod.config", "kind": "desc",
		"fields": [ { "name": "nested", "kind": "structure", "ref_type": "ops.inner" } ]
	})"), &resolve));
	BOOST_CHECK_MESSAGE(!fx.ds.mark_document("mymod.config"), "ops.inner is not in the registry of the system");
}

BOOST_AUTO_TEST_CASE(AJsonSchemaWithIsDocumentKeepsTheFlagOnlyWhenEveryFieldIsDescribed)
{
	ops_fixture fx;
	fx.ds.register_schema(desc::parse_type_schema(parse(R"({
		"name": "mymod.settings", "kind": "desc", "is_document": true,
		"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 }, { "name": "ids", "kind": "array", "element": "i32" } ]
	})")));
	fx.ds.register_schema(desc::parse_type_schema(parse(R"({
		"name": "mymod.opaque", "kind": "desc", "is_document": true,
		"fields": [ { "name": "blob", "kind": "custom" } ]
	})")));
	BOOST_TEST(fx.ds.find_schema("mymod.settings")->is_document);
	BOOST_REQUIRE(fx.ds.find_schema("mymod.opaque") != nullptr);
	BOOST_TEST(!fx.ds.find_schema("mymod.opaque")->is_document);
	BOOST_CHECK((fx.ds.document_types() == std::vector<std::string>{ "mymod.settings" }));
}

BOOST_AUTO_TEST_CASE(TheRegistryItselfDropsTheDocumentFlagOfASchemaThatCannotBeOne)
{
	desc::schema_registry registry;
	const desc::type_schema* opaque = registry.add(desc::parse_type_schema(parse(R"({
		"name": "mymod.opaque", "kind": "desc", "is_document": true,
		"fields": [ { "name": "blob", "kind": "custom" } ]
	})")));
	BOOST_REQUIRE(opaque != nullptr);
	BOOST_TEST(!opaque->is_document);
	const desc::type_schema* plain = registry.add(desc::parse_type_schema(parse(R"({
		"name": "mymod.plain", "kind": "desc", "is_document": true,
		"fields": [ { "name": "speed", "kind": "f32" } ]
	})")));
	BOOST_REQUIRE(plain != nullptr);
	BOOST_TEST(plain->is_document);
}

BOOST_AUTO_TEST_CASE(ALayerListsItsDocumentsAndTheParentsAndNeverMarksTheParentsType)
{
	ops_fixture fx;
	fx.ds.register_document<ops_test::sibling>("ops.sibling");
	fx.ds.register_desc<ops_test::target>("ops.target");

	desc::desc_system layer(*fx.rs, &fx.ds);
	BOOST_TEST(layer.register_document<ops_test::codec_doc>("ops.codec_doc"));
	BOOST_CHECK_MESSAGE(!layer.mark_document("ops.target"), "the type belongs to the parent");
	BOOST_TEST(!fx.ds.find_schema("ops.target")->is_document);

	BOOST_CHECK((layer.document_types() == std::vector<std::string>{ "ops.codec_doc", "ops.sibling" }));
	BOOST_CHECK((fx.ds.document_types() == std::vector<std::string>{ "ops.sibling" }));
	layer.unregister_desc("ops.codec_doc");
	BOOST_CHECK((layer.document_types() == std::vector<std::string>{ "ops.sibling" }));
}

BOOST_AUTO_TEST_CASE(TheJsonSchemaOfADocumentCarriesTheMarker)
{
	ops_fixture fx;
	fx.ds.register_document<ops_test::sibling>("ops.sibling");
	fx.ds.register_desc<ops_test::target>("ops.target");
	const json::object document = desc::to_json_schema(*fx.ds.find_schema("ops.sibling"), fx.ds.schemas());
	BOOST_TEST(document.contains("x-document"));
	BOOST_TEST(!desc::to_json_schema(*fx.ds.find_schema("ops.target"), fx.ds.schemas()).contains("x-document"));
}

BOOST_FIXTURE_TEST_CASE(MapsAndOptionalsGetTheirOwnKinds, ops_fixture)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const auto kind_of = [&](std::string_view key) {
		const auto found = std::ranges::find(schema.fields, key, &desc::field_schema::name);
		BOOST_REQUIRE(found != schema.fields.end());
		return *found;
	};
	BOOST_TEST((kind_of("counts").kind == desc::field_kind::map));
	BOOST_TEST((kind_of("counts").element == desc::field_kind::i32));
	BOOST_TEST((kind_of("names").element == desc::field_kind::string));
	BOOST_TEST((kind_of("parts").element == desc::field_kind::structure));
	BOOST_TEST((kind_of("gain").kind == desc::field_kind::f32));
	BOOST_TEST(kind_of("gain").optional);
	BOOST_TEST((kind_of("note").kind == desc::field_kind::string));
	BOOST_TEST((kind_of("preferred").kind == desc::field_kind::enumeration));
	BOOST_TEST(!kind_of("counts").optional);
}

BOOST_FIXTURE_TEST_CASE(AMapWritesSortedKeysAndReadsThemBack, ops_fixture)
{
	ops_test::keyed source;
	source.counts = { { "zeta", 3 }, { "alpha", 1 }, { "mid", 2 } };
	source.names = { { "b", "two" }, { "a", "one" } };
	source.parts["p"].scale = 4.0f;

	const json::object written = serialized(source);
	std::vector<std::string> keys;
	for (const auto& member : written.at("counts").as_object()) {
		keys.emplace_back(member.key());
	}
	BOOST_TEST((keys == std::vector<std::string>{ "alpha", "mid", "zeta" }), boost::test_tools::per_element());
	BOOST_TEST(written.at("names").as_object().at("a").as_string() == "one");

	ops_test::keyed copy;
	copy.deserialize(ds, written);
	BOOST_CHECK((copy.counts == source.counts));
	BOOST_CHECK((copy.names == source.names));
	BOOST_TEST(copy.parts.at("p").scale == 4.0f);
	BOOST_TEST(desc::equal(ops_test::keyed::binding(), &source, &copy));
	BOOST_CHECK(json::value(serialized(copy)) == json::value(written));
}

BOOST_FIXTURE_TEST_CASE(AMapKeyWithANullValueIsLeftOutAndABadValueFailsTheField, ops_fixture)
{
	ops_test::keyed value;
	value.deserialize(ds, parse(R"({ "counts": { "a": 1, "b": null } })"));
	BOOST_TEST(value.counts.size() == 1u);
	BOOST_TEST(value.counts.at("a") == 1);

	ops_test::keyed other;
	other.counts = { { "keep", 9 } };
	other.deserialize(ds, parse(R"({ "counts": { "a": "text" } })"));
	BOOST_TEST(other.counts.at("keep") == 9);
}

BOOST_FIXTURE_TEST_CASE(AnEmptyOptionalWritesNothingAndANullReadsItEmpty, ops_fixture)
{
	ops_test::keyed value;
	const json::object empty = serialized(value);
	BOOST_TEST(!empty.contains("gain"));
	BOOST_TEST(!empty.contains("note"));
	BOOST_TEST(!empty.contains("preferred"));

	value.gain = 0.0f;
	value.note = "";
	value.preferred = ops_test::mode::off;
	const json::object set = serialized(value);
	BOOST_TEST(set.at("gain").as_double() == 0.0);
	BOOST_TEST(set.at("note").as_string() == "");
	BOOST_TEST(set.at("preferred").as_string() == "off");

	ops_test::keyed copy;
	copy.deserialize(ds, set);
	BOOST_TEST(copy.gain.has_value());
	BOOST_TEST(copy.note.has_value());
	BOOST_TEST(copy.preferred.has_value());

	copy.deserialize(ds, parse(R"({ "gain": null })"));
	BOOST_TEST(!copy.gain.has_value());
}

BOOST_FIXTURE_TEST_CASE(TheJsonSchemaOfAMapIsAnObjectOfItsElements, ops_fixture)
{
	ds.register_desc<ops_test::keyed>("ops.keyed");
	const json::object generated = desc::to_json_schema(*ds.find_schema("ops.keyed"), ds.schemas());
	const json::object& counts = generated.at("properties").as_object().at("counts").as_object();
	BOOST_TEST(counts.at("type").as_string() == "object");
	BOOST_TEST(counts.at("additionalProperties").as_object().at("type").as_string() == "integer");
}

BOOST_FIXTURE_TEST_CASE(AMapFitsWhenEveryNonNullValueFitsItsElement, ops_fixture)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts", json::parse(R"({ "a": 1, "b": null })") }) == desc::override_status::valid));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts", json::parse(R"({ "a": "x" })") }) == desc::override_status::bad_value));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts", json::parse("[1]") }) == desc::override_status::bad_value));
}

BOOST_AUTO_TEST_CASE(AMapCannotLiveInASchemaWithoutACppType)
{
	auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	BOOST_CHECK_THROW(desc::compute_layout(schema), std::runtime_error);
}

BOOST_FIXTURE_TEST_CASE(AMapReadAfterItsParentMergesByKeyAndANullRemovesAKey, ops_fixture)
{
	ops_test::keyed value;
	value.deserialize(ds, parse(R"({ "counts": { "a": 1, "c": 3 } })"));
	value.deserialize(ds, parse(R"({ "counts": { "b": 2 } })"));
	BOOST_CHECK((value.counts == std::map<std::string, int>{ { "a", 1 }, { "b", 2 }, { "c", 3 } }));

	value.deserialize(ds, parse(R"({ "counts": { "a": null, "b": 5 } })"));
	BOOST_CHECK((value.counts == std::map<std::string, int>{ { "b", 5 }, { "c", 3 } }));
}

BOOST_FIXTURE_TEST_CASE(AMapLoadedThroughParentMergesByKeyAndANullRemovesAKey, ref_fixture)
{
	ds.register_desc<ops_test::keyed>("ops.keyed");
	const res::tag parent = put("map_parent.desc", R"({ "__type": "ops.keyed", "counts": { "a": 1, "c": 3 } })");
	const res::tag child = put("map_child.desc",
		("{ \"__type\": \"ops.keyed\", \"__parent\": \"" + parent.string() + "\", \"counts\": { \"b\": 2, \"c\": null } }").c_str());

	const auto loaded = rs->require_sync<ops_test::keyed>(child).get_sync();
	BOOST_REQUIRE(loaded);
	BOOST_CHECK((loaded->counts == std::map<std::string, int>{ { "a", 1 }, { "b", 2 } }));
}

BOOST_FIXTURE_TEST_CASE(AnOptionalStructureIsItsValueOrNothing, ops_fixture)
{
	ops_test::optional_holder value;
	BOOST_TEST(!serialized(value).contains("part"));

	value.part = ops_test::inner{ 2.5f, true };
	const json::object written = serialized(value);
	BOOST_TEST(written.at("part").at("scale").as_double() == 2.5);

	ops_test::optional_holder copy;
	copy.deserialize(ds, written);
	BOOST_REQUIRE(copy.part.has_value());
	BOOST_TEST(copy.part->flag);
}

BOOST_AUTO_TEST_CASE(AnOptionalOfATypeWithACodecStaysCustom)
{
	const auto schema = desc::schema_generator<ops_test::optional_holder>::make("ops.optional_holder", 1, desc::schema_kind::component);
	const auto boxed = std::ranges::find(schema.fields, "boxed", &desc::field_schema::name);
	BOOST_REQUIRE(boxed != schema.fields.end());
	BOOST_TEST((boxed->kind == desc::field_kind::custom));
}

BOOST_AUTO_TEST_CASE(ANullOverrideFitsAnOptionalField)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/gain", json::value() }) == desc::override_status::valid));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts", json::value() }) == desc::override_status::bad_value));
}

BOOST_AUTO_TEST_CASE(ADocumentMayHaveAMapAndAnOptional)
{
	ops_fixture fx;
	BOOST_TEST(fx.ds.register_document<ops_test::settings_doc>("ops.settings_doc"));
	BOOST_TEST(fx.ds.find_schema("ops.settings_doc")->is_document);
}

BOOST_AUTO_TEST_CASE(DiffOfAMapIsPerKeyAndARemovedKeyIsANull)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const json::value base = json::parse(R"({ "counts": { "a": 1, "b": 2, "gone": 9 } })");
	const json::value edited = json::parse(R"({ "counts": { "a": 1, "b": 3, "c": 4 } })");

	const auto changes = desc::diff(schema, base, edited);
	BOOST_REQUIRE_EQUAL(changes.size(), 3u);
	BOOST_TEST(changes[0].pointer == "/counts/b");
	BOOST_TEST(changes[0].value.as_int64() == 3);
	BOOST_TEST(changes[1].pointer == "/counts/c");
	BOOST_TEST(changes[2].pointer == "/counts/gone");
	BOOST_TEST(changes[2].value.is_null());
}

BOOST_AUTO_TEST_CASE(DiffOfAnOptionalThatWasClearedIsANull)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const auto changes = desc::diff(schema, json::parse(R"({ "gain": 0.5 })"), json::parse("{}"));
	BOOST_REQUIRE_EQUAL(changes.size(), 1u);
	BOOST_TEST(changes[0].pointer == "/gain");
	BOOST_TEST(changes[0].value.is_null());
	BOOST_TEST(desc::diff(schema, json::parse("{}"), json::parse("{}")).empty());
}

// #1461: a keyed custom field (material_desc's "uniforms") is diffed by name: an edit of one value is one change at its
// pointer, an integer and the double of it are one value, a removed name is a null, and a base without the field gives
// changes by name too.
BOOST_AUTO_TEST_CASE(DiffOfAKeyedCustomFieldIsByName)
{
	const desc::type_schema schema = desc::parse_type_schema(parse(R"({ "name": "ops.named", "kind": "component", "fields": [
		{ "name": "uniforms", "key": "/uniforms", "kind": "custom", "keyed": true } ] })"));
	BOOST_REQUIRE(schema.fields.front().keyed);

	const json::value base = json::parse(R"({ "uniforms": { "albedo": [1, 1, 1, 1], "shininess": 8, "gone": 1 } })");
	const auto changes = desc::diff(schema, base, json::parse(R"({ "uniforms": { "albedo": [1, 0, 0, 1], "shininess": 8.0 } })"));
	BOOST_REQUIRE_EQUAL(changes.size(), 2u);
	BOOST_TEST(changes[0].pointer == "/uniforms/albedo");
	BOOST_TEST(changes[0].value.as_array().at(1).to_number<double>() == 0.0);
	BOOST_TEST(changes[1].pointer == "/uniforms/gone");
	BOOST_TEST(changes[1].value.is_null());

	BOOST_TEST(desc::diff(schema, base, json::parse(R"({ "uniforms": { "albedo": [1.0, 1.0, 1.0, 1.0], "shininess": 8.0, "gone": 1 } })")).empty());

	const auto from_none = desc::diff(schema, json::parse("{}"), json::parse(R"({ "uniforms": { "albedo": [1, 0, 0, 1] } })"));
	BOOST_REQUIRE_EQUAL(from_none.size(), 1u);
	BOOST_TEST(from_none[0].pointer == "/uniforms/albedo");
}

// #1525: "free_json" of a schema read from JSON is the flag of the field, and the flag tells two schemas apart.
BOOST_AUTO_TEST_CASE(AFreeJsonFlag_IsReadFromJson_AndComparedByTheSchemas)
{
	const desc::type_schema free = desc::parse_type_schema(parse(R"({ "name": "ops.free", "kind": "component", "fields": [
		{ "name": "data", "key": "/data", "kind": "custom", "free_json": true } ] })"));
	const desc::type_schema plain = desc::parse_type_schema(parse(R"({ "name": "ops.free", "kind": "component", "fields": [
		{ "name": "data", "key": "/data", "kind": "custom" } ] })"));
	BOOST_TEST(free.fields.front().free_json);
	BOOST_TEST(!plain.fields.front().free_json);
	BOOST_TEST(!(free.fields.front() == plain.fields.front()));
	// Only a custom field may be free JSON: the readers of the flag never meet it on a list, a map or a string.
	for (const char* kind : { R"("kind": "string")", R"("kind": "array", "element": "custom")" }) {
		BOOST_TEST_CONTEXT(kind) {
			const std::string text = std::format(R"({{ "name": "ops.free", "kind": "component", "fields": [
				{{ "name": "data", "key": "/data", {}, "free_json": true }} ] }})", kind);
			BOOST_CHECK_THROW(desc::parse_type_schema(parse(text.c_str())), std::runtime_error);
		}
	}
}

BOOST_AUTO_TEST_CASE(AnOverrideOnAMapKeyIsCheckedAgainstTheElement)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const auto check = [&](std::string_view pointer, const char* value) {
		return desc::validate_override(schema, desc::json_change{ std::string(pointer), json::parse(value) });
	};
	BOOST_TEST((check("/counts/a", "5") == desc::override_status::valid));
	BOOST_TEST((check("/counts/a", "null") == desc::override_status::valid));
	BOOST_TEST((check("/counts/a", "\"text\"") == desc::override_status::bad_value));
	BOOST_TEST((check("/counts/", "5") == desc::override_status::bad_value));
}

BOOST_AUTO_TEST_CASE(TheJsonSchemaOfAnOptionalAllowsNull)
{
	ops_fixture fx;
	fx.ds.register_desc<ops_test::keyed>("ops.keyed");
	const json::object generated = desc::to_json_schema(*fx.ds.find_schema("ops.keyed"), fx.ds.schemas());
	for (const char* name : { "gain", "note", "preferred" }) {
		BOOST_TEST_CONTEXT(name) {
			const json::object& field = generated.at("properties").as_object().at(name).as_object();
			BOOST_REQUIRE(field.contains("anyOf"));
			const json::array& options = field.at("anyOf").as_array();
			BOOST_REQUIRE_EQUAL(options.size(), 2u);
			BOOST_TEST(options[1].as_object().at("type").as_string() == "null");
		}
	}
}

BOOST_AUTO_TEST_CASE(AnOptionalOfATypeWithACodecIsListedAmongTheCodecFields)
{
	const auto fields = desc::schema_generator<ops_test::optional_holder>::codec_fields();
	BOOST_CHECK(std::ranges::find(fields, std::string_view{ "boxed" }) != fields.end());
}

BOOST_FIXTURE_TEST_CASE(ANullForAnOptionalFieldIsNotABadValue, ops_fixture)
{
	ops_test::keyed value;
	value.gain = 2.0f;
	value.deserialize(ds, parse(R"({ "gain": null })"));
	BOOST_TEST(!value.gain.has_value());
}

BOOST_AUTO_TEST_CASE(DiffThenApplyGivesTheEditedValue_AndAnotherDiffIsEmpty)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const json::value base = json::parse(R"({ "counts": { "a": 1, "b": 2, "gone": 9 },
		"parts": { "p": { "scale": 1.0, "flag": false } }, "gain": 0.5 })");
	const json::value edited = json::parse(R"({ "counts": { "a": 1, "b": 3, "c": 4 },
		"parts": { "p": { "scale": 2.0, "flag": false }, "q": { "scale": 1.0, "flag": true } } })");

	json::value applied = base;
	for (const auto& change : desc::diff(schema, base, edited)) {
		if (change.value.is_null()) {
			desc::json_pointer_remove(applied, change.pointer);
		} else {
			desc::json_pointer_set(applied, change.pointer, change.value);
		}
	}
	BOOST_CHECK(applied == edited);
	BOOST_TEST(desc::diff(schema, applied, edited).empty());
}

BOOST_AUTO_TEST_CASE(AMapKeyWithASlashOrATildeIsEscapedInItsPointer_AndAnEmptyKeyIsRefused)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const auto changes = desc::diff(schema, json::parse(R"({ "counts": {} })"), json::parse(R"({ "counts": { "a/b": 1, "x~y": 2 } })"));
	BOOST_REQUIRE_EQUAL(changes.size(), 2u);
	BOOST_TEST(changes[0].pointer == "/counts/a~1b");
	BOOST_TEST(changes[1].pointer == "/counts/x~0y");

	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts/a~1b", json::value(1) }) == desc::override_status::valid));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts/", json::value(1) }) == desc::override_status::bad_value));
	BOOST_TEST((desc::validate_override(schema, desc::json_change{ "/counts", json::parse(R"({ "": 1 })") }) == desc::override_status::bad_value));
}

BOOST_FIXTURE_TEST_CASE(AMapWithAnEmptyKeyIsNotRead, ops_fixture)
{
	ops_test::keyed value;
	value.counts = { { "keep", 1 } };
	value.deserialize(ds, parse(R"({ "counts": { "": 5, "other": 2 } })"));
	BOOST_CHECK((value.counts == std::map<std::string, int>{ { "keep", 1 } }));
}

BOOST_AUTO_TEST_CASE(AListOfStructuresIsCheckedByTheStructure_TheFailureNamesTheItemAndTheField)
{
	const auto schema = desc::schema_generator<ops_test::listed>::make("ops.listed", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	using desc::override_status;
	const auto check_object = [&](const char* patch) {
		return desc::check_override_object(schema, json::parse(patch).as_object(), nullptr, &registry);
	};
	const auto check = [&](std::string_view pointer, const char* value) {
		return desc::validate_override(schema, desc::json_change{ std::string(pointer), json::parse(value) }, &registry);
	};

	BOOST_TEST((check_object(R"({"parts":[]})").status == override_status::valid));
	BOOST_TEST((check_object(R"({"parts":[{"scale":1.0},{"flag":true},{}]})").status == override_status::valid));

	// the fourth item has a field of the wrong type: the failure is the field, with its full path
	const auto wrong = check_object(R"({"parts":[{"scale":1.0},{"scale":2.0},{"flag":true},{"scale":"wide"},{"scale":3.0}]})");
	BOOST_TEST((wrong.status == override_status::bad_value));
	BOOST_TEST(wrong.pointer == "/parts/3/scale");
	BOOST_TEST(desc::override_expectation(schema, wrong, &registry) == "a value of kind f32");

	const auto unknown = check_object(R"({"parts":[{"scale":1.0},{"gone":1}]})");
	BOOST_TEST((unknown.status == override_status::stale));
	BOOST_TEST(unknown.pointer == "/parts/1/gone");

	// an item that is no object is a bad value at its own index; the first failure ends the check
	const auto item = check_object(R"({"parts":[{"scale":1.0},5,{"scale":"x"}]})");
	BOOST_TEST((item.status == override_status::bad_value));
	BOOST_TEST(item.pointer == "/parts/1");
	BOOST_TEST(desc::override_expectation(schema, item, &registry) == "an object of 'ops.inner'");

	// the same through validate_override: the whole list, an item, a field in an item
	BOOST_TEST((check("/parts", R"([{"scale":1.0},{"scale":"wide"}])") == override_status::bad_value));
	BOOST_TEST((check("/parts", R"([{"scale":1.0},{"flag":false}])") == override_status::valid));
	BOOST_TEST((check("/parts/2", R"({"scale":"wide"})") == override_status::bad_value));
	BOOST_TEST((check("/parts/2", R"({"scale":2.0})") == override_status::valid));
	BOOST_TEST((check("/parts/2", "7") == override_status::bad_value));
	BOOST_TEST((check("/parts/2/scale", R"("wide")") == override_status::bad_value));
	BOOST_TEST((check("/parts/2/scale", "2.5") == override_status::valid));
	BOOST_TEST((check("/parts/2/gone", "1") == override_status::stale));

	// without the schema of the items nothing is known about them: as before
	BOOST_TEST((desc::check_override_object(schema, json::parse(R"({"parts":[{"scale":"wide"}]})").as_object(), nullptr, nullptr).status == override_status::valid));
}

BOOST_AUTO_TEST_CASE(OverrideExpectation_NamesWhatTheFieldWants)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	const auto expectation = [&](const char* patch) {
		const auto failure = desc::check_override_object(schema, json::parse(patch).as_object(), nullptr, &registry);
		return desc::override_expectation(schema, failure, &registry);
	};
	// a map of structures is read like a list of them: the value that fails, not the whole map
	BOOST_TEST(expectation(R"({"parts":{"p":{"scale":"wide"}}})") == "a value of kind f32");
	BOOST_TEST(expectation(R"({"parts":{"p":5}})") == "an object of 'ops.inner'");
	// a map of plain values is reported as a whole: what it wants is an object of its values
	BOOST_TEST(expectation(R"({"counts":{"a":"x"}})") == "an object (key to value)");
	BOOST_TEST(expectation(R"({"gain":"x"})") == "a value of kind f32");
	// a stale pointer and a valid object name nothing
	BOOST_TEST(expectation(R"({"parts":{"p":{"gone":1}}})").empty());
	BOOST_TEST(expectation(R"({"counts":{"a":1}})").empty());
}

BOOST_AUTO_TEST_CASE(AMapOfStructuresIsCheckedByItsValues_TheFailureNamesTheKeyAndTheField)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	using desc::override_status;
	const auto check_object = [&](const char* patch) {
		return desc::check_override_object(schema, json::parse(patch).as_object(), nullptr, &registry);
	};

	BOOST_TEST((check_object(R"({"parts":{}})").status == override_status::valid));
	BOOST_TEST((check_object(R"({"parts":{"p":{"scale":2.0},"q":null}})").status == override_status::valid));

	const auto wrong = check_object(R"({"parts":{"p":{"scale":1.0},"q":{"scale":"wide"}}})");
	BOOST_TEST((wrong.status == override_status::bad_value));
	BOOST_TEST(wrong.pointer == "/parts/q/scale");

	// the key is escaped the way a pointer escapes it
	BOOST_TEST(check_object(R"({"parts":{"a/b":{"scale":"x"}}})").pointer == "/parts/a~1b/scale");
	BOOST_TEST(check_object(R"({"parts":{"a~b":{"scale":"x"}}})").pointer == "/parts/a~0b/scale");
	BOOST_TEST(check_object(R"({"parts":{"~/":{"flag":"x"}}})").pointer == "/parts/~0~1/flag");

	const auto value = check_object(R"({"parts":{"p":5}})");
	BOOST_TEST((value.status == override_status::bad_value));
	BOOST_TEST(value.pointer == "/parts/p");

	const auto empty_key = check_object(R"({"parts":{"":{}}})");
	BOOST_TEST((empty_key.status == override_status::bad_value));
	BOOST_TEST(empty_key.pointer == "/parts/");

	const auto unknown = check_object(R"({"parts":{"p":{"gone":1}}})");
	BOOST_TEST((unknown.status == override_status::stale));
	BOOST_TEST(unknown.pointer == "/parts/p/gone");
	BOOST_TEST(desc::override_owner(schema, unknown, &registry) == "ops.inner");
	BOOST_TEST(desc::override_owner(schema, check_object(R"({"gain":"x"})"), &registry) == "ops.keyed");
}

BOOST_FIXTURE_TEST_CASE(ListsAndStructuresInsideAnItemAreCheckedToo_TheLoadLogCarriesTheFullPointer, ops_fixture)
{
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	registry.add(desc::parse_type_schema(json::parse(R"({
		"name": "ops.row", "kind": "struct",
		"fields": [
			{ "name": "title", "kind": "string" },
			{ "name": "cells", "kind": "array", "element": "structure", "ref_type": "ops.inner" },
			{ "name": "limits", "kind": "structure", "ref_type": "ops.inner" }
		]
	})").as_object(), &registry));
	const auto holder = desc::parse_type_schema(json::parse(R"({
		"name": "ops.rows_holder", "kind": "component",
		"fields": [ { "name": "rows", "kind": "array", "element": "structure", "ref_type": "ops.row" } ]
	})").as_object(), &registry);
	using desc::override_status;
	const auto check_object = [&](const char* patch) {
		return desc::check_override_object(holder, json::parse(patch).as_object(), nullptr, &registry);
	};
	const auto check = [&](std::string_view pointer, const char* value) {
		return desc::validate_override(holder, desc::json_change{ std::string(pointer), json::parse(value) }, &registry);
	};

	BOOST_TEST((check_object(R"({"rows":[{"title":"a","cells":[{"scale":1.0}],"limits":{"flag":true}},{}]})").status == override_status::valid));

	const auto in_list = check_object(R"({"rows":[{},{"cells":[{"scale":1.0},{"scale":"x"}]}]})");
	BOOST_TEST((in_list.status == override_status::bad_value));
	BOOST_TEST(in_list.pointer == "/rows/1/cells/1/scale");
	BOOST_TEST(desc::override_expectation(holder, in_list, &registry) == "a value of kind f32");

	const auto in_structure = check_object(R"({"rows":[{"limits":{"scale":"x"}}]})");
	BOOST_TEST((in_structure.status == override_status::bad_value));
	BOOST_TEST(in_structure.pointer == "/rows/0/limits/scale");
	BOOST_TEST(desc::override_expectation(holder, in_structure, &registry) == "a value of kind f32");

	const auto in_item = check_object(R"({"rows":[{"cells":[3]}]})");
	BOOST_TEST(in_item.pointer == "/rows/0/cells/0");
	BOOST_TEST(desc::override_expectation(holder, in_item, &registry) == "an object of 'ops.inner'");

	const auto gone_in_row = check_object(R"({"rows":[{"gone":1}]})");
	BOOST_TEST((gone_in_row.status == override_status::stale));
	BOOST_TEST(desc::override_owner(holder, gone_in_row, &registry) == "ops.row");
	const auto gone_in_cell = check_object(R"({"rows":[{"cells":[{"gone":1}]}]})");
	BOOST_TEST(gone_in_cell.pointer == "/rows/0/cells/0/gone");
	BOOST_TEST(desc::override_owner(holder, gone_in_cell, &registry) == "ops.inner");

	BOOST_TEST((check("/rows/1", R"({"cells":[{"scale":"x"}]})") == override_status::bad_value));
	BOOST_TEST((check("/rows/1/cells/0", R"({"scale":"x"})") == override_status::bad_value));
	BOOST_TEST((check("/rows/1/cells/0/scale", "2.0") == override_status::valid));
	BOOST_TEST((check("/rows/1/limits", R"({"scale":"x"})") == override_status::bad_value));
	BOOST_TEST((check("/rows/1/limits/gone", "1") == override_status::stale));

	std::mutex logged_mutex;
	std::vector<std::string> logged;
	const engine::log_sink_handle sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view text) {
		if (level != engine::log_level::warn) return;
		std::lock_guard lock(logged_mutex);
		logged.emplace_back(text);
	});
	check("/rows/1", R"({"cells":[{"scale":1.0},{"scale":"x"}]})");
	check("/rows/0/limits/gone", "1");
	const auto messages = [&] {
		std::lock_guard lock(logged_mutex);
		return logged;
	}();
	BOOST_REQUIRE(messages.size() == 2);
	BOOST_TEST(messages[0].find("'/rows/1/cells/1/scale'") != std::string::npos);
	BOOST_TEST(messages[0].find("expected a value of kind f32") != std::string::npos);
	BOOST_TEST(messages[1].find("'/rows/0/limits/gone'") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AMapOfStructuresIsCheckedByTheStructure)
{
	const auto schema = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	desc::schema_registry registry;
	registry.add(desc::schema_generator<ops_test::inner>::make("ops.inner", 1, desc::schema_kind::structure));
	const auto check = [&](std::string_view pointer, const char* value) {
		return desc::validate_override(schema, desc::json_change{ std::string(pointer), json::parse(value) }, &registry);
	};
	BOOST_TEST((check("/parts/p", R"({ "scale": 2.0 })") == desc::override_status::valid));
	BOOST_TEST((check("/parts/p", R"({ "scale": "wide" })") == desc::override_status::bad_value));
	BOOST_TEST((check("/parts/p", R"({ "nope": 1 })") == desc::override_status::stale));
	BOOST_TEST((check("/parts/p/scale", "2.5") == desc::override_status::valid));
	BOOST_TEST((check("/parts/p/scale", R"("wide")") == desc::override_status::bad_value));
	BOOST_TEST((check("/parts", R"({ "p": { "scale": "wide" } })") == desc::override_status::bad_value));
	BOOST_TEST((check("/parts", R"({ "p": null })") == desc::override_status::valid));
}

BOOST_FIXTURE_TEST_CASE(ANullForAnOptionalFieldIsNoWarning, ops_fixture)
{
	std::atomic<int> warnings = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&warnings](std::string_view, engine::log_level level, std::string_view) {
		if (level == engine::log_level::warn) ++warnings;
	});
	ops_test::keyed value;
	value.gain = 2.0f;
	value.deserialize(ds, parse(R"({ "gain": null, "note": null })"));
	BOOST_TEST(!value.gain.has_value());
	BOOST_TEST(warnings.load() == 0);
}

// What the assembler does with a __parent: the parent's values are copied, then the child's data is read over them.
BOOST_FIXTURE_TEST_CASE(ANullForAnOptionalFieldResetsItWhateverTheParentSet_StdOptionalAttributeAndRuntime, ops_fixture)
{
	// std::optional: nothing
	ops_test::keyed typed_parent;
	typed_parent.deserialize(ds, parse(R"({ "gain": 2.0 })"));
	ops_test::keyed typed_child;
	typed_parent.copy_to(typed_child);
	BOOST_REQUIRE(typed_child.gain.has_value());
	typed_child.deserialize(ds, parse(R"({ "gain": null })"));
	BOOST_TEST(!typed_child.gain.has_value());

	// field_attr::optional() on a plain member: the default of the schema, not the parent's value
	ops_test::attr_optional_desc plain_parent;
	plain_parent.deserialize(ds, parse(R"({ "level": 3.0, "label": "set" })"));
	ops_test::attr_optional_desc plain_child;
	plain_parent.copy_to(plain_child);
	BOOST_TEST(plain_child.level == 3.0f);
	plain_child.deserialize(ds, parse(R"({ "level": null, "label": null })"));
	BOOST_TEST(plain_child.level == 7.0f);
	BOOST_TEST(plain_child.label == "x");

	// a runtime schema: the default when it has one, the empty value of the kind when it has none (enum: its first item,
	// structure: its fields at their defaults, desc_ref: no reference)
	register_health(ds);
	BOOST_REQUIRE(ds.register_schema(desc::parse_type_schema(json::parse(R"({
		"name": "ops.runtime_optional", "kind": "component",
		"fields": [
			{ "name": "hp", "kind": "f32", "default": 100, "optional": true },
			{ "name": "extra", "kind": "f32", "optional": true },
			{ "name": "state", "kind": "enumeration", "ref_type": "ops_mode", "optional": true },
			{ "name": "inner", "kind": "structure", "ref_type": "ops.inner", "optional": true },
			{ "name": "tag", "kind": "res_tag", "optional": true },
			{ "name": "ref", "kind": "node_ref", "optional": true },
			{ "name": "target", "kind": "entity", "optional": true }
		]
	})").as_object(), &ds.schemas())));
	const auto parent = spawn("ops.runtime_optional");
	const auto child = spawn("ops.runtime_optional");
	BOOST_REQUIRE(parent);
	BOOST_REQUIRE(child);
	parent->deserialize(ds, parse(R"({ "hp": 5.0, "extra": 3.0, "state": "automatic", "inner": { "scale": 9.0, "flag": true }, "tag": "res://a.png", "ref": "abc" })"));
	parent->copy_to(*child);
	BOOST_TEST(child->get("/hp").as_double() == 5.0);
	BOOST_TEST(child->get("/inner").at("scale").as_double() == 9.0);
	BOOST_TEST(child->get("/ref").as_string() == "0000000000000abc");
	child->deserialize(ds, parse(R"({ "hp": null, "extra": null, "state": null, "inner": null, "tag": null, "ref": null, "target": null })"));
	BOOST_TEST(child->get("/hp").as_double() == 100.0);
	BOOST_TEST(child->get("/extra").as_double() == 0.0);
	BOOST_TEST(child->get("/state").as_string() == "off");
	BOOST_TEST(child->get("/inner").at("scale").as_double() == 1.0);
	BOOST_TEST(!child->get("/inner").at("flag").as_bool());
	BOOST_TEST(child->get("/tag").as_string() == "");
	BOOST_TEST(child->get("/ref").as_string() == "0000000000000000");
	BOOST_TEST(child->get("/target").is_null());
}

BOOST_AUTO_TEST_CASE(ARuntimeCustomFieldCannotBeOptionalWithoutADefault)
{
	BOOST_CHECK_THROW(desc::parse_type_schema(json::parse(R"({
		"name": "ops.bad_optional", "kind": "component",
		"fields": [ { "name": "blob", "kind": "custom", "optional": true } ]
	})").as_object()), std::runtime_error);
	BOOST_CHECK_NO_THROW(desc::parse_type_schema(json::parse(R"({
		"name": "ops.fine_optional", "kind": "component",
		"fields": [ { "name": "blob", "kind": "custom", "optional": true, "default": { "a": 1 } } ]
	})").as_object()));
}

BOOST_FIXTURE_TEST_CASE(ANullOverrideIsValidForEveryKindOfOptionalField, ops_fixture)
{
	BOOST_REQUIRE(ds.register_schema(desc::parse_type_schema(json::parse(R"({
		"name": "ops.runtime_optional2", "kind": "component",
		"fields": [ { "name": "hp", "kind": "f32", "default": 100, "optional": true }, { "name": "must", "kind": "f32", "default": 1 } ]
	})").as_object())));
	const auto runtime = *ds.find_schema("ops.runtime_optional2");
	const auto typed_std = desc::schema_generator<ops_test::keyed>::make("ops.keyed", 1, desc::schema_kind::component);
	const auto typed_attr = desc::schema_generator<ops_test::attr_optional_desc>::make("ops.attr_optional", 1, desc::schema_kind::component);
	const auto null_at = [](const desc::type_schema& schema, const char* pointer) {
		return desc::validate_override(schema, desc::json_change{ pointer, json::value() });
	};
	BOOST_TEST((null_at(typed_std, "/gain") == desc::override_status::valid));
	BOOST_TEST((null_at(typed_attr, "/level") == desc::override_status::valid));
	BOOST_TEST((null_at(runtime, "/hp") == desc::override_status::valid));
	BOOST_TEST((null_at(runtime, "/must") == desc::override_status::bad_value));
}

namespace {

	constexpr const char* k_mesh_range = R"({ "offset": 16, "size": 48, "layout": "f32x3",
		"sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" })";

	desc::type_schema blob_schema()
	{
		return desc::parse_type_schema(json::parse(R"({
			"name": "ops.blob_mesh", "fields": [ { "name": "vertices", "kind": "binary_ref" }, { "name": "note", "kind": "string" } ]
		})").as_object());
	}
}

BOOST_AUTO_TEST_CASE(ABinaryRefFitsARangeOrTheOldInlineArray)
{
	const auto fits = [](const json::value& value) {
		return desc::json_fits(desc::field_kind::binary_ref, desc::field_kind::boolean, nullptr, value);
	};
	BOOST_TEST(fits(json::parse(k_mesh_range)));
	BOOST_TEST(fits(json::parse("[1, 2, 3]")));
	BOOST_TEST(!fits(json::parse(R"({ "offset": 16, "size": 48, "layout": "f32x3" })")));
	BOOST_TEST(!fits(json::parse(R"({ "offset": -1, "size": 48, "layout": "f32x3", "sha256": "00" })")));
	BOOST_TEST(!fits(json::value("res://mesh.geom.bin")));
	// #1180: null is "no range", what an empty slot is written as; a range is closed, an extra member is not one.
	BOOST_TEST(fits(json::value()));
	json::object extra = json::parse(k_mesh_range).as_object();
	extra["stride"] = 12;
	BOOST_TEST(!fits(json::value(extra)));
}

BOOST_AUTO_TEST_CASE(TheJsonSchemaOfABinaryRefIsAReadOnlyRange)
{
	desc::schema_registry registry;
	const json::object generated = desc::to_json_schema(blob_schema(), registry);
	const json::object& vertices = generated.at("properties").as_object().at("vertices").as_object();
	BOOST_TEST(vertices.at("readOnly").as_bool());
	const json::array& forms = vertices.at("oneOf").as_array();
	BOOST_REQUIRE_EQUAL(forms.size(), 3u);
	const json::object& range = forms[0].as_object();
	BOOST_TEST(range.at("type").as_string() == "object");
	BOOST_TEST(range.at("required").as_array().size() == 4u);
	BOOST_TEST(range.at("additionalProperties").as_bool() == false);
	BOOST_TEST(range.at("properties").as_object().at("offset").as_object().at("type").as_string() == "integer");
	BOOST_TEST(range.at("properties").as_object().at("sha256").as_object().contains("pattern"));
	BOOST_TEST(forms[1].as_object().at("type").as_string() == "array");
	BOOST_TEST(forms[2].as_object().at("type").as_string() == "null");
}

BOOST_AUTO_TEST_CASE(ABinaryRefIsCheckedWholeAndNeverInPart)
{
	const desc::type_schema schema = blob_schema();
	const auto status_of = [&](const char* pointer, json::value value) {
		return desc::validate_override(schema, desc::json_change{ pointer, std::move(value) });
	};
	BOOST_TEST((status_of("/vertices", json::parse(k_mesh_range)) == desc::override_status::valid));
	BOOST_TEST((status_of("/vertices/size", json::value(4)) == desc::override_status::bad_value));
	BOOST_TEST((status_of("/vertices", json::value("res://a.bin")) == desc::override_status::bad_value));
	BOOST_TEST((status_of("/vertices", json::value()) == desc::override_status::valid));

	const desc::override_failure failure = desc::check_override_object(schema, json::parse(R"({ "vertices": { "offset": 1 } })").as_object());
	BOOST_TEST((failure.status == desc::override_status::bad_value));
	BOOST_TEST(failure.pointer == "/vertices");
	BOOST_TEST(desc::override_expectation(schema, failure).find("saving the mesh") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ARuntimeBinaryRefHasNoDefaultNoOptionAndIsNoElement)
{
	const auto parses = [](const char* field) {
		const std::string text = std::string(R"({ "name": "ops.bad_blob", "fields": [ )") + field + " ] }";
		desc::parse_type_schema(json::parse(text).as_object());
	};
	BOOST_CHECK_NO_THROW(parses(R"({ "name": "v", "kind": "binary_ref" })"));
	BOOST_CHECK_THROW(parses(R"({ "name": "v", "kind": "binary_ref", "optional": true })"), std::runtime_error);
	BOOST_CHECK_THROW(parses(R"({ "name": "v", "kind": "binary_ref", "default": [1] })"), std::runtime_error);
	BOOST_CHECK_THROW(parses(R"({ "name": "v", "kind": "array", "element": "binary_ref" })"), std::runtime_error);
	BOOST_CHECK_THROW(parses(R"({ "name": "v", "kind": "binary_ref", "key": "/mesh/vertices" })"), std::runtime_error);
}

// A range of the binary file is a root field: no structure holds one, so nothing that walks nested values meets one.
BOOST_AUTO_TEST_CASE(ABinaryRefIsNeverNested)
{
	const auto schema = [](const char* text, const desc::schema_registry* resolve = nullptr) {
		return desc::parse_type_schema(json::parse(text).as_object(), resolve);
	};
	BOOST_CHECK_THROW(schema(R"({ "name": "ops.blob_part", "kind": "struct", "fields": [ { "name": "v", "kind": "binary_ref" } ] })"),
		std::runtime_error);

	desc::schema_registry registry;
	BOOST_REQUIRE(registry.add(schema(R"({ "name": "ops.blob_root", "fields": [ { "name": "v", "kind": "binary_ref" } ] })")));
	BOOST_CHECK_THROW(schema(R"({ "name": "ops.holder", "fields": [ { "name": "m", "kind": "structure", "ref_type": "ops.blob_root" } ] })",
		&registry), std::runtime_error);
	BOOST_CHECK_THROW(schema(R"({ "name": "ops.lister", "fields": [ { "name": "m", "kind": "array", "element": "structure",
		"ref_type": "ops.blob_root" } ] })", &registry), std::runtime_error);

	// Parsed without the registry, the nesting is only seen when the schema is added; in either order.
	BOOST_CHECK(registry.add(schema(R"({ "name": "ops.mapper", "fields": [ { "name": "m", "kind": "array", "element": "structure",
		"ref_type": "ops.blob_root" } ] })")) == nullptr);
	BOOST_REQUIRE(registry.add(schema(R"({ "name": "ops.early", "fields": [ { "name": "m", "kind": "array", "element": "structure",
		"ref_type": "ops.blob_late" } ] })")));
	BOOST_CHECK(registry.add(schema(R"({ "name": "ops.blob_late", "fields": [ { "name": "v", "kind": "binary_ref" } ] })")) == nullptr);
	BOOST_CHECK(registry.find("ops.blob_late") == nullptr);
}

BOOST_FIXTURE_TEST_CASE(ARuntimeBinaryRefKeepsItsRangeInTheBlob, ops_fixture)
{
	BOOST_REQUIRE(ds.register_schema(blob_schema()));
	const auto first = spawn("ops.blob_mesh");
	const auto second = spawn("ops.blob_mesh");
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(second);
	BOOST_TEST(first->get("/vertices").is_null());
	first->deserialize(ds, parse((std::string(R"({ "vertices": )") + k_mesh_range + " }").c_str()));
	first->copy_to(*second);
	BOOST_TEST(second->get("/vertices") == json::parse(k_mesh_range));
	// Not a range: the field keeps what it had.
	second->deserialize(ds, parse(R"({ "vertices": "res://elsewhere.bin" })"));
	BOOST_TEST(second->get("/vertices") == json::parse(k_mesh_range));
}

BOOST_AUTO_TEST_SUITE_END()
