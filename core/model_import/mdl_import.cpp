#include <snk/model_import/mdl_import.h>
#include <snk/model_import/mdl_import_references.h>
#include "mdl_assimp_io.h"

#include <assimp/Importer.hpp>
#include <assimp/config.h>
#include <assimp/GltfMaterial.h>
#include <assimp/ProgressHandler.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/model_codec/rnd_geometry_encode.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/res_json_body.h>
#include <snk/resource/res_image_format.h>
#include <snk/resource/res_image_header.h>
#include <snk/resource/res_model_reference.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/model_codec/res_tag_json.h>
#include <snk/model_codec/scn_glm_json_convert.h>
#include <snk/scene/scn_clip_timeline.h>
#include <snk/scene/scn_import_vertex_layout.h>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <boost/json.hpp>

#include <snk/common/ds/ds_aabb3.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace json = boost::json;

glm::vec3 mdl::node_rotation_degrees(const glm::mat4& rotation)
{
	// prefab_node rebuilds rotation as yawPitchRoll(y, x, z) (Y*X*Z order), so decompose in the same order.
	float yaw = 0.f, pitch = 0.f, roll = 0.f;
	glm::extractEulerAngleYXZ(rotation, yaw, pitch, roll);
	glm::vec3 degrees = glm::degrees(glm::vec3{ pitch, yaw, roll });
	for (int axis = 0; axis < 3; ++axis) {
		// A few float steps around the half turn.
		if (degrees[axis] <= -180.f + 1e-4f) degrees[axis] = 180.f;
	}
	return degrees;
}

namespace {

constexpr std::string_view k_log = "import";

using mdl::detail::logged;

void checkpoint(const mdl::import_options& options)
{
	if (options.task) options.task->throw_if_stopped();
}

// Assimp polls it while it reads a file; false aborts the parse (the importer then returns no scene).
class stop_progress_handler final : public Assimp::ProgressHandler
{
public:
	stop_progress_handler(ds::task_context* task, std::chrono::steady_clock::time_point deadline) : m_task(task), m_deadline(deadline) {}
	bool Update(float) override
	{
		if (m_task && m_task->stop.stop_requested()) return false;
		return !mdl::past_deadline(m_deadline);
	}

private:
	ds::task_context* m_task;
	std::chrono::steady_clock::time_point m_deadline;
};

// Triangulate always: the geometry holds triangles, lines and points only. GenNormals only fills normals a mesh lacks:
// flat drops the model's own first.
unsigned int post_process_flags(const mdl::mesh_processing& processing)
{
	unsigned int flags = aiProcess_Triangulate;
	flags |= processing.normals == mdl::normals_mode::flat ? aiProcess_DropNormals | aiProcess_GenNormals
		: aiProcess_GenSmoothNormals;
	if (processing.tangents) flags |= aiProcess_CalcTangentSpace;
	return flags;
}

// The importer reading `model_name` through `files`; null scene: see importer.GetErrorString().
const aiScene* read_scene(Assimp::Importer& importer, std::string_view model_name, mdl::file_source& files,
	const mdl::import_options& options, unsigned int flags)
{
	if (options.task || options.deadline != std::chrono::steady_clock::time_point{}) {
		importer.SetProgressHandler(new stop_progress_handler(options.task, options.deadline));
	}
	importer.SetIOHandler(new mdl::detail::source_io(files, options.display_name));
	// FBX names its embedded textures by the file name they had, so two of the same name ("a/tex.png", "b/tex.png") would
	// be one texture to GetEmbeddedTexture; the legacy names are "*<index>" (#1206).
	importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_EMBEDDED_TEXTURES_LEGACY_NAMING, true);
	return importer.ReadFile(std::string{ model_name }, flags);
}

glm::quat convert_to_glm(const aiQuaternion& v)
{
	return glm::quat(v.w, v.x, v.y, v.z);
}

glm::vec3 convert_to_glm(const aiVector3D& v)
{
	return glm::vec3(v.x, v.y, v.z);
}

glm::mat4 convert_to_glm(const aiMatrix4x4& m)
{
	glm::mat4 local(1);
	local[0] = glm::vec4(m.a1, m.b1, m.c1, m.d1);
	local[1] = glm::vec4(m.a2, m.b2, m.c2, m.d2);
	local[2] = glm::vec4(m.a3, m.b3, m.c3, m.d3);
	local[3] = glm::vec4(m.a4, m.b4, m.c4, m.d4);
	return local;
}

struct trs_result { glm::vec3 position; glm::vec3 rotation_deg; glm::vec3 scale; };

trs_result decompose_aimatrix(const aiMatrix4x4& m)
{
	aiVector3D pos, scale;
	aiQuaternion rot;
	m.Decompose(scale, rot, pos);
	const glm::quat q = convert_to_glm(rot);
	return { convert_to_glm(pos), mdl::node_rotation_degrees(glm::mat4_cast(q)), convert_to_glm(scale) };
}

// The rest pose of an animated root of a model whose scale is the same on every axis. Keys relative to it are exact
// and interpolate as the model's own do, so the prefab's root keeps the pose and the node that moves rests in place.
struct root_rest
{
	glm::vec3 position;
	glm::quat rotation;
	float scale;

	glm::vec3 relative_position(const glm::vec3& value) const { return glm::conjugate(rotation) * (value - position) / scale; }
	glm::quat relative_rotation(const glm::quat& value) const { return glm::conjugate(rotation) * value; }
	glm::vec3 relative_scale(const glm::vec3& value) const { return value / scale; }
};

std::optional<root_rest> rest_of_uniform_scale(const aiMatrix4x4& m)
{
	aiVector3D pos, scale;
	aiQuaternion rot;
	m.Decompose(scale, rot, pos);
	const float tolerance = 1e-4f * std::abs(scale.x);
	if (!(std::abs(scale.x) > 1e-6f) || std::abs(scale.y - scale.x) > tolerance || std::abs(scale.z - scale.x) > tolerance) return std::nullopt;
	return root_rest{ convert_to_glm(pos), convert_to_glm(rot), scale.x };
}

// Keys half a turn apart have a dot product of zero, whose sign picks the way round; moving the keys to the rest pose
// rounds it anew. A key in the middle, taken from the model's own keys, keeps the way the model turns.
void split_half_turns(std::vector<std::pair<double, glm::quat>>& keys)
{
	for (std::size_t i = 1; i < keys.size(); ++i) {
		if (std::abs(glm::dot(keys[i - 1].second, keys[i].second)) >= 1e-4f) continue;
		const std::pair<double, glm::quat> middle{ 0.5 * (keys[i - 1].first + keys[i].first), glm::slerp(keys[i - 1].second, keys[i].second, 0.5f) };
		keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(i), middle);
		++i;
	}
}

// What the one geometry of `scene` keeps (#1092): triangles when any mesh has them, else lines, else points. Faces of
// another kind are dropped; aiProcess_Triangulate leaves lines and points as they are.
rnd::geometry_topology kept_topology_of(const aiScene* scene)
{
	bool lines = false;
	bool points = false;
	for (unsigned int i = 0; i < scene->mNumMeshes; ++i) {
		const unsigned int types = scene->mMeshes[i]->mPrimitiveTypes;
		if ((types & (aiPrimitiveType_TRIANGLE | aiPrimitiveType_POLYGON)) != 0) return rnd::geometry_topology::triangles;
		lines = lines || (types & aiPrimitiveType_LINE) != 0;
		points = points || (types & aiPrimitiveType_POINT) != 0;
	}
	if (lines) return rnd::geometry_topology::lines;
	if (points) return rnd::geometry_topology::points;
	return rnd::geometry_topology::triangles;
}

unsigned int kept_face_size(rnd::geometry_topology topology)
{
	switch (topology) {
	case rnd::geometry_topology::lines: return 2;
	case rnd::geometry_topology::points: return 1;
	default: return 3;
	}
}

bool keeps_a_face(const aiMesh& mesh, unsigned int face_size)
{
	return std::any_of(mesh.mFaces, mesh.mFaces + mesh.mNumFaces, [face_size](const aiFace& face) { return face.mNumIndices == face_size; });
}

// The vertex attributes of the geometry (#1100): the union over the meshes that keep a face of `face_size`; a mesh
// whose faces are all dropped writes no vertex and adds nothing.
scn::import_layout::vertex_attributes kept_attributes_of(const aiScene* scene, unsigned int face_size)
{
	scn::import_layout::vertex_attributes out;
	for (unsigned int m = 0; m < scene->mNumMeshes; ++m) {
		const aiMesh* mesh = scene->mMeshes[m];
		if (keeps_a_face(*mesh, face_size)) {
			out |= scn::import_layout::vertex_attributes{ mesh->HasNormals(), mesh->HasTextureCoords(0), mesh->HasTangentsAndBitangents(), false };
		}
	}
	return out;
}

// The texture types a phong and a metal/rough material read, and those the import lists in the log.
constexpr aiTextureType k_phong_types[] = { aiTextureType_DIFFUSE, aiTextureType_BASE_COLOR, aiTextureType_SPECULAR, aiTextureType_NORMALS };
constexpr aiTextureType k_metal_rough_types[] = { aiTextureType_BASE_COLOR, aiTextureType_NORMALS, aiTextureType_METALNESS,
	aiTextureType_EMISSIVE, aiTextureType_LIGHTMAP };

struct texture_kind { aiTextureType type; std::string_view name; };
constexpr texture_kind k_logged_types[] = { { aiTextureType_DIFFUSE, "diffuse" }, { aiTextureType_SPECULAR, "specular" },
	{ aiTextureType_HEIGHT, "height" }, { aiTextureType_NORMALS, "normals" }, { aiTextureType_BASE_COLOR, "base color" },
	{ aiTextureType_METALNESS, "metal and roughness" }, { aiTextureType_EMISSIVE, "emissive" }, { aiTextureType_LIGHTMAP, "occlusion" } };

