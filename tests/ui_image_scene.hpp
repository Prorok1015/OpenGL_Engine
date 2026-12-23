#pragma once
// A UI world without a layout system for the tests that draw ui_images (#1636): elements with the rects a layout would write,
// and the engine's ui.pipeline.desc for every view (#1624).

#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/desc/desc_system.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace test_util
{
	inline void use_ui_pipeline(ds::app_data_storage& storage)
	{
		auto& rs = storage.require<res::resource_system>();
		const auto handle = rs.require_sync<rnd::pipeline_desc>(rs.engine_file("pipelines/ui.pipeline.desc"));
		BOOST_REQUIRE(handle.get_sync());
		const rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, storage.require<desc::desc_system>(), handle);
		BOOST_REQUIRE(pipeline.ok());
		BOOST_REQUIRE(storage.require<rnd::render_system>().set_pipeline(pipeline).empty());
	}

	class ui_elements
	{
	public:
		explicit ui_elements(entt::registry& reg) : m_reg(reg), m_root(reg.create())
		{
			reg.emplace<scn::world_root_component>(m_root);
			reg.emplace<scn::children_component>(m_root);
		}

		// Over `rect` {left, top, right, bottom}; the last child of `parent`, of the root without one.
		entt::entity add(const glm::vec4& rect, scn::ui_image image, std::optional<scn::ui_clip_rect> clip = {}, entt::entity parent = entt::null)
		{
			const entt::entity e = m_reg.create();
			m_reg.emplace<scn::children_component>(e);
			m_reg.get<scn::children_component>(parent == entt::null ? m_root : parent).children.push_back(e);
			m_reg.emplace<scn::ui_rect>(e, scn::ui_rect{ { rect.x, rect.y }, { rect.z, rect.w } });
			m_reg.emplace<scn::ui_image>(e, std::move(image));
			if (clip) m_reg.emplace<scn::ui_clip_rect>(e, *clip);
			return e;
		}

	private:
		entt::registry& m_reg;
		entt::entity m_root;
	};
}
