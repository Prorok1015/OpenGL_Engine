#!/usr/bin/env python3
"""Adds four levels full of textures to a project, to compare a packaged game with and without compressed textures (#2103).

    make_scenes.py --project <copy of the empty template> --samples <OpenGL_Engine_samples> [--compress]

Without --compress the project's textures stay as they are ("package": {"compress_textures": false}); run it again with
--compress over the same project for the other package. The levels, each a wall of planes in front of a still camera:
  train     12 materials of the train, 36 pictures of 4096 x 4096 (colour, normal, metal and roughness), light from the side
  backpack  colour and normal map of the backpack, close
  card      the sample card, its frame with an alpha over its face
  text      a picture of a UI screen with small text, unlit
Only the standard library; the same call writes the same files.
"""
import argparse
import json
import os
import shutil
import uuid

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))
TEXT_PICTURE = os.path.join(ROOT, "tests", "data", "text_golden", "ui_scene_1920x1080_100.png")
TRAIN = ["Back_bumper", "Body_base", "Body_panels", "Boxes", "Cab_extirior", "Cab_interior_walls", "Coupling_rods_suspension",
	"Front_bumber", "Front_grille1", "Underside", "Wheels", "cab_interior_objects"]
SCENES = ("train", "backpack", "card", "text")
PLANE = "res://shapes/plane.geom.desc"
# A plane turned to the camera shows its picture upside down.
UPRIGHT = [0.0, 1.0, 1.0, -1.0]


class Project:
	def __init__(self, folder):
		self.folder = folder

	def write(self, name, data):
		"""res://compare/<name> and its .resource; the tag."""
		path = os.path.join(self.folder, "res", "compare", *name.split("/"))
		os.makedirs(os.path.dirname(path), exist_ok=True)
		with open(path, "wb") as out:
			out.write(data)
		meta = {"__type": "resource_meta", "__version": 1, "__guid": str(uuid.uuid5(uuid.NAMESPACE_URL, "snk-texture-compare/" + name)),
			"importer": "", "settings": {}, "flags": []}
		with open(path + ".resource", "w", encoding="utf-8", newline="\n") as out:
			out.write(json.dumps(meta, indent=4) + "\n")
		return "res://compare/" + name

	def desc(self, name, document):
		return self.write(name, (json.dumps(document, indent=4) + "\n").encode())

	def texture(self, picture, name, mips=True):
		with open(picture, "rb") as source:
			data = self.write("textures/" + name + os.path.splitext(picture)[1].lower(), source.read())
		return self.desc("textures/" + name + ".txm.desc", {"__type": "texture_2d_desc", "__version": 1, "name": name, "header": {
			"type": "texture_2d", "usage": "sampled", "wrap": "clamp_to_edge", "mag": "linear", "min": "linear_mipmap_nearest" if mips else "linear",
			"data": {"mip_levels": 32 if mips else 1}}, "data": data})

	def material(self, name, shader, samplers, defines, queue="opaque"):
		return self.desc("materials/" + name + ".mat.desc", {"__type": "material_desc", "__version": 3, "defines": defines,
			"samplers": samplers, "sampler_uv_rects": [UPRIGHT] * len(samplers), "shader": "res://shaders/" + shader + ".shader.desc",
			"queue": queue, "render_mode": "TRIANGLE"})

	def level(self, name, planes):
		"""`planes`: (material, x, y, width, height, distance)."""
		def node(number, title, components, **transform):
			made = {"__id": "%016x" % (0x2103000000000000 + number), "name": title}
			if transform:
				made["transform"] = transform
			made["components"] = components
			return made

		children = [
			node(1, "Camera", {"camera": {"__type": "camera_desc", "__version": 2, "fov": 45.0}}),
			node(2, "Light", {"light": {"__type": "directional_light_desc", "__version": 1, "direction": [0.75, -0.35, -0.55, 0.0],
				"diffuse": [1.6, 1.6, 1.6, 1.0], "ambient": [0.25, 0.25, 0.25, 1.0]}}),
		]
		for index, (material, x, y, width, height, distance) in enumerate(planes):
			mesh = {"__type": "mesh_node_desc", "__version": 1, "geometry": PLANE, "vx_begin": 0, "vx_end": 4, "ind_begin": 0, "ind_end": 6,
				"material": material}
			children.append(node(index + 10, "Plane %d" % index, {"mesh": mesh}, position=[x, y, -distance], rotation=[90.0, 0.0, 0.0],
				scale=[width, 1.0, height]))
		world = {"__type": "world_desc", "__version": 6, "name": "scene", "systems": ["inp::update_input_state", "scn::depth_system",
			"scn::transform_system", "scn::update_camera_matrix_system"], "__id": "2103000000000001",
			"components": {"anchor": {"__type": "anchor_desc", "__version": 1}}, "children": children}
		self.desc("levels/" + name + ".desc", {"__type": "level_desc", "__version": 2, "name": name, "worlds": [world]})


