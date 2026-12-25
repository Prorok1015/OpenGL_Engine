#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_shader_desc.h>
#include <boost/json/array.hpp>
#include <boost/json/value.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rnd { class shader_desc; }

namespace edt
{
	class data_document;

	// A sampler slot of a material (#1205): its place in `/samplers` (positional) and the name the window shows.
	struct texture_slot
	{
		std::size_t index = 0;
		std::string name{};
		// The material's shader declares the slot (#1461 PR 3); false: a texture of a slot the shader does not name.
		bool declared = true;
		// What the shader's sampler reads (#1553): the textures the slot offers follow it.
		rnd::sampler_type type = rnd::sampler_type::texture_2d;
	};

	// Diffuse, Specular, Normal: /samplers/0..2, the slots the scene shaders sample.
	std::span<const texture_slot> material_texture_slots();
	// The slots the window shows for a material of `shader` whose (merged) `/samplers` is `samplers` (#1461 PR 3), by index: the
	// shader's usable "samplers" (label, else name) when it declares any, else Diffuse/Specular/Normal; a slot the shader does
	// not declare but the material fills is a row "Slot N" with `declared` false, so its texture is never hidden.
	std::vector<texture_slot> material_texture_slots(const rnd::shader_desc* shader, const boost::json::value& samplers);

	// What a slot holds as the material has it (its parents merged).
	struct texture_slot_state
	{
		// The entry of `/samplers`: a res:// string, a {guid, path} reference, or null for an empty slot.
		boost::json::value value;
		// The path the entry names; empty for an empty slot.
		std::string text;
		// The file has no `/samplers` of its own: the slot is its parent's.
		bool inherited = false;
	};

	// `samplers` with `value` at `index` (null fills a gap before it), and without the empty slots at its end; a hole in the
	// middle stays null. Anything but an array counts as an empty list.
	boost::json::array with_slot(const boost::json::value& samplers, std::size_t index, boost::json::value value);

	// The `/sampler_uv_rects` of a material (#1623) after its slot `index` was emptied, which left `slots` samplers: the
	// rect of the slot is the whole texture again and none is left past the list, so a texture set there later does not
	// take the old one's. Without the whole-texture rects at the end; anything but an array counts as an empty list.
	boost::json::array uv_rects_after_clear(const boost::json::value& rects, std::size_t index, std::size_t slots);

	// Which slot thumbnails may ask for their texture: a texture whose load failed is not asked for again (each failed
	// texture_manager::require logs an error, and a thumbnail asks every frame) until the slot names another texture or the
	// asset list's revision moves (the file may have been fixed).
	class thumbnail_attempts
	{
	public:
		bool may_try(std::size_t slot, std::string_view tag, std::uint64_t revision) const;
		void fail(std::size_t slot, std::string_view tag, std::uint64_t revision);

	private:
		struct failure
		{
			std::string tag;
			std::uint64_t revision = 0;
		};
		std::map<std::size_t, failure> m_failed;
	};

	// The texture slots of a material_desc data document without ImGui (#1205): each change writes the whole `/samplers` list
	// (the field is one custom value) through data_document::edit, one record of the history labelled with the slot
	// ("Set Diffuse texture", "Clear Normal texture"). A list the parents have already is no own list: the edit drops it.
	// `/sampler_uv_rects` is parallel to the list: clearing a slot clears its rect in the same record, another texture
	// in a slot keeps it.
	// The engine's scene shaders read a map only where the material sets its define. When the shader tests it, a texture set
	// into Diffuse or Specular turns the define on and Clear turns it off, in the same record (#1441). Not for Normal: a mesh
	// without tangents has no normal at all under USE_NORMAL_MAP, so a person turns that one on.
	class texture_slot_model
	{
	public:
		// `shader_tests`: a stage of the material's shader tests the define; null: no define is touched.
		explicit texture_slot_model(data_document& document, std::function<bool(std::string_view define)> shader_tests = {})
			: m_document(document), m_shader_tests(std::move(shader_tests)) {}

		// The slots the window shows for this material when its shader is `shader` (null: none read): material_texture_slots over
		// the material's merged `/samplers`.
		std::vector<texture_slot> slots(const rnd::shader_desc* shader) const;
		texture_slot_state state(const texture_slot& slot) const;
		// Writes `value` (picker::reference_value of the texture desc) into the slot. False when nothing changed.
		bool set(const texture_slot& slot, boost::json::value value);
		// Empties the slot (null, or shorter when it is the last). False when nothing changed.
		bool clear(const texture_slot& slot);

	private:
		bool write(const texture_slot& slot, boost::json::value value, std::string label);

		data_document& m_document;
		std::function<bool(std::string_view define)> m_shader_tests;
	};
}