// Only the glTF 2 importer sets an alpha mode. A specular/glossiness material holds the default metal of 1, which is not
// its own, and an unlit one is lit by nothing.
bool is_metal_rough(const aiMaterial& material)
{
	aiString alpha_mode;
	float glossiness = 0.f;
	int shading = aiShadingMode_PBR_BRDF;
	material.Get(AI_MATKEY_SHADING_MODEL, shading);
	return material.Get(AI_MATKEY_GLTF_ALPHAMODE, alpha_mode) == AI_SUCCESS
		&& material.Get(AI_MATKEY_GLOSSINESS_FACTOR, glossiness) != AI_SUCCESS && shading != aiShadingMode_Unlit;
}

// The factors of glTF are linear, the colour parameters of a material are as the screen shows them.
float displayed(float linear)
{
	const double value = (std::max)(static_cast<double>(linear), 0.0);
	return static_cast<float>(value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055);
}

json::value displayed_color(const aiColor4D& linear, float alpha)
{
	return json::value_from(glm::vec4(displayed(linear.r), displayed(linear.g), displayed(linear.b), alpha));
}

// Standard padded base64 (RFC 4648), what texture_2d_desc's inline pixels hold; the decoder links no cmd::base64.
std::string base64_of(std::span<const std::byte> bytes)
{
	constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((bytes.size() + 2) / 3 * 4);
	std::size_t i = 0;
	for (; i + 3 <= bytes.size(); i += 3) {
		const std::uint32_t v = (std::to_integer<std::uint32_t>(bytes[i]) << 16) | (std::to_integer<std::uint32_t>(bytes[i + 1]) << 8)
			| std::to_integer<std::uint32_t>(bytes[i + 2]);
		out += alphabet[(v >> 18) & 63];
		out += alphabet[(v >> 12) & 63];
		out += alphabet[(v >> 6) & 63];
		out += alphabet[v & 63];
	}
	if (const std::size_t rest = bytes.size() - i; rest > 0) {
		std::uint32_t v = std::to_integer<std::uint32_t>(bytes[i]) << 16;
		if (rest == 2) v |= std::to_integer<std::uint32_t>(bytes[i + 1]) << 8;
		out += alphabet[(v >> 18) & 63];
		out += alphabet[(v >> 12) & 63];
		out += rest == 2 ? alphabet[(v >> 6) & 63] : '=';
		out += '=';
	}
	return out;
}

// What the import names its embedded textures after: the geometry's "<stem>.geom.desc", whatever the model calls them.
std::string texture_stem_of(const res::tag& geometry_tag)
{
	constexpr std::string_view suffix = ".geom.desc";
	const std::string_view name = geometry_tag.name();
	if (name.size() > suffix.size() && name.ends_with(suffix)) return std::string(name.substr(0, name.size() - suffix.size()));
	return "model";
}

std::vector<std::byte> json_bytes(const json::object& object)
{
	const std::string text = json::serialize(object);
	std::vector<std::byte> bytes(text.size());
	std::memcpy(bytes.data(), text.data(), text.size());
	return bytes;
}

// The geometry of the whole model, as the loader's geometry_desc holds it; encoded through rnd::geometry_view (#1077).
struct geometry_data
{
	rnd::driver::BufferLayout layout;
	std::vector<unsigned int> indices;
	std::vector<std::byte> vertices;
	std::vector<std::pair<ds::bbox, std::uint32_t>> bounds;

	rnd::geometry_view view() const { return rnd::geometry_view{ layout, vertices, indices, bounds }; }
};

// One import: the scene, where it writes, what it refers to.
class scene_import
{
public:
	scene_import(const aiScene* scene, mdl::import_sink& sink, mdl::file_source& files, const mdl::import_options& options,
		mdl::material_model materials, mdl::import_result& out)
		: m_scene(scene), m_sink(sink), m_files(files), m_options(options), m_materials(materials), m_out(out), m_texture_stem(texture_stem_of(options.geometry_tag))
	{
	}

	void run()
	{
		const rnd::geometry_topology topology = kept_topology_of(m_scene);
		m_topology = topology;
		m_face_size = kept_face_size(topology);
		if (m_scene->HasMeshes()) {
			m_geometry.layout = scn::import_layout::layout_of(kept_attributes_of(m_scene, m_face_size));
		}

		// Bones: name -> global index, and the bind matrix of the first mesh that names it.
		int bone_idx = 0;
		for (unsigned int mi = 0; mi < m_scene->mNumMeshes; ++mi) {
			for (unsigned int bi = 0; bi < m_scene->mMeshes[mi]->mNumBones; ++bi) {
				const aiBone* bone = m_scene->mMeshes[mi]->mBones[bi];
				std::string bname = bone->mName.C_Str();
				if (!m_bone_index.count(bname)) {
					m_bone_index[bname] = bone_idx++;
					m_bind.emplace(std::move(bname), convert_to_glm(bone->mOffsetMatrix));
				}
			}
		}
		m_palette_size = bone_idx;
		for (unsigned int mi = 0; mi < m_scene->mNumMeshes; ++mi) {
			if (m_scene->mMeshes[mi]->mNumBones > 0) bind_mesh(m_scene->mMeshes[mi]);
		}

		// One clip per animation, in the model's order: { node_name -> animation_node JSON }, all channels of the animation.
		struct clip_data {
			std::string name;
			double duration = 0.0;
			double ticks_per_second = 25.0;
			json::object channels;
		};
		std::vector<clip_data> clips;
		clips.reserve(m_scene->mNumAnimations);
		if (root_has_channel()) {
			m_root_rest = rest_of_uniform_scale(m_scene->mRootNode->mTransformation);
			if (!m_root_rest) {
				egLOG_WARN("mdl/import", "the animated root '{}' has a scale that is zero or differs by axis: the node below the prefab's root keeps "
					"its rest pose, so an instance that was already moved applies that pose twice", m_scene->mRootNode->mName.C_Str());
			}
		}
		for (unsigned int ai = 0; ai < m_scene->mNumAnimations; ++ai) {
			auto* anim = m_scene->mAnimations[ai];
			clip_data& clip = clips.emplace_back();
			clip.name = anim->mName.C_Str();
			clip.duration = anim->mDuration;
			clip.ticks_per_second = anim->mTicksPerSecond;

			for (unsigned int ci = 0; ci < anim->mNumChannels; ++ci) {
				auto* chan = anim->mChannels[ci];
				json::array pos_keys, rot_keys, scale_keys;
				const root_rest* rest = m_root_rest && chan->mNodeName == m_scene->mRootNode->mName ? &*m_root_rest : nullptr;
				for (unsigned int k = 0; k < chan->mNumPositionKeys; ++k) {
					const auto position = convert_to_glm(chan->mPositionKeys[k].mValue);
					pos_keys.push_back(json::object{
						{"value", json::value_from(rest ? rest->relative_position(position) : position)},
						{"time", chan->mPositionKeys[k].mTime}
					});
				}
				std::vector<std::pair<double, glm::quat>> rotations;
				rotations.reserve(chan->mNumRotationKeys);
				for (unsigned int k = 0; k < chan->mNumRotationKeys; ++k) {
					rotations.emplace_back(chan->mRotationKeys[k].mTime, convert_to_glm(chan->mRotationKeys[k].mValue));
				}
				if (rest) split_half_turns(rotations);
				for (const auto& [time, rotation] : rotations) {
					rot_keys.push_back(json::object{
						{"value", json::value_from(rest ? rest->relative_rotation(rotation) : rotation)},
						{"time", time}
					});
				}
				for (unsigned int k = 0; k < chan->mNumScalingKeys; ++k) {
					const auto scaling = convert_to_glm(chan->mScalingKeys[k].mValue);
					scale_keys.push_back(json::object{
						{"value", json::value_from(rest ? rest->relative_scale(scaling) : scaling)},
						{"time", chan->mScalingKeys[k].mTime}
					});
				}
				json::object anim_node;
				anim_node["position"] = pos_keys;
				anim_node["rotation"] = rot_keys;
				anim_node["scale"] = scale_keys;
				clip.channels[chan->mNodeName.C_Str()] = anim_node;
			}
		}
		for (const clip_data& clip : clips) {
			for (auto const& [node_name, _] : clip.channels) {
				m_animated.insert(std::string(node_name));
			}
		}
		checkpoint(m_options);

		json::object prefab_root = build_node(m_scene->mRootNode, m_scene->mRootNode->mName.C_Str());
		if (root_is_animated()) prefab_root = under_a_still_root(std::move(prefab_root));
		checkpoint(m_options);

		if (!clips.empty()) {
			const auto clip_json = [](const std::string& anim_name, const clip_data& clip) {
				json::object clip_obj;
				clip_obj["__type"] = "animation_clip_desc";
				clip_obj["name"] = anim_name;
				clip_obj["duration"] = clip.duration;
				clip_obj["ticks_per_second"] = clip.ticks_per_second;
				clip_obj["channels"] = clip.channels;
				return clip_obj;
			};
			std::vector<std::string> model_names;
			model_names.reserve(clips.size());
			for (const clip_data& clip : clips) model_names.push_back(clip.name);
			const std::vector<std::string> names = clip_names(model_names);

			// The files of the repeated names come last: every other clip keeps the file it has without them, which levels name.
			json::array clips_arr;
			clips_arr.resize(clips.size());
			for (const bool repeated : { false, true }) {
				for (std::size_t i = 0; i < clips.size(); ++i) {
					if ((names[i] != model_names[i]) != repeated) continue;
					if (repeated) renamed_clip(model_names[i], names[i]);
					clips_arr[i] = collection_entry(names[i], clip_json(names[i], clips[i]));
				}
			}
			json::object collection_comp;
			collection_comp["__type"] = "animation_collection_desc";
			collection_comp["clips"] = std::move(clips_arr);
			add_root_component(prefab_root, "animation_collection_desc", std::move(collection_comp));
		}

		// Registered during assembly.
		if (!m_out.skin_weights.empty()) {
			json::object sw_comp;
			sw_comp["__type"] = "skin_weights_desc";
			sw_comp["tag"] = json::value_from(m_options.prefab_tag);
			json::array sw_arr;
			sw_arr.reserve(m_out.skin_weights.size());
			for (auto const& column : m_out.skin_weights) {
				json::array vtx_arr;
				vtx_arr.reserve(column.size());
				for (uint32_t v : column) {
					vtx_arr.push_back(static_cast<uint64_t>(v));
				}
				sw_arr.push_back(std::move(vtx_arr));
			}
			sw_comp["weights"] = std::move(sw_arr);
			add_root_component(prefab_root, "skin_weights_desc", std::move(sw_comp));
		}

		// Last safe point: from here the geometry is stored.
		checkpoint(m_options);
		if (!store_geometry()) return;
		// After the geometry: an import the geometry fails leaves no .anim.desc of it behind.
		for (const auto& [tag, file] : m_clip_files) {
			m_sink.store(tag, file);
			refer(tag);
		}

		m_out.prefab["__type"] = "prefab_desc";
		for (auto& kv : prefab_root) {
			m_out.prefab[kv.key()] = kv.value();
		}
	}

private:
	static void add_root_component(json::object& root, std::string_view key, json::object component)
	{
		if (json::value* components = root.if_contains("components"); components && components->is_object()) {
			components->as_object()[key] = std::move(component);
		} else {
			json::object created;
			created[key] = std::move(component);
			root["components"] = std::move(created);
		}
	}

