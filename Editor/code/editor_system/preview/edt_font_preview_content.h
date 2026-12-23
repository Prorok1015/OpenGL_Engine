#pragma once
#include "edt_preview_stage.h"
#include <snk/model_codec/res_tag.h>
#include <glm/vec4.hpp>

namespace edt
{
	// The samples of a font (#1658, EPIC-68 section 4.10): a Russian and an English pangram at two sizes, facing the camera. They name
	// the font's file, so they show it as saved, and a reload of the file reaches them as it reaches any text.
	class font_preview_content final : public preview_content
	{
	public:
		explicit font_preview_content(res::tag font);

		// The samples lie over the window's own background, so they take its text colour.
		void set_color(const glm::vec4& color);

		state update() override;
		void build(scn::prefab_desc::prefab_node& root) override;
		void refresh(scn::prefab_desc::prefab_node& root) override;
		void release() override {}
		preview_framing framing() const override;

	private:
		res::tag m_font;
		glm::vec4 m_color{ 1.f };
		bool m_recolored = false;
	};
}
