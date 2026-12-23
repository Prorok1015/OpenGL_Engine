#pragma once
// A UI world without a layout system for the tests that draw ui_images (#1636): elements with the rects a layout would write,
// and a pipeline that draws them as ui.pipeline.desc does (#1624).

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
	inline constexpr const char* k_ui_pipeline = R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"ui","primitive":"draw","filter":{"queue":"all","sort":"hierarchy"},
			"shader":{"source":"shader_pass","shader_pass":"ui"},
			"state":{"blend":[{"src":"one","dst":"one_minus_src_alpha"}],"depth":{"test":false,"write":false},"polygon":"fill"},
			"targets":{"color":[{"name":"view.color","load":"clear","clear_value":[0.0,0.0,0.0,0.0]}]}}]})";

	inline void use_ui_pipeline(ds::app_data_storage& storage)
	{
		auto& rs = storage.require<res::resource_system>();
		const res::tag tag = res::tag::make("pipelines/__ui__.pipeline.desc");
		BOOST_REQUIRE(rs.store(tag, to_bytes(std::string{ k_ui_pipeline })));
		const auto handle = rs.require_sync<rnd::pipeline_desc>(tag);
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