	void refer(const res::tag& tag)
	{
		if (m_referred.insert(tag).second) m_out.tags.push_back(tag);
	}

	void store_desc(const res::tag& tag, const json::object& desc)
	{
		m_sink.store(tag, desc::pretty_json_bytes(desc));
	}

	// The names the clips get (#1986): the first of a name keeps it, the next get _2, _3... in the model's order, never a name
	// the model has itself. One without a name is numbered as its file is called, "clip".
	static std::vector<std::string> clip_names(const std::vector<std::string>& model_names)
	{
		std::unordered_set<std::string> taken(model_names.begin(), model_names.end());
		std::unordered_map<std::string, std::size_t> next_number;
		std::vector<std::string> out;
		out.reserve(model_names.size());
		for (const std::string& name : model_names) {
			const auto [number, first] = next_number.try_emplace(name, 2);
			if (first) {
				out.push_back(name);
				continue;
			}
			std::string given;
			do {
				given = std::format("{}_{}", name.empty() ? "clip" : name, number->second++);
			} while (!taken.insert(given).second);
			out.push_back(std::move(given));
		}
		return out;
	}

	void renamed_clip(std::string_view from, std::string_view to)
	{
		if (m_out.renamed_clips.size() >= mdl::k_max_renamed_clips) {
			if (m_out.renamed_clips_not_listed++ == 0) {
				egLOG_WARN(k_log, "model '{}': more than {} clips were renamed: the rest is not listed",
					logged(m_options.display_name), mdl::k_max_renamed_clips);
			}
			return;
		}
		egLOG_WARN(k_log, "model '{}': another clip is named '{}' already: this one is '{}'", logged(m_options.display_name),
			logged(from), logged(to));
		m_out.renamed_clips.push_back({ cut_on_code_point(from, mdl::k_max_renamed_clip_name_bytes),
			cut_on_code_point(to, mdl::k_max_renamed_clip_name_bytes) });
	}

	// <prefab folder><prefab stem>.<clip>.anim.desc beside the prefab; "" without a prefab tag to put it beside. The clip's
	// name keeps [A-Za-z0-9_-] (anything else is '_') and is cut so the file name stays within res::max_sanitized_part_length;
	// a name already taken, in any case (Windows and macOS file systems), gets _2, _3...
	std::string clip_timeline_path(std::string_view clip_name)
	{
		constexpr std::string_view suffix = ".anim.desc";
		const std::string prefab{ m_options.prefab_tag.view() };
		const std::size_t slash = prefab.rfind('/');
		if (prefab.empty() || slash == std::string::npos) return {};
		const std::string stem = scn::clip_timeline_stem(std::string_view{ prefab }.substr(slash + 1), clip_name);
		if (stem.empty()) return {};
		const std::string folder = prefab.substr(0, slash + 1);
		const auto lower = [](std::string text) {
			std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		};
		std::string name = std::format("{}{}", stem, suffix);
		for (int n = 2; m_clip_names.contains(lower(name)) && n < 10000; ++n) name = std::format("{}_{}{}", stem, n, suffix);
		if (!m_clip_names.insert(lower(name)).second) return {};
		return folder + name;
	}

	// EPIC-83 US-83-C (#1474): each clip is a .anim.desc beside the prefab, tracks on the bones by node id, and the
	// collection (version 2) refers to it. Written on every import, as the geometry is: it follows the model, and an older
	// file of the same name is stale. A clip that is no timeline (past a limit of one file) is logged and kept in the
	// collection under "inline", which nothing plays.
	json::object collection_entry(const std::string& clip_name, json::object clip)
	{
		const std::string path = clip_file(clip_name, clip);
		json::object entry{ { "name", clip_name } };
		if (path.empty()) {
			entry["inline"] = std::move(clip);
		} else {
			entry["timeline"] = path;
		}
		return entry;
	}

	// The path of the clip's .anim.desc, its bytes put in m_clip_files; "" with a warning when it makes none.
	std::string clip_file(const std::string& clip_name, const json::object& clip)
	{
		std::string error;
		std::vector<std::string> skipped;
		// res::json_byte_limit's limit for a .anim.desc; the decoder process links no resource system to ask it.
		std::vector<std::byte> file = scn::timeline_file_of_clip(clip, [this](std::string_view node) -> std::optional<std::vector<std::string>> {
			const auto found = m_node_targets.find(std::string(node));
			if (found == m_node_targets.end()) return std::nullopt;
			return found->second;
		}, res::max_json_bytes, error, skipped);
		if (!error.empty()) {
			egLOG_WARN(k_log, "model '{}': {}: no .anim.desc for it", logged(m_options.display_name), logged(error));
			return {};
		}
		if (!skipped.empty()) {
			constexpr std::size_t k_listed = 5;
			std::string listed;
			for (std::size_t i = 0; i < std::min(skipped.size(), k_listed); ++i) {
				listed += std::format("{}'{}'", i == 0 ? "" : ", ", logged(skipped[i]));
			}
			egLOG_WARN(k_log, "model '{}': clip '{}' animates {} node(s) the model does not have ({}{}): left out of its .anim.desc",
				logged(m_options.display_name), logged(clip_name), skipped.size(), listed, skipped.size() > k_listed ? ", ..." : "");
		}
		const std::string path = clip_timeline_path(clip_name);
		if (path.empty()) {
			egLOG_WARN(k_log, "model '{}': clip '{}': no file name of it fits beside the prefab: no .anim.desc for it",
				logged(m_options.display_name), logged(clip_name));
			return {};
		}
		m_clip_files.emplace_back(res::tag{ path }, std::move(file));
		return path;
	}

	// Once per name: a glTF material names one texture as diffuse and as base color. An embedded texture's name ("*3") says
	// nothing without its reason, so the reason is listed with it.
	void missing_texture(std::string_view name, std::string_view why, bool with_reason = false)
	{
		std::string listed = cut_on_code_point(with_reason ? std::format("{}: {}", name, why) : std::string(name),
			mdl::k_max_missing_texture_name_bytes);
		if (!m_missing_seen.insert(listed).second) return;
		if (m_out.missing_textures.size() >= mdl::k_max_missing_textures) {
			if (m_out.missing_textures_not_listed++ == 0) {
				egLOG_WARN(k_log, "model '{}': more than {} textures were not loaded: the rest is not listed",
					logged(m_options.display_name), mdl::k_max_missing_textures);
			}
			return;
		}
		egLOG_WARN(k_log, "model '{}': texture '{}' {}{}: no sampler for it", logged(m_options.display_name),
			logged(cut_on_code_point(name, mdl::k_max_missing_texture_name_bytes)), with_reason ? "was skipped: " : "", why);
		m_out.missing_textures.push_back(std::move(listed));
	}

	static std::string cut_on_code_point(std::string_view text, std::size_t max_bytes)
	{
		if (text.size() <= max_bytes) return std::string(text);
		std::size_t cut = max_bytes;
		while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
		return std::string(text.substr(0, cut));
	}

	// The embedded texture `index` (its place in aiScene::mTextures), once per import whichever materials name it; null when
	// it was skipped. `name` is how the material names it, for the list of textures not loaded.
	json::value embedded_texture(const aiTexture& texture, unsigned int index, std::string_view name)
	{
		if (const auto done = m_embedded.find(index); done != m_embedded.end()) return done->second;
		json::value desc_tag = store_embedded(texture, index, name);
		m_embedded.emplace(index, desc_tag);
		return desc_tag;
	}