def make_scenes(project, samples):
	# At 45 degrees and a distance of 2.5 the view is 2.07 high and, at 16:9, 3.68 wide.
	planes = []
	for index, name in enumerate(TRAIN):
		def picture(kind):
			return project.texture(os.path.join(samples, "train", "textures", "%s_%s.png" % (name, kind)), "train_%s_%s" % (name.lower(), kind.lower()))
		material = project.material("train_" + name.lower(), "pbr", [picture("baseColor"), None, picture("normal"), picture("metallicRoughness")],
			["USE_BASE_COLOR_MAP", "USE_NORMAL_MAP", "USE_METALLIC_ROUGHNESS_MAP"])
		planes.append((material, -1.02 + 0.68 * (index % 4), 0.68 - 0.68 * (index // 4), 0.66, 0.66, 2.5))
	project.level("train", planes)

	backpack = project.material("backpack", "scene", [project.texture(os.path.join(samples, "backpack", "diffuse.jpg"), "backpack_colour"), None,
		project.texture(os.path.join(samples, "backpack", "normal.png"), "backpack_normal")], ["LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE", "USE_NORMAL_MAP"])
	project.level("backpack", [(backpack, 0.0, 0.0, 3.6, 3.6, 2.5)])

	card = os.path.join(samples, "card")
	face = project.material("card_face", "scene", [project.texture(os.path.join(card, "card_face.png"), "card_face", mips=False)],
		["LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE"])
	back = project.material("card_back", "scene", [project.texture(os.path.join(card, "card_back.png"), "card_back", mips=False)],
		["LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE"])
	frame = project.material("card_frame", "mix_opaque_trans_scene", [project.texture(os.path.join(card, "card_frame.png"), "card_frame", mips=False)],
		["LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE"], queue="mix")
	project.level("card", [(face, -0.75, 0.0, 1.38, 1.92, 2.5), (frame, -0.75, 0.0, 1.38, 1.92, 2.49), (back, 0.75, 0.0, 1.38, 1.92, 2.5)])

	text = project.material("text", "unlit", [project.texture(TEXT_PICTURE, "text", mips=False)], ["USE_TXM_AS_DIFFUSE"])
	project.level("text", [(text, 0.0, 0.0, 3.68, 2.07, 2.5)])


def main():
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument("--project", required=True)
	parser.add_argument("--samples", required=True)
	parser.add_argument("--compress", action="store_true")
	args = parser.parse_args()
	manifest_path = os.path.join(args.project, "project.snkproj")
	with open(manifest_path, encoding="utf-8") as source:
		manifest = json.load(source)
	shutil.rmtree(os.path.join(args.project, "res", "compare"), ignore_errors=True)
	make_scenes(Project(args.project), args.samples)
	package = manifest.setdefault("package", {})
	package["include"] = sorted(set(package.get("include", [])) | {"res://compare/levels/%s.desc" % name for name in SCENES})
	package["compress_textures"] = args.compress
	with open(manifest_path, "w", encoding="utf-8", newline="\n") as out:
		out.write(json.dumps(manifest, indent=4) + "\n")


if __name__ == "__main__":
	main()
