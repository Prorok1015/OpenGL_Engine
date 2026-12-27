#include <boost/test/unit_test.hpp>
#if SNK_HAS_ASSIMP
#include "edt_import_problems.h"
#include "test_scene_env.hpp"
#include <snk/model_import/mdl_import.h>
#include <snk/scene/scn_timeline_desc.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/json.hpp>

// EPIC-83 US-83-C (#1474): the model import writes each clip as a .anim.desc beside the prefab: on every import (it is
// derived from the model, as the geometry is), under a file name that is safe and unique in any case, its tracks on the
// nodes of the prefab by their node ids.
namespace {

namespace json = boost::json;

// One triangle; "Parent" (the root) with the children "Child" and "Tilted"; the clip "Move" moves the root along x.
constexpr std::string_view GLTF = R"GLTF({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Parent","translation":[1,2,3],"rotation":[0,0.7071068,0,0.7071068],"scale":[2,2,2],"children":[1,2]},{"name":"Child","mesh":0,"translation":[0,5,0]},{"name":"Tilted","rotation":[0.23911761839433449,0.3696438106143861,-0.09904576054128762,0.8923991008325228]}],"meshes":[{"name":"TriMesh","primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"material":0}]}],"materials":[{"name":"Red","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}}],"animations":[{"name":"Move","samplers":[{"input":4,"output":5,"interpolation":"LINEAR"}],"channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]}],"buffers":[{"byteLength":136,"uri":"data:application/octet-stream;base64,AACAvwAAgL8AAAAAAACAPwAAgL8AAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAD8AAIA/AAABAAIAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAIEEAAAAAAAAAAA=="}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},{"buffer":0,"byteOffset":72,"byteLength":24},{"buffer":0,"byteOffset":96,"byteLength":6},{"buffer":0,"byteOffset":104,"byteLength":8},{"buffer":0,"byteOffset":112,"byteLength":24}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,-1,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[2]},{"bufferView":5,"componentType":5126,"count":2,"type":"VEC3"}]})GLTF";

class memory_files final : public mdl::file_source
{
public:
	memory_files(std::string name, std::string_view text) : m_name(std::move(name))
	{
		m_bytes.resize(text.size());
		std::memcpy(m_bytes.data(), text.data(), text.size());
	}

	mdl::opened_file open(std::string_view name) override
	{
		if (name != m_name) return {};
		return { &m_bytes, {} };
	}

	bool exists(std::string_view name) override { return name == m_name; }

private:
	std::string m_name;
	std::vector<std::byte> m_bytes;
};

// memory:// as it is: what was stored stays there, and a later import finds it.
struct keeping_sink final : mdl::import_sink
{
	bool exists(const res::tag& tag) override { return files.contains(std::string(tag.view())); }
	void store(const res::tag& tag, const std::vector<std::byte>& bytes) override
	{
		files[std::string(tag.view())] = std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	std::map<std::string, std::string> files;
};

mdl::import_result import(std::string_view text, keeping_sink& sink, std::string_view stem = "m")
{
	memory_files files("m.gltf", text);
	mdl::import_options options;
	options.display_name = "m.gltf";
	options.geometry_tag = res::tag{ std::format("memory://clips/{}.geom.desc", stem) };
	options.prefab_tag = res::tag{ std::format("memory://clips/{}.prefab.desc", stem) };
	return mdl::import_model("m.gltf", files, sink, options);
}

std::vector<std::string> timelines(const keeping_sink& sink)
{
	std::vector<std::string> out;
	for (const auto& [tag, bytes] : sink.files) {
		if (tag.ends_with(".anim.desc")) out.push_back(tag);
	}
	return out;
}

std::string with_animations(std::string_view animations)
{
	std::string text(GLTF);
	const std::size_t begin = text.find("\"animations\":[");
	const std::size_t end = text.find("],\"buffers\"", begin);
	text.replace(begin, end + 1 - begin, std::string("\"animations\":[") + std::string(animations) + "]");
	// Accessor 6: the times 0 and 1, two floats of the texture coordinates.
	BOOST_REQUIRE(text.ends_with("]}"));
	text.insert(text.size() - 2, R"(,{"bufferView":2,"byteOffset":4,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]})");
	return text;
}

constexpr int k_two_seconds = 4;
constexpr int k_one_second = 6;

std::string animation(std::string_view name, int node = 0, int times = k_two_seconds)
{
	return std::format(R"({{"name":"{}","samplers":[{{"input":{},"output":5,"interpolation":"LINEAR"}}],"channels":[{{"sampler":0,"target":{{"node":{},"path":"translation"}}}}]}})",
		name, times, node);
}

std::string node_id_of(const json::object& node, std::string_view name)
{
	const json::value* children = node.if_contains("children");
	if (!children) return {};
	for (const json::value& child : children->as_array()) {
		const json::object& below = child.as_object();
		if (const json::value* own = below.if_contains("name"); own && own->as_string() == name) return std::string(below.at("__id").as_string());
		if (std::string found = node_id_of(below, name); !found.empty()) return found;
	}
	return {};
}

const json::array& collection_clips(const json::object& prefab)
{
	return prefab.at("components").as_object().at("animation_collection_desc").as_object().at("clips").as_array();
}

}

BOOST_FIXTURE_TEST_SUITE(MdlClipTimelineImportTests, test_util::scene_env)

// A model changed between two imports into the same place: the .anim.desc follows it (here the clip moves another node),
// as the geometry does; and the node a track names is the prefab's node of that name, by its id.
BOOST_AUTO_TEST_CASE(EveryImportWritesTheTimeline_OnTheNodesOfThePrefab)
{
	keeping_sink sink;
	const mdl::import_result first = import(with_animations(animation("Move")), sink);
	BOOST_REQUIRE_MESSAGE(first.error.empty(), first.error);
	BOOST_REQUIRE_EQUAL(timelines(sink).size(), 1u);
	const std::string tag = timelines(sink)[0];
	BOOST_TEST(tag == "memory://clips/m.Move.anim.desc");
	BOOST_TEST((std::find(first.tags.begin(), first.tags.end(), res::tag{ tag }) != first.tags.end()));
	// The animated root of the file is below the prefab's root, the player's node (#2107).
	const std::string animated_root = node_id_of(first.prefab, "Parent");
	BOOST_REQUIRE(!animated_root.empty());
	const json::value before = json::parse(sink.files.at(tag));
	const json::array& root_target = before.as_object().at("tracks").as_array().at(0).as_object().at("target").as_array();
	BOOST_REQUIRE_EQUAL(root_target.size(), 1u);
	BOOST_TEST(root_target[0].as_string() == animated_root);

	const mdl::import_result second = import(with_animations(animation("Move", 2)), sink);
	BOOST_REQUIRE_MESSAGE(second.error.empty(), second.error);
	BOOST_REQUIRE_EQUAL(timelines(sink).size(), 1u);
	const json::value after = json::parse(sink.files.at(tag));
	const json::array& target = after.as_object().at("tracks").as_array().at(0).as_object().at("target").as_array();
	BOOST_REQUIRE_EQUAL(target.size(), 1u);
	const std::string tilted = node_id_of(second.prefab, "Tilted");
	BOOST_REQUIRE(!tilted.empty());
	BOOST_TEST(target[0].as_string() == tilted);

	put("m.Move.anim.desc", sink.files.at(tag));
	const auto loaded = load<scn::timeline_desc>(tag_of("m.Move.anim.desc"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST(scn::timeline_problems(*loaded).empty());
}

// Names from the model file: anything but [A-Za-z0-9_-] is '_', no name is "clip", a name taken in any case gets _2, a
// long one is cut so the file name stays within 255 bytes.
BOOST_AUTO_TEST_CASE(ClipFileNames_AreSafe_Unique_AndShort)
{
	keeping_sink sink;
	const std::string long_name(300, 'L');
	const std::string animations = animation(R"(Walk/..\\x:y)") + "," + animation("") + "," + animation("Walk") + "," + animation("walk") + ","
		+ animation(long_name);
	const mdl::import_result out = import(with_animations(animations), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const std::vector<std::string> found = timelines(sink);
	const auto has = [&](std::string_view tag) { return std::find(found.begin(), found.end(), tag) != found.end(); };
	BOOST_TEST(has("memory://clips/m.Walk____x_y.anim.desc"));
	BOOST_TEST(has("memory://clips/m.Walk.anim.desc"));
	BOOST_TEST(has("memory://clips/m.walk_2.anim.desc"));
	BOOST_TEST(found.size() == 5u);
	for (const std::string& tag : found) {
		const std::string_view name = std::string_view(tag).substr(std::string_view("memory://clips/").size());
		BOOST_TEST(name.size() <= 255u, name);
		BOOST_TEST(name.find('/') == std::string_view::npos, name);
		BOOST_TEST(name.find('\\') == std::string_view::npos, name);
	}
}

// The collection of a new import is of version 2 already: the editor stamps it as current, so no migration would look at it.
BOOST_AUTO_TEST_CASE(TheCollection_RefersToTheTimelines_InTheOrderOfTheModel)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Walk") + "," + animation("Attack") + "," + animation("walk")), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "Walk" }, { "timeline", "memory://clips/m.Walk.anim.desc" } },
		json::object{ { "name", "Attack" }, { "timeline", "memory://clips/m.Attack.anim.desc" } },
		json::object{ { "name", "walk" }, { "timeline", "memory://clips/m.walk_2.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
	BOOST_TEST(timelines(sink).size() == expected.size());
}

// #1986: animations of one name were one clip of the tracks of both, as long as the last.
BOOST_AUTO_TEST_CASE(ClipsOfOneName_AreClipsOfTheirOwn_EachWithItsTracksAndItsLength)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Move") + "," + animation("Move", 2, k_one_second)), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "Move" }, { "timeline", "memory://clips/m.Move.anim.desc" } },
		json::object{ { "name", "Move_2" }, { "timeline", "memory://clips/m.Move_2.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
	BOOST_REQUIRE_EQUAL(timelines(sink).size(), 2u);
	const std::string tilted = node_id_of(out.prefab, "Tilted");
	BOOST_REQUIRE(!tilted.empty());
	const auto check = [&sink](std::string_view file, double duration, const json::array& target) {
		const json::value clip = json::parse(sink.files.at(std::string(file)));
		BOOST_TEST(clip.at("duration").to_number<double>() == duration, boost::test_tools::tolerance(1e-6));
		for (const json::value& track : clip.at("tracks").as_array()) {
			BOOST_TEST((track.at("target").as_array() == target), json::serialize(track));
		}
	};
	const std::string animated_root = node_id_of(out.prefab, "Parent");
	check("memory://clips/m.Move.anim.desc", 2.0, json::array{ json::string(animated_root) });
	check("memory://clips/m.Move_2.anim.desc", 1.0, json::array{ json::string(animated_root), json::string(tilted) });
	BOOST_REQUIRE_EQUAL(out.renamed_clips.size(), 1u);
	BOOST_TEST(out.renamed_clips[0].from == "Move");
	BOOST_TEST(out.renamed_clips[0].to == "Move_2");
}

BOOST_AUTO_TEST_CASE(ARepeatedName_IsNotGivenANameTheModelHas)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Move") + "," + animation("Move") + "," + animation("Move_2", 2) + ","
		+ animation("Move")), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "Move" }, { "timeline", "memory://clips/m.Move.anim.desc" } },
		json::object{ { "name", "Move_3" }, { "timeline", "memory://clips/m.Move_3.anim.desc" } },
		json::object{ { "name", "Move_2" }, { "timeline", "memory://clips/m.Move_2.anim.desc" } },
		json::object{ { "name", "Move_4" }, { "timeline", "memory://clips/m.Move_4.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
}

// A level names a clip by its file. "Mo?ve" has m.Mo_ve_2 since before #1986: the second "Mo!ve" must not take it.
BOOST_AUTO_TEST_CASE(ARepeatedName_TakesNoFileFromAnotherClip)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Mo!ve") + "," + animation("Mo!ve") + "," + animation("Mo?ve", 2)), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "Mo!ve" }, { "timeline", "memory://clips/m.Mo_ve.anim.desc" } },
		json::object{ { "name", "Mo!ve_2" }, { "timeline", "memory://clips/m.Mo_ve_2_2.anim.desc" } },
		json::object{ { "name", "Mo?ve" }, { "timeline", "memory://clips/m.Mo_ve_2.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
}

BOOST_AUTO_TEST_CASE(ClipsWithoutAName_AreClipsOfTheirOwn)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("") + "," + animation("", 2)), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "" }, { "timeline", "memory://clips/m.clip.anim.desc" } },
		json::object{ { "name", "clip_2" }, { "timeline", "memory://clips/m.clip_2.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
}

BOOST_AUTO_TEST_CASE(NamesThatDifferInCaseOnly_AreKept_WithAFileEach)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Move") + "," + animation("move") + "," + animation("move", 2)), sink);
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::array expected{
		json::object{ { "name", "Move" }, { "timeline", "memory://clips/m.Move.anim.desc" } },
		json::object{ { "name", "move" }, { "timeline", "memory://clips/m.move_2.anim.desc" } },
		json::object{ { "name", "move_2" }, { "timeline", "memory://clips/m.move_2_2.anim.desc" } },
	};
	BOOST_TEST((collection_clips(out.prefab) == expected), json::serialize(collection_clips(out.prefab)));
}

BOOST_AUTO_TEST_CASE(AModelWithRepeatedNamesImportedAgain_WritesTheSameFiles)
{
	const std::string model = with_animations(animation("Move") + "," + animation("Move", 2) + "," + animation(std::string(300, 'L')) + ","
		+ animation(std::string(300, 'L'), 2));
	keeping_sink sink;
	const mdl::import_result first = import(model, sink);
	BOOST_REQUIRE_MESSAGE(first.error.empty(), first.error);
	BOOST_TEST(timelines(sink).size() == 4u);
	const std::map<std::string, std::string> before = sink.files;
	const mdl::import_result again = import(model, sink);
	BOOST_REQUIRE_MESSAGE(again.error.empty(), again.error);
	BOOST_TEST((sink.files == before));
	BOOST_TEST((collection_clips(again.prefab) == collection_clips(first.prefab)));
}

// A level names a clip by the file: a clip that stays in the model keeps its file through an import with other clips.
BOOST_AUTO_TEST_CASE(ImportedAgainWithOtherClips_AClipThatStaysKeepsItsFile)
{
	keeping_sink sink;
	BOOST_REQUIRE(import(with_animations(animation("Idle") + "," + animation("Walk")), sink).error.empty());
	const mdl::import_result again = import(with_animations(animation("Attack") + "," + animation("Walk", 2)), sink);
	BOOST_REQUIRE_MESSAGE(again.error.empty(), again.error);
	const json::array expected{
		json::object{ { "name", "Attack" }, { "timeline", "memory://clips/m.Attack.anim.desc" } },
		json::object{ { "name", "Walk" }, { "timeline", "memory://clips/m.Walk.anim.desc" } },
	};
	BOOST_TEST((collection_clips(again.prefab) == expected), json::serialize(collection_clips(again.prefab)));

	keeping_sink fresh;
	BOOST_REQUIRE(import(with_animations(animation("Attack") + "," + animation("Walk", 2)), fresh).error.empty());
	BOOST_TEST(sink.files.at("memory://clips/m.Walk.anim.desc") == fresh.files.at("memory://clips/m.Walk.anim.desc"));
}

// Here the prefab's own name leaves no room for a clip's file.
BOOST_AUTO_TEST_CASE(AClipWithoutAFile_IsKeptInTheCollection_AndNamedInProblems)
{
	keeping_sink sink;
	const mdl::import_result out = import(with_animations(animation("Move")), sink, std::string(250, 'm'));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	BOOST_TEST(timelines(sink).empty());
	const json::array& clips = collection_clips(out.prefab);
	BOOST_REQUIRE_EQUAL(clips.size(), 1u);
	const json::object& entry = clips[0].as_object();
	BOOST_TEST(entry.at("name").as_string() == "Move");
	BOOST_TEST(!entry.contains("timeline"));
	BOOST_TEST(entry.at("inline").as_object().at("channels").as_object().contains("Parent"));

	edt::import_intermediate imported;
	imported.prefab_json = out.prefab;
	const std::vector<edt::problem> rows = edt::import_problems(imported, "m.gltf");
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].message.find("animation clip 'Move'") != std::string::npos, rows[0].message);
}

BOOST_AUTO_TEST_SUITE_END()

#endif