	json::value store_embedded(const aiTexture& texture, unsigned int index, std::string_view name)
	{
		const auto skip = [this, name](std::string_view why) {
			missing_texture(name, why, true);
			return json::value{};
		};
		if (index >= mdl::k_max_embedded_textures) {
			return skip(std::format("embedded texture {} is past the first {} an import stores", index, mdl::k_max_embedded_textures));
		}
		if (texture.pcData == nullptr || texture.mWidth == 0) return skip("an embedded texture without data");
		const std::string base = std::format("{}{}.texture_{}", m_options.embedded_folder, m_texture_stem, index);
		const res::tag desc_tag{ res::tag::memory, base + ".txm.desc" };
		json::object desc;
		desc["__type"] = "texture_2d_desc";
		desc["__parent"] = mdl::reference::base_texture;
		desc["name"] = std::format("texture_{}", index);

		std::vector<std::byte> bytes;
		std::string extension;
		if (texture.mHeight != 0) {
			const std::uint64_t width = texture.mWidth;
			const std::uint64_t height = texture.mHeight;
			constexpr std::uint64_t max_side = res::image_format::max_picture_side;
			if (width > max_side || height > max_side) return skip(std::format("{}x{}: a side is past {}", width, height, max_side));
			// Both sides at most 16384: the product fits, and so does every index below.
			const std::uint64_t pixel_bytes = width * height * 4;
			if (pixel_bytes > res::image_format::max_picture_decoded_bytes) {
				return skip(std::format("{}x{}: past {} bytes of pixels", width, height, res::image_format::max_picture_decoded_bytes));
			}
			if (!take_embedded_bytes(pixel_bytes)) return skip(total_bytes_reason());
			// The texels go as bytes b, g, r, a: the fields of aiTexel, whatever achFormatHint says.
			static_assert(sizeof(aiTexel) == 4 && offsetof(aiTexel, b) == 0 && offsetof(aiTexel, g) == 1 && offsetof(aiTexel, r) == 2
				&& offsetof(aiTexel, a) == 3);
			mdl::stored_texels stored = mdl::store_texels(std::span(reinterpret_cast<const std::byte*>(texture.pcData),
				static_cast<std::size_t>(pixel_bytes)), static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
			if (stored.raw.empty() && stored.pixels.empty()) return skip("texels the import cannot read");
			if (stored.raw.empty()) {
				desc["pixels"] = std::move(stored.pixels);
				store_embedded_desc(desc_tag, desc);
				return json::value_from(desc_tag);
			}
			bytes = std::move(stored.raw);
			extension = res::image_format::raw_extension;
		} else {
			const std::span<const std::byte> file(reinterpret_cast<const std::byte*>(texture.pcData), texture.mWidth);
			const std::optional<res::image_header::picture_size> size = res::image_header::read_picture_size(file);
			if (!size) return skip("an embedded picture that is no PNG, JPEG, BMP or TGA");
			const std::uint64_t max_side = res::image_format::max_picture_side;
			if (size->width > max_side || size->height > max_side
				|| std::uint64_t{ size->width } * size->height * 4 > res::image_format::max_picture_decoded_bytes) {
				return skip(std::format("an embedded picture of {}x{}: past {} a side or {} bytes of pixels", size->width, size->height,
					max_side, res::image_format::max_picture_decoded_bytes));
			}
			if (!take_embedded_bytes(file.size())) return skip(total_bytes_reason());
			bytes.assign(file.begin(), file.end());
			// Whatever the picture is, the pct adapter decodes it by its content; no other extension is ever written.
			extension = res::image_format::picture_extensions[0];
		}

		// Stored even when the tag is there: the names are the same for every model of this stem, and an earlier import's
		// bytes must never stand for this one's.
		const res::tag data_tag{ res::tag::memory, std::format("{}.{}", base, extension) };
		m_sink.store(data_tag, bytes);
		refer(data_tag);
		desc["data"] = json::value_from(data_tag);
		store_embedded_desc(desc_tag, desc);
		return json::value_from(desc_tag);
	}

	bool take_embedded_bytes(std::uint64_t bytes)
	{
		if (bytes > mdl::k_max_embedded_total_bytes - m_embedded_bytes) return false;
		m_embedded_bytes += bytes;
		return true;
	}

	static std::string total_bytes_reason()
	{
		return std::format("it would pass the {} bytes of embedded textures an import stores", mdl::k_max_embedded_total_bytes);
	}

	void store_embedded_desc(const res::tag& desc_tag, const json::object& desc)
	{
		store_desc(desc_tag, desc);
		refer(desc_tag);
	}

	// A texture desc naming the file beside the model (the engine's adapter).
	json::value referenced_texture(std::string_view name)
	{
		const res::tag desc_tag{ res::tag::memory, std::format("{}{}.txm.desc", m_options.texture_folder, res::sanitize_relative_path(name)) };
		if (!m_sink.exists(desc_tag)) {
			const std::string data_name = name.find("://") == std::string_view::npos ? std::string(name) : res::sanitize_relative_path(name);
			const std::optional<res::tag> data_tag = res::model_reference_tag(m_options.model_tag, data_name);
			if (!data_tag) {
				missing_texture(name, "is absolute, in another protocol or above its root");
				return {};
			}
			json::object desc;
			desc["__type"] = "texture_2d_desc";
			desc["__parent"] = mdl::reference::base_texture;
			desc["name"] = name;
			desc["data"] = json::value_from(*data_tag);
			store_desc(desc_tag, desc);
		}
		refer(desc_tag);
		return json::value_from(desc_tag);
	}

	// The texture's bytes copied into memory:// with a desc of their own (the editor's import).
	json::value copied_texture(std::string_view name)
	{
		const std::string key = res::sanitize_relative_path(m_files.texture_key(name));
		const res::tag data_tag{ res::tag::memory, m_options.texture_folder + key };
		if (!m_sink.exists(data_tag)) {
			mdl::texture_bytes read = m_files.read_texture(name);
			if (!read.bytes) {
				missing_texture(name, read.reason.empty() ? std::string_view{ "is missing, not a regular file or too big" } : std::string_view{ read.reason });
				return {};
			}
			m_sink.store(data_tag, *read.bytes);
		}
		refer(data_tag);

		const res::tag desc_tag{ res::tag::memory, std::format("{}{}.txm.desc", m_options.texture_folder, key) };
		if (!m_sink.exists(desc_tag)) {
			json::object desc;
			desc["__type"] = "texture_2d_desc";
			desc["__parent"] = mdl::reference::base_texture;
			desc["name"] = name;
			desc["data"] = json::value_from(data_tag);
			store_desc(desc_tag, desc);
		}
		refer(desc_tag);
		return json::value_from(desc_tag);
	}

	// The desc of the first texture of `type` (null: none, or not loaded).
	json::value material_texture(aiMaterial* material, aiTextureType type)
	{
		if (material->GetTextureCount(type) == 0) return {};
		aiString str;
		material->GetTexture(type, 0, &str);
		const std::string_view name = str.C_Str();
		if (const auto [embedded, index] = m_scene->GetEmbeddedTextureAndIndex(str.C_Str()); embedded != nullptr && index >= 0) {
			return embedded_texture(*embedded, static_cast<unsigned int>(index), name);
		}
		return m_options.textures == mdl::texture_mode::copy ? copied_texture(name) : referenced_texture(name);
	}

	static std::string_view map_fault_text(mdl::map_fault fault)
	{
		switch (fault) {
		case mdl::map_fault::other_uv_set: return "map is left out: it lies by another uv set than the first";
		case mdl::map_fault::no_tangents: return "map is off: a mesh with it has no tangents";
		case mdl::map_fault::transformed: return "map has a texture transform, which is not applied";
		case mdl::map_fault::no_glow: return "is off: its strength reads 0";
		}
		return {};
	}

	void warn_if_transformed(aiMaterial* material, std::string_view name, aiTextureType type, std::string_view kind)
	{
		aiUVTransform transform;
		if (material->Get(AI_MATKEY_UVTRANSFORM(type, 0), transform) != AI_SUCCESS) return;
		constexpr float k_same = 1e-5f;
		const bool identity = std::abs(transform.mTranslation.x) < k_same && std::abs(transform.mTranslation.y) < k_same
			&& std::abs(transform.mScaling.x - 1.f) < k_same && std::abs(transform.mScaling.y - 1.f) < k_same
			&& std::abs(transform.mRotation) < k_same;
		if (!identity) warn_of_map(name, kind, mdl::map_fault::transformed);
	}

	void warn_of_map(std::string_view material, std::string_view map, mdl::map_fault fault)
	{
		if (!m_maps_warned.insert(std::format("{}/{}/{}", static_cast<int>(fault), map, material)).second) return;
		egLOG_WARN(k_log, "model '{}': the {} of the material '{}' {}", logged(m_options.display_name), map, logged(material),
			map_fault_text(fault));
		if (m_out.map_warnings.size() >= mdl::k_max_map_warnings) {
			++m_out.map_warnings_not_listed;
			return;
		}
		m_out.map_warnings.push_back({ cut_on_code_point(material, mdl::k_max_material_name_bytes), std::string(map), fault });
	}

	bool drawn_with_tangents(unsigned int material_index) const
	{
		for (unsigned int m = 0; m < m_scene->mNumMeshes; ++m) {
			const aiMesh* mesh = m_scene->mMeshes[m];
			if (mesh->mMaterialIndex == material_index && !mesh->HasTangentsAndBitangents() && keeps_a_face(*mesh, m_face_size)) return false;
		}
		return true;
	}

	bool makes_metal_rough(unsigned int index) const
	{
		return m_materials == mdl::material_model::metal_rough && is_metal_rough(*m_scene->mMaterials[index]);
	}

	// The glTF importer ends its list with the material of the meshes that name none.
	bool given_by_importer(unsigned int index) const { return makes_metal_rough(index) && index + 1 == m_scene->mNumMaterials; }

	// glTF takes a material that says nothing of metal for a rough metal, nearly black without a sky to reflect (#2209).
	// assimp gives the defaults as if they were written, so a file that writes these very numbers is taken so too.
	static bool has_default_metal(const aiMaterial& material)
	{
		float metallic = 0.f;
		float roughness = 0.f;
		return material.Get(AI_MATKEY_METALLIC_FACTOR, metallic) == AI_SUCCESS && metallic == 1.f
			&& material.Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness) == AI_SUCCESS && roughness == 1.f
			&& material.GetTextureCount(aiTextureType_METALNESS) == 0;
	}

