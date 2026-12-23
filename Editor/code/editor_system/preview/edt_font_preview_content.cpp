#include "edt_font_preview_content.h"
#include <snk/desc/desc_node_id.h>
#include <snk/scene/scn_text.h>
#include <boost/json/array.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_sample = "Съешь ещё этих мягких французских булок, да выпей чаю\nThe quick brown fox jumps over the lazy dog";
	constexpr double k_width = 3.0;
	constexpr double k_small = 0.13;
	constexpr double k_large = 0.22;
	// The large one is below: a wide font takes more lines, and the room under it is free.
	constexpr float k_small_top = 1.15f;
	constexpr float k_large_top = 0.3f;

	scn::prefab_desc::prefab_node sample(std::string_view name, const res::tag& font, double size, float top)
	{
		scn::prefab_desc::prefab_node node;
		node.name = std::string(name);
		node.node_id = desc::new_node_id();
		node.has_transform = true;
		node.position = { -0.5f * static_cast<float>(k_width), top, 0.f };
		scn::prefab_desc::prefab_comp_node text;
		text.type_name = std::string(scn::text_desc::__type);
		text.overrides["text"] = k_sample;
		text.overrides["font"] = std::string(font.view());
		text.overrides["size"] = size;
		text.overrides["box"] = json::array{ k_width, 0.0 };
		node.components["text"] = std::move(text);
		return node;
	}
}

edt::font_preview_content::font_preview_content(res::tag font)
	: m_font(std::move(font))
{
}

edt::preview_content::state edt::font_preview_content::update()
{
	if (!m_font.is_valid()) return state::none;
	return std::exchange(m_recolored, false) ? state::changed : state::unchanged;
}

void edt::font_preview_content::set_color(const glm::vec4& color)
{
	if (color == m_color) return;
	m_color = color;
	m_recolored = true;
}

void edt::font_preview_content::build(scn::prefab_desc::prefab_node& root)
{
	root.name = "font";
	root.children.push_back(sample("small", m_font, k_small, k_small_top));
	root.children.push_back(sample("large", m_font, k_large, k_large_top));
	refresh(root);
}

void edt::font_preview_content::refresh(scn::prefab_desc::prefab_node& root)
{
	for (scn::prefab_desc::prefab_node& node : root.children) {
		node.components["text"].overrides["color"] = json::array{ m_color.r, m_color.g, m_color.b, m_color.a };
	}
}

edt::preview_framing edt::font_preview_content::framing() const
{
	return { .distance = 2.2f, .pitch_degrees = 0.f };
}
