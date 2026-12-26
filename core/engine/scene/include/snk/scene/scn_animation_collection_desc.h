#pragma once
#include <snk/desc/desc_base.hpp>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <boost/json/value.hpp>

#include <string>
#include <string_view>
#include <vector>
#include <snk/common/snk_api.h>

namespace scn {

	// A clip of a model by the name it has there. The handle keeps the timeline loaded, so a change of clip does not wait
	// for a file. Without a valid tag nothing plays the clip: it has no .anim.desc (the import or the migration told why).
	struct animation_clip_ref {
		std::string name;
		res::res_handle<timeline_desc> timeline;
	};

	// On the root of a model, beside the timeline_player that plays the clips.
	struct animation_collection_component {
		std::vector<animation_clip_ref> clips;

		const animation_clip_ref* find(std::string_view clip_name) const
		{
			for (const animation_clip_ref& clip : clips) {
				if (clip.name == clip_name) return &clip;
			}
			return nullptr;
		}
	};

	class SNK_API animation_collection_desc : public desc::desc_base
	{
	public:
		static constexpr std::string_view __type = "animation_collection_desc";

		using base_type = desc::desc_base;

		animation_collection_desc() = default;
		~animation_collection_desc() = default;
		animation_collection_desc(const animation_collection_desc&) = default;
		animation_collection_desc(animation_collection_desc&&) = default;
		animation_collection_desc& operator=(const animation_collection_desc&) = default;
		animation_collection_desc& operator=(animation_collection_desc&&) = default;

		virtual void copy_to(desc_base& other) const override
		{
			copy_to_same(*this, other);
		}
		virtual void deserialize(desc::desc_system& desc_system, const json::object&) override;
		virtual void serialize(json::object&) const override;

		struct entry {
			animation_clip_ref clip;
			// The clip as version 1 held it, until the project step engine.anim_clips gives it a file. Kept so a save loses
			// nothing; nothing plays it.
			boost::json::value inline_clip;
		};
		std::vector<entry> clips;
	};

	// A model with clips plays the first of them in a loop, unless its node has a timeline_player of its own.
	SNK_API void assemble_animation_collection(entt::registry& reg, entt::entity e,
	                                   const animation_collection_desc& desc, std::string_view name);

} // namespace scn