	void note_unstated_metal(std::string_view material)
	{
		if (m_out.unstated_metals.size() < mdl::k_max_unstated_metals) {
			m_out.unstated_metals.push_back(cut_on_code_point(material, mdl::k_max_material_name_bytes));
		} else {
			++m_out.unstated_metals_not_listed;
		}
	}

	std::string material_name(unsigned int index) const
	{
		const std::string name = m_scene->mMaterials[index]->GetName().C_Str();
		if (!name.empty() || !makes_metal_rough(index)) return name;
		return given_by_importer(index) ? "no_material" : std::format("material_{}", index);
	}

	const json::value& material_of(unsigned int index)
	{
		const auto made = m_materials_made.find(index);
		return made != m_materials_made.end() ? made->second : m_materials_made.emplace(index, process_material(index)).first->second;
	}

	json::value process_material(unsigned int index)
	{
		aiMaterial* const material = m_scene->mMaterials[index];
		for (const texture_kind& logged_type : k_logged_types) {
			if (material->GetTextureCount(logged_type.type) > 0) {
				aiString str;
				material->GetTexture(logged_type.type, 0, &str);
				egLOG_DEBUG(k_log, "model '{}': {} texture: {} ({} in all)", logged(m_options.display_name), logged_type.name, logged(str.C_Str()),
					material->GetTextureCount(logged_type.type));
			}
		}

		const std::string mat_name = material_name(index);
		json::object jsmaterial;
		jsmaterial["__type"] = "material_desc";
		jsmaterial["__parent"] = mdl::reference::base_material;
		jsmaterial["name"] = mat_name;
		if (makes_metal_rough(index)) {
			write_metal_rough(material, mat_name, drawn_with_tangents(index), jsmaterial);
			if (has_default_metal(*material)) {
				jsmaterial["uniforms"].as_object()["metallic"] = 0.f;
				if (!given_by_importer(index)) note_unstated_metal(mat_name);
			}
		} else {
			write_phong(material, jsmaterial);
		}
		if (m_options.materials == mdl::material_mode::inline_desc) {
			return jsmaterial;
		}

		const res::tag mat_tag = material_file(mat_name, jsmaterial);
		refer(mat_tag);
		return json::value_from(mat_tag);
	}

	// Stores the material and returns its file. The first of a name keeps it, so a model imported again writes over the
	// file it had; another material of that name gets _2, _3..., never a name of the model, unless it is the same in
	// everything.
	res::tag material_file(const std::string& name, const json::object& desc)
	{
		const std::string base = res::sanitize_relative_path(name);
		// "Red" and "red" are one file on Windows, so names are told apart without their case everywhere.
		const auto key_of = [](std::string_view file) { return res::asset_name_key(file, true); };
		if (m_material_names.empty()) {
			for (unsigned int i = 0; i < m_scene->mNumMaterials; ++i) {
				m_material_names.insert(key_of(res::sanitize_relative_path(material_name(i))));
			}
		}
		std::vector<std::pair<json::object, res::tag>>& files = m_material_files[key_of(base)];
		for (const auto& [held, tag] : files) {
			if (held == desc) return tag;
		}
		std::string given = base;
		if (!files.empty()) {
			// The lower ones are taken by `files`.
			std::size_t number = files.size() + 1;
			do {
				given = std::format("{}_{}", base, number++);
			} while (!m_material_names.insert(key_of(given)).second);
		}
		const res::tag tag{ res::tag::memory, std::format("{}{}.mat.desc", m_options.material_folder, given) };
		store_desc(tag, desc);
		files.emplace_back(desc, tag);
		return tag;
	}

	void write_phong(aiMaterial* material, json::object& jsmaterial)
	{
		json::array samplers;
		json::array defines{ "LIGHTS_ENABLED" };
		json::value diffuse = material_texture(material, aiTextureType_DIFFUSE);
		if (diffuse.is_null()) diffuse = material_texture(material, aiTextureType_BASE_COLOR);
		const std::string name = jsmaterial.at("name").as_string().c_str();
		if (!diffuse.is_null()) {
			warn_if_transformed(material, name, aiTextureType_DIFFUSE, "diffuse");
			samplers.push_back(diffuse);
			defines.push_back("USE_TXM_AS_DIFFUSE");
		}
		if (json::value spec = material_texture(material, aiTextureType_SPECULAR); !spec.is_null()) {
			warn_if_transformed(material, name, aiTextureType_SPECULAR, "specular");
			samplers.resize(2);
			samplers[1] = spec;
			defines.push_back("USE_SPECULAR_MAP");
		}
		if (json::value normal = material_texture(material, aiTextureType_NORMALS); !normal.is_null()) {
			warn_if_transformed(material, name, aiTextureType_NORMALS, "normal");
			samplers.resize(3);
			samplers[2] = normal;
			defines.push_back("USE_NORMAL_MAP");
		}
		if (!samplers.empty()) {
			jsmaterial["samplers"] = samplers;
		}

		json::object uniforms;
		aiColor4D color;
		if (AI_SUCCESS == material->Get(AI_MATKEY_COLOR_DIFFUSE, color)) {
			uniforms["albedo"] = json::value_from(glm::vec4(color.r, color.g, color.b, color.a));
		}
		if (AI_SUCCESS == material->Get(AI_MATKEY_COLOR_EMISSIVE, color)) {
			uniforms["emissive"] = json::value_from(glm::vec4(color.r, color.g, color.b, color.a));
		}
		float shininess = 0;
		if (AI_SUCCESS == material->Get(AI_MATKEY_SHININESS, shininess)) {
			uniforms["shininess"] = json::value_from(shininess);
		}
		if (!uniforms.empty()) {
			jsmaterial["uniforms"] = uniforms;
		}

		jsmaterial["defines"] = defines;
		jsmaterial["queue"] = "mix";
		jsmaterial["shader"] = mdl::reference::phong_shader;
	}

	// The slots, defines and parameters of pbr.shader.desc.
	void write_metal_rough(aiMaterial* material, std::string_view name, bool tangents, json::object& jsmaterial)
	{
		json::array samplers;
		json::array defines;
		const auto add_map = [&](std::size_t slot, aiTextureType type, std::string_view define, std::string_view kind) {
			int uv_set = 0;
			material->Get(AI_MATKEY_UVWSRC(type, 0), uv_set);
			// The meshes keep the first set alone: by it the map would lie anywhere.
			if (uv_set != 0) return warn_of_map(name, kind, mdl::map_fault::other_uv_set);
			json::value map = material_texture(material, type);
			if (map.is_null()) return;
			warn_if_transformed(material, name, type, kind);
			if (samplers.size() <= slot) samplers.resize(slot + 1);
			samplers[slot] = std::move(map);
			if (type == aiTextureType_NORMALS && !tangents) return warn_of_map(name, kind, mdl::map_fault::no_tangents);
			defines.push_back(json::string(define));
		};
		add_map(0, aiTextureType_BASE_COLOR, "USE_BASE_COLOR_MAP", "base color");
		add_map(2, aiTextureType_NORMALS, "USE_NORMAL_MAP", "normal");
		add_map(3, aiTextureType_METALNESS, "USE_METALLIC_ROUGHNESS_MAP", "metal and roughness");
		add_map(4, aiTextureType_EMISSIVE, "USE_EMISSIVE_MAP", "emissive");
		add_map(5, aiTextureType_LIGHTMAP, "USE_OCCLUSION_MAP", "occlusion");
		if (!samplers.empty()) jsmaterial["samplers"] = std::move(samplers);

		json::object uniforms;
		aiColor4D color;
		if (material->Get(AI_MATKEY_BASE_COLOR, color) == AI_SUCCESS) uniforms["albedo"] = displayed_color(color, color.a);
		if (material->Get(AI_MATKEY_COLOR_EMISSIVE, color) == AI_SUCCESS) uniforms["emissive"] = displayed_color(color, 0.f);
		const auto add_number = [&](std::string_view name, const char* key, unsigned int type, unsigned int index) {
			float value = 0.f;
			if (material->Get(key, type, index, value) == AI_SUCCESS) uniforms[name] = value;
		};
		add_number("metallic", AI_MATKEY_METALLIC_FACTOR);
		add_number("roughness", AI_MATKEY_ROUGHNESS_FACTOR);
		add_number("emissive_strength", AI_MATKEY_EMISSIVE_INTENSITY);
		float strength = 1.f;
		if (material->Get(AI_MATKEY_EMISSIVE_INTENSITY, strength) == AI_SUCCESS && strength == 0.f
			&& material->Get(AI_MATKEY_COLOR_EMISSIVE, color) == AI_SUCCESS && (color.r > 0.f || color.g > 0.f || color.b > 0.f)) {
			warn_of_map(name, "glow", mdl::map_fault::no_glow);
		}
		add_number("normal_scale", AI_MATKEY_GLTF_TEXTURE_SCALE(aiTextureType_NORMALS, 0));
		// The glTF importer writes the strength under this key, not under AI_MATKEY_GLTF_TEXTURE_STRENGTH.
		add_number("occlusion_strength", "$tex.file.strength", aiTextureType_LIGHTMAP, 0);

		aiString alpha_mode;
		material->Get(AI_MATKEY_GLTF_ALPHAMODE, alpha_mode);
		const bool blended = std::string_view(alpha_mode.C_Str()) == "BLEND";
		// An opaque material keeps the shader's cutoff of 0, which cuts nothing.
		if (std::string_view(alpha_mode.C_Str()) == "MASK") add_number("alpha_cutoff", AI_MATKEY_GLTF_ALPHACUTOFF);
		jsmaterial["uniforms"] = std::move(uniforms);
		jsmaterial["defines"] = std::move(defines);
		jsmaterial["queue"] = blended ? "mix" : "opaque";
		jsmaterial["shader"] = blended ? mdl::reference::pbr_blend_shader : mdl::reference::pbr_shader;
	}

	// The bind matrix is the pair's of mesh and bone, the palette's is the bone's (#2242).
	struct mesh_binding
	{
		// Takes the mesh's vertices into the space the bones' own bind matrices expect.
		std::optional<glm::mat4> into_common;
		// The palette slot of every aiBone of the mesh.
		std::vector<int> slots;
	};

	// The corners of the box around the mesh: two bind matrices that put them in one place put every vertex there.
	static std::array<glm::vec3, 8> corners_of(const aiMesh* mesh)
	{
		ds::aabb3 box;
		for (unsigned int i = 0; i < mesh->mNumVertices; ++i) ds::expand(box, convert_to_glm(mesh->mVertices[i]));
		std::array<glm::vec3, 8> out{};
		for (int i = 0; i < 8; ++i) {
			out[i] = { (i & 1) ? box.max.x : box.min.x, (i & 2) ? box.max.y : box.min.y, (i & 4) ? box.max.z : box.min.z };
		}
		return out;
	}

	static bool same_bind(const glm::mat4& a, const glm::mat4& b, const std::array<glm::vec3, 8>& corners)
	{
		float apart = 0.f;
		float extent = 0.f;
		for (const glm::vec3& corner : corners) {
			const glm::vec3 at = glm::vec3(a * glm::vec4(corner, 1.f));
			apart = std::max(apart, glm::distance(at, glm::vec3(b * glm::vec4(corner, 1.f))));
			extent = std::max(extent, glm::distance(at, glm::vec3(a * glm::vec4(corners[0], 1.f))));
		}
		return apart <= 1e-4f * std::max(extent, 1e-6f);
	}

	static bool all_weighted(const aiMesh* mesh)
	{
		std::vector<bool> weighted(mesh->mNumVertices, false);
		for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi) {
			const aiBone* bone = mesh->mBones[bi];
			for (unsigned int wi = 0; wi < bone->mNumWeights; ++wi) {
				if (bone->mWeights[wi].mVertexId < weighted.size() && bone->mWeights[wi].mWeight > 0.f) {
					weighted[bone->mWeights[wi].mVertexId] = true;
				}
			}
		}
		return std::ranges::find(weighted, false) == weighted.end();
	}

	// One matrix that takes every bone's own bind matrix to the mesh's: where the mesh stands in the file (FBX). None when
	// the bones disagree, when it cannot be undone, or when a vertex has no bone and would be moved for nothing.
	std::optional<glm::mat4> placement_of(const aiMesh* mesh, const std::array<glm::vec3, 8>& corners) const
	{
		const aiBone* first = mesh->mBones[0];
		const glm::mat4& own = m_bind.at(first->mName.C_Str());
		if (!(std::abs(glm::determinant(own)) > 0.f)) return std::nullopt;
		const glm::mat4 placement = glm::inverse(own) * convert_to_glm(first->mOffsetMatrix);
		const float volume = std::abs(glm::determinant(glm::mat3(placement)));
		if (!std::isfinite(volume) || !(volume > 1e-12f) || !all_weighted(mesh)) return std::nullopt;
		for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi) {
			const aiBone* bone = mesh->mBones[bi];
			if (!same_bind(convert_to_glm(bone->mOffsetMatrix), m_bind.at(bone->mName.C_Str()) * placement, corners)) return std::nullopt;
		}
		return placement;
	}

	// The slot of the bone with another bind matrix than its own: a slot of a node under the bone.
	int other_slot(const std::string& bone, const glm::mat4& bind, const std::array<glm::vec3, 8>& corners)
	{
		auto& others = m_other_binds[bone];
		for (const auto& [slot, known] : others) {
			if (same_bind(known, bind, corners)) return slot;
		}
		others.emplace_back(m_palette_size, bind);
		return m_palette_size++;
	}

	void bind_mesh(const aiMesh* mesh)
	{
		const std::array<glm::vec3, 8> corners = corners_of(mesh);
		mesh_binding& binding = m_bindings[mesh];
		binding.slots.reserve(mesh->mNumBones);
		bool differs = false;
		for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi) {
			const aiBone* bone = mesh->mBones[bi];
			binding.slots.push_back(m_bone_index.at(bone->mName.C_Str()));
			differs = differs || !same_bind(convert_to_glm(bone->mOffsetMatrix), m_bind.at(bone->mName.C_Str()), corners);
		}
		if (!differs) return;
		binding.into_common = placement_of(mesh, corners);
		if (binding.into_common) return;
		for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi) {
			const aiBone* bone = mesh->mBones[bi];
			const glm::mat4 bind = convert_to_glm(bone->mOffsetMatrix);
			if (!same_bind(bind, m_bind.at(bone->mName.C_Str()), corners)) {
				binding.slots[bi] = other_slot(bone->mName.C_Str(), bind, corners);
			}
		}
	}

	// Appends the vertices and the faces of the kept size of `mesh`; false (nothing appended) when it has none. The faces
	// dropped are counted in one warning naming the model and the mesh.
	bool process_mesh_geometry(const aiMesh* mesh)
	{
		unsigned int kept = 0;
		unsigned int dropped_lines = 0;
		unsigned int dropped_points = 0;
		unsigned int dropped_other = 0;
		for (unsigned int i = 0; i < mesh->mNumFaces; ++i) {
			const unsigned int count = mesh->mFaces[i].mNumIndices;
			if (count == m_face_size) ++kept;
			else if (count == 2) ++dropped_lines;
			else if (count == 1) ++dropped_points;
			else ++dropped_other;
		}
		if (dropped_lines + dropped_points + dropped_other > 0) {
			egLOG_WARN(k_log, "model '{}': mesh '{}': dropped {} line(s) and {} point(s){}: the geometry holds {} only",
				logged(m_options.display_name), logged(mesh->mName.C_Str()), dropped_lines, dropped_points,
				dropped_other > 0 ? std::format(" and {} other face(s)", dropped_other) : std::string{},
				rnd::topology_name(m_topology));
		}
		if (kept == 0) {
			return false;
		}

		// Every vertex in the geometry's layout (#1100): what this mesh lacks takes the default of scn::import_layout.
		const scn::import_layout::vertex_attributes layout = scn::import_layout::attributes_of(m_geometry.layout);
		if (layout.normal && !mesh->HasNormals()) {
			egLOG_WARN(k_log, "model '{}': mesh '{}' has no normals: written as (0, 0, 1)", logged(m_options.display_name), logged(mesh->mName.C_Str()));
		}
		const auto bound = m_bindings.find(mesh);
		const std::optional<glm::mat4> into = bound != m_bindings.end() ? bound->second.into_common : std::nullopt;
		for (unsigned int i = 0; i < mesh->mNumVertices; i++) {
			scn::import_layout::vertex_values vertex;
			vertex.position = convert_to_glm(mesh->mVertices[i]);
			if (mesh->HasNormals()) {
				vertex.normal = convert_to_glm(mesh->mNormals[i]);
			}
			if (mesh->HasTextureCoords(0)) {
				vertex.uv = glm::vec2(convert_to_glm(mesh->mTextureCoords[0][i]));
			}
			if (mesh->HasTangentsAndBitangents()) {
				vertex.tangent = convert_to_glm(mesh->mTangents[i]);
				vertex.bitangent = convert_to_glm(mesh->mBitangents[i]);
			}
			if (into) {
				// Where the mesh ends up does not change, so neither does the order of its triangles, mirrored or not.
				const glm::mat3 linear{ *into };
				vertex.position = glm::vec3(*into * glm::vec4(vertex.position, 1.f));
				if (vertex.normal) vertex.normal = glm::normalize(glm::transpose(glm::inverse(linear)) * *vertex.normal);
				if (vertex.tangent) vertex.tangent = glm::normalize(linear * *vertex.tangent);
				if (vertex.bitangent) vertex.bitangent = glm::normalize(linear * *vertex.bitangent);
			}
			const std::size_t begin = m_geometry.vertices.size();
			scn::import_layout::append_vertex(m_geometry.vertices, layout, vertex);
			ASSERT_MSG(m_geometry.vertices.size() - begin == m_geometry.layout.get_stride(), "Stride mismatch");
		}

		// Only a triangle with uvs has uv bounds.
		const bool uv_bounds = mesh->HasTextureCoords(0) && m_face_size == 3;
		for (unsigned int i = 0; i < mesh->mNumFaces; i++) {
			const aiFace& face = mesh->mFaces[i];
			if (face.mNumIndices != m_face_size) continue;
			for (unsigned int j = 0; j < face.mNumIndices; j++) {
				m_geometry.indices.push_back(face.mIndices[j]);
			}
			if (!uv_bounds) continue;
			ds::bbox box;
			for (unsigned int j = 0; j < 3; ++j) {
				ds::expand(box, glm::vec2(convert_to_glm(mesh->mTextureCoords[0][face.mIndices[j]])));
			}
			m_geometry.bounds.push_back({ box, static_cast<uint32_t>(m_geometry.bounds.size()) });
		}
		return true;
	}

	// Skinning weights of `mesh` as skinning_manager reads them:
	// out[vertex] = [bone_idx_0, bone_idx_1, ..., weight_0_as_uint32, weight_1_as_uint32, ...]
	void build_mesh_skin_weights(const aiMesh* mesh, std::size_t vx_begin)
	{
		std::vector<std::vector<uint32_t>>& out_weights = m_out.skin_weights;
		const std::size_t num_vx = mesh->mNumVertices;
		std::vector<std::vector<std::pair<int, float>>> vtx_bones(num_vx);
		for (unsigned int bi = 0; bi < mesh->mNumBones; ++bi) {
			const aiBone* b = mesh->mBones[bi];
			const int bidx = m_bindings.at(mesh).slots[bi];
			for (unsigned int wi = 0; wi < b->mNumWeights; ++wi) {
				const unsigned int vi = b->mWeights[wi].mVertexId;
				if (vi < vtx_bones.size())
					vtx_bones[vi].emplace_back(bidx, b->mWeights[wi].mWeight);
			}
		}

		const std::size_t required_size = vx_begin + num_vx;
		if (out_weights.size() < required_size)
			out_weights.resize(required_size);
		for (std::size_t vi = 0; vi < num_vx; ++vi) {
			const auto& vw = vtx_bones[vi];
			std::vector<uint32_t> column(vw.size() * 2);
			for (std::size_t k = 0; k < vw.size(); ++k) {
				column[k] = static_cast<uint32_t>(vw[k].first);
				column[vw.size() + k] = std::bit_cast<uint32_t>(vw[k].second);
			}
			out_weights[vx_begin + vi] = std::move(column);
		}
	}

	// Reserves a sibling name that is not taken yet (children keep distinct names even though v2 could store duplicates:
	// animation channels and the editor address nodes by name).
	static std::string unique_child_name(std::unordered_set<std::string>& used_names, const std::string& name)
	{
		std::string candidate = name;
		for (unsigned int suffix = 1; !used_names.insert(candidate).second; ++suffix)
			candidate = std::format("{}_{}", name, suffix);
		return candidate;
	}

	json::object build_node(const aiNode* node, const std::string& node_path, std::string_view node_key = {},
		const std::vector<std::string>& parent_target = {})
	{
		json::object jsnode;
		const std::string node_name = node->mName.C_Str();
		// Hash of the name path: re-importing the same model yields the same ids.
		const std::string node_id = desc::format_node_id(desc::derive_node_id(node_path));
		jsnode["__id"] = node_id;
		// A channel names its node, the first of that name: the track's target from the model's root (its player) down.
		std::vector<std::string> target = parent_target;
		if (!node_key.empty()) target.push_back(node_id);
		else if (root_is_animated()) target.push_back(animated_root_id());
		m_node_targets.emplace(node_name, target);
		// The root of the file has no name of its own; every other node is named by its (unique among siblings) key.
		if (!node_key.empty())
			jsnode["name"] = std::string{ node_key };

		const trs_result trs = decompose_aimatrix(node->mTransformation);
		{
			json::object transform;
			bool has_transform = false;
			if (trs.position != glm::vec3(0)) { transform["position"] = json::value_from(trs.position); has_transform = true; }
			if (trs.rotation_deg != glm::vec3(0)) { transform["rotation"] = json::value_from(trs.rotation_deg); has_transform = true; }
			if (trs.scale != glm::vec3(1)) { transform["scale"] = json::value_from(trs.scale); has_transform = true; }
			if (has_transform)
				jsnode["transform"] = transform;
		}

		json::object components;
		if (auto it = m_bone_index.find(node_name); it != m_bone_index.end()) {
			components["bone_desc"] = bone_component_of(m_bind.at(node_name), it->second);
		}
		// Nodes with animation channels.
		if (m_animated.contains(node_name)) {
			components["animated_node_desc"] = json::object{ {"__type", "animated_node_desc"} };
		}
		if (!components.empty())
			jsnode["components"] = components;

		json::array children;
		std::unordered_set<std::string> used_child_names;

		// One child per mesh of this node.
		for (unsigned int i = 0; i < node->mNumMeshes; ++i) {
			const aiMesh* mesh = m_scene->mMeshes[node->mMeshes[i]];
			const std::size_t vx_begin = m_geometry.vertices.size() / m_geometry.layout.get_stride();
			const std::size_t ind_begin = m_geometry.indices.size();
			if (!process_mesh_geometry(mesh)) {
				continue; // nothing of it is drawn (#1092)
			}
			const std::size_t vx_end = m_geometry.vertices.size() / m_geometry.layout.get_stride();
			const std::size_t ind_end = m_geometry.indices.size();

			json::object mesh_node_comp;
			mesh_node_comp["__type"] = "mesh_node_desc";
			mesh_node_comp["geometry"] = json::value_from(m_options.geometry_tag);
			mesh_node_comp["vx_begin"] = vx_begin;
			mesh_node_comp["vx_end"] = vx_end;
			mesh_node_comp["ind_begin"] = ind_begin;
			mesh_node_comp["ind_end"] = ind_end;
			mesh_node_comp["material"] = material_of(mesh->mMaterialIndex);

			json::object mesh_components;
			mesh_components["mesh_node_desc"] = mesh_node_comp;
			if (mesh->mNumBones > 0) {
				json::object skinning_comp;
				skinning_comp["__type"] = "skinning_desc";
				// The weights number the bones of the whole file, so every skin's palette holds them all.
				skinning_comp["bone_count"] = m_palette_size;
				skinning_comp["skinning_tag"] = json::value_from(m_options.prefab_tag);
				mesh_components["skinning_desc"] = skinning_comp;
				build_mesh_skin_weights(mesh, vx_begin);
			}

			// Same-named meshes under one node must not overwrite each other.
			const std::string mesh_key = unique_child_name(used_child_names, "mesh_" + std::string(mesh->mName.C_Str()));
			json::object mesh_child;
			mesh_child["__id"] = desc::format_node_id(desc::derive_node_id(node_path + "/" + mesh_key));
			mesh_child["name"] = mesh_key;
			mesh_child["components"] = mesh_components;
			children.push_back(std::move(mesh_child));
		}

		for (unsigned int i = 0; i < node->mNumChildren; ++i) {
			const aiNode* child_node = node->mChildren[i];
			// Same-named siblings (and a node named like a mesh child) must not collapse into one key.
			const std::string child_key = unique_child_name(used_child_names, child_node->mName.C_Str());
			children.push_back(build_node(child_node, node_path + "/" + child_key, child_key, target));
		}

		// A node that stays on the bone, one for every other bind matrix of it. No node of the file has its name: clips
		// name their nodes.
		if (const auto others = m_other_binds.find(node_name); others != m_other_binds.end()) {
			for (const auto& [slot, bind] : others->second) {
				std::string key = node_name + "~bind";
				while (m_scene->mRootNode->FindNode(key.c_str()) || used_child_names.contains(key)) key += '~';
				used_child_names.insert(key);
				json::object bind_child;
				bind_child["__id"] = desc::format_node_id(desc::derive_node_id(node_path + "/" + key));
				bind_child["name"] = key;
				bind_child["components"] = json::object{ { "bone_desc", bone_component_of(bind, slot) } };
				children.push_back(std::move(bind_child));
			}
		}

		if (!children.empty())
			jsnode["children"] = children;
		return jsnode;
	}

	static json::object bone_component_of(const glm::mat4& bind, int slot)
	{
		json::object bone_comp;
		bone_comp["__type"] = "bone_desc";
		bone_comp["offset_matrix"] = json::value_from(bind);
		bone_comp["index"] = slot;
		return bone_comp;
	}

	// A clip that animates the root of the file would move the node that places the model in a level (#2107), so what
	// the file's root is becomes a node below the prefab's root. The ids of its descendants are still made of the same
	// names, so a model imported again keeps them.
	bool root_is_animated() const { return m_animated.contains(m_scene->mRootNode->mName.C_Str()); }

	bool root_has_channel() const
	{
		for (unsigned int ai = 0; ai < m_scene->mNumAnimations; ++ai) {
			const aiAnimation* anim = m_scene->mAnimations[ai];
			for (unsigned int ci = 0; ci < anim->mNumChannels; ++ci) {
				if (anim->mChannels[ci]->mNodeName == m_scene->mRootNode->mName) return true;
			}
		}
		return false;
	}

	std::string animated_root_id() const
	{
		return desc::format_node_id(desc::derive_node_id(std::string(m_scene->mRootNode->mName.C_Str()) + "/#animated"));
	}

	json::object under_a_still_root(json::object animated) const
	{
		json::object root;
		root["__id"] = animated.at("__id");
		if (m_root_rest) {
			if (const auto rest = animated.find("transform"); rest != animated.end()) {
				root["transform"] = std::move(rest->value());
				animated.erase(rest);
			}
		}
		animated["__id"] = animated_root_id();
		const std::string_view name = m_scene->mRootNode->mName.C_Str();
		animated["name"] = name.empty() ? std::string_view{ "root" } : name;
		root["children"] = json::array{ std::move(animated) };
		return root;
	}

	// Triangles as the desc and its binary file (EPIC-79), the binary file first; lines, points and a model without
	// meshes as JSON arrays with the topology named. False: the loader would refuse the triangles.
	bool store_geometry()
	{
		const res::tag& geom_tag = m_options.geometry_tag;
		rnd::geometry_file_options geometry_options;
		geometry_options.header["__parent"] = mdl::reference::base_geometry;
		geometry_options.bounds = !m_geometry.bounds.empty();
		geometry_options.topology = m_topology;
		const bool has_meshes = !m_geometry.vertices.empty();
		if (has_meshes && m_topology == rnd::geometry_topology::triangles) {
			const rnd::geometry_files files = rnd::encode_geometry_files(geom_tag, m_geometry.view(), geometry_options);
			if (!files) {
				m_out.failed = mdl::failure::geometry;
				m_out.error = files.error;
				return false;
			}
			// store() registers the bytes for readers before it returns and queues the write on the resolver's one io
			// thread: the binary file is served and written before the desc, so the lock need not wait for the disk.
			const res::desc_binary::save_lock lock(geom_tag);
			m_sink.store(*res::desc_binary::binary_tag(geom_tag), files.binary);
			m_sink.store(geom_tag, files.desc);
		} else {
			json::object jsgeometry;
			jsgeometry["__type"] = "geometry_desc";
			jsgeometry["__parent"] = mdl::reference::base_geometry;
			if (has_meshes) {
				egLOG_WARN(k_log, "model '{}': geometry '{}' stays in JSON arrays: not triangles ({})", logged(m_options.display_name),
					geom_tag.view(), rnd::topology_name(m_topology));
				jsgeometry[rnd::geometry_topology_key] = rnd::topology_name(m_topology);
			}
			rnd::write_geometry_arrays(geom_tag, m_geometry.view(), jsgeometry);
			m_sink.store(geom_tag, json_bytes(jsgeometry));
		}
		refer(geom_tag);
		return true;
	}

	const aiScene* m_scene;
	mdl::import_sink& m_sink;
	mdl::file_source& m_files;
	const mdl::import_options& m_options;
	mdl::material_model m_materials;
	mdl::import_result& m_out;
	geometry_data m_geometry;
	rnd::geometry_topology m_topology = rnd::geometry_topology::triangles;
	unsigned int m_face_size = 3;
	std::unordered_map<std::string, int> m_bone_index;
	std::unordered_map<std::string, glm::mat4> m_bind;
	std::unordered_map<std::string, std::vector<std::pair<int, glm::mat4>>> m_other_binds;
	std::unordered_map<const aiMesh*, mesh_binding> m_bindings;
	int m_palette_size = 0;
	std::unordered_set<std::string> m_animated;
	std::optional<root_rest> m_root_rest;
	std::unordered_map<std::string, std::vector<std::string>> m_node_targets;
	std::unordered_set<res::tag> m_referred;
	std::unordered_map<unsigned int, json::value> m_materials_made;
	std::unordered_set<std::string> m_material_names;
	std::unordered_map<std::string, std::vector<std::pair<json::object, res::tag>>> m_material_files;
	std::unordered_set<std::string> m_clip_names;
	std::vector<std::pair<res::tag, std::vector<std::byte>>> m_clip_files;
	std::unordered_set<std::string> m_missing_seen;
	std::unordered_set<std::string> m_maps_warned;
	const std::string m_texture_stem;
	std::unordered_map<unsigned int, json::value> m_embedded;
	std::uint64_t m_embedded_bytes = 0;
};

// The size of `scene` without recursion: a model file chooses how deep its tree is.
mdl::scene_size size_of(const aiScene& scene)
{
	mdl::scene_size size;
	size.meshes = scene.mNumMeshes;
	for (unsigned int m = 0; m < scene.mNumMeshes; ++m) {
		const aiMesh* mesh = scene.mMeshes[m];
		size.vertices += mesh->mNumVertices;
		for (unsigned int f = 0; f < mesh->mNumFaces; ++f) {
			size.indices += mesh->mFaces[f].mNumIndices;
		}
	}
	std::vector<std::pair<const aiNode*, std::uint64_t>> pending;
	if (scene.mRootNode) pending.emplace_back(scene.mRootNode, 1);
	while (!pending.empty()) {
		const auto [node, depth] = pending.back();
		pending.pop_back();
		++size.nodes;
		size.depth = std::max(size.depth, depth);
		for (unsigned int c = 0; c < node->mNumChildren; ++c) {
			pending.emplace_back(node->mChildren[c], depth + 1);
		}
	}
	return size;
}

}

std::string mdl::scene_size_problem(const scene_size& size)
{
	if (size.nodes > k_max_scene_nodes) return std::format("too many nodes: {} (limit {})", size.nodes, k_max_scene_nodes);
	if (size.depth > k_max_scene_depth) {
		return std::format("the node tree is too deep: {} levels (limit {})", size.depth, k_max_scene_depth);
	}
	if (size.meshes > k_max_scene_meshes) return std::format("too many meshes: {} (limit {})", size.meshes, k_max_scene_meshes);
	if (size.vertices > k_max_scene_vertices) {
		return std::format("too many vertices: {} (limit {})", size.vertices, k_max_scene_vertices);
	}
	if (size.indices > k_max_scene_indices) return std::format("too many indices: {} (limit {})", size.indices, k_max_scene_indices);
	return {};
}

mdl::stored_texels mdl::store_texels(std::span<const std::byte> bgra, std::uint32_t width, std::uint32_t height)
{
	constexpr auto max_side = static_cast<std::uint32_t>(res::image_format::max_picture_side);
	if (width < 1 || height < 1 || width > max_side || height > max_side) return {};
	// Both sides at most 16384: no product below overflows.
	if (std::uint64_t{ width } * height * 4 > res::image_format::max_picture_decoded_bytes) return {};
	const std::size_t row_bytes = std::size_t{ width } * 4;
	const std::size_t pixel_bytes = row_bytes * height;
	if (bgra.size() != pixel_bytes) return {};
	const bool inline_pixels = pixel_bytes <= k_max_inline_texture_bytes && width <= k_max_inline_texture_side && height <= k_max_inline_texture_side;
	const std::size_t offset = inline_pixels ? 0 : res::image_format::raw_header_size;

	std::vector<std::byte> out(offset + pixel_bytes);
	for (std::size_t row = 0; row < height; ++row) {
		// Inline pixels run top row first, as assimp's; a .raw file is read bottom row first.
		const std::size_t to_row = inline_pixels ? row : height - 1 - row;
		const std::byte* from = bgra.data() + row * row_bytes;
		std::byte* to = out.data() + offset + to_row * row_bytes;
		for (std::size_t x = 0; x < row_bytes; x += 4) {
			to[x + 0] = from[x + 2];
			to[x + 1] = from[x + 1];
			to[x + 2] = from[x + 0];
			to[x + 3] = from[x + 3];
		}
	}

	stored_texels stored;
	if (inline_pixels) {
		stored.pixels = json::object{ { "width", std::int64_t{ width } }, { "height", std::int64_t{ height } }, { "format", "RGBA8" },
			{ "base64", base64_of(out) } };
		return stored;
	}
	res::image_format::raw_header header;
	header.size = glm::ivec2(static_cast<int>(width), static_cast<int>(height));
	header.channels = 4;
	std::memcpy(out.data(), &header, res::image_format::raw_header_size);
	stored.raw = std::move(out);
	return stored;
}

mdl::import_result mdl::import_model(std::string_view model_name, file_source& files, import_sink& sink, const import_options& options)
{
	return import_model(model_name, files, sink, options, mesh_processing{});
}

mdl::import_result mdl::import_model(std::string_view model_name, file_source& files, import_sink& sink,
	const import_options& options, const mesh_processing& processing)
{
	return import_model(model_name, files, sink, options, import_settings{ .meshes = processing });
}

mdl::import_result mdl::import_model(std::string_view model_name, file_source& files, import_sink& sink,
	const import_options& options, const import_settings& settings)
{
	import_result out;
	out.geometry_tag = options.geometry_tag;
	out.prefab_tag = options.prefab_tag;
	checkpoint(options);

	Assimp::Importer importer;
	const aiScene* scene = read_scene(importer, model_name, files, options, post_process_flags(settings.meshes));
	// An aborted parse also returns no scene: that is a stop, not an import error.
	checkpoint(options);
	if (past_deadline(options.deadline)) {
		out.failed = failure::timed_out;
		out.error = "the model took too long to read";
		return out;
	}
	if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode) {
		out.failed = failure::parse;
		out.error = importer.GetErrorString();
		return out;
	}
	if (std::string problem = scene_size_problem(size_of(*scene)); !problem.empty()) {
		out.failed = failure::too_large;
		out.error = std::move(problem);
		return out;
	}

	scene_import(scene, sink, files, options, settings.materials, out).run();
	return out;
}

mdl::referenced_files mdl::list_referenced_files(std::string_view model_name, file_source& files, const import_options& options)
{
	return list_referenced_files(model_name, files, options, import_settings{});
}

mdl::referenced_files mdl::list_referenced_files(std::string_view model_name, file_source& files, const import_options& options,
	const import_settings& settings)
{
	referenced_files out;
	Assimp::Importer importer;
	const aiScene* scene = read_scene(importer, model_name, files, options, 0);
	checkpoint(options);
	if (past_deadline(options.deadline)) {
		out.failed = failure::timed_out;
		out.error = "the model took too long to read";
		return out;
	}
	if (!scene) {
		out.failed = failure::parse;
		out.error = importer.GetErrorString();
		return out;
	}
	for (unsigned int m = 0; m < scene->mNumMaterials; ++m) {
		const aiMaterial* material = scene->mMaterials[m];
		const bool metal_rough = settings.materials == material_model::metal_rough && is_metal_rough(*material);
		const std::span<const aiTextureType> read = metal_rough ? std::span<const aiTextureType>(k_metal_rough_types)
			: std::span<const aiTextureType>(k_phong_types);
		for (const aiTextureType type : read) {
			for (unsigned int i = 0; i < material->GetTextureCount(type); ++i) {
				aiString name;
				material->GetTexture(type, i, &name);
				if (scene->GetEmbeddedTexture(name.C_Str())) continue;
				out.textures.emplace_back(name.C_Str());
			}
		}
	}
	return out;
}
