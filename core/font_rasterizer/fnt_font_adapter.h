#pragma once
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/res_system.h>
#include <snk/model_codec/res_tag.h>

namespace desc { class desc_system; }

namespace fnt
{
	// `require<rnd::font_resource>(tag)` for a `*.font.desc` (the adapter key is the type and the last extension, "desc").
	class font_desc_adapter : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<rnd::font_resource>({ "desc" });

		font_desc_adapter(::res::resource_system& resources, ::desc::desc_system& descs);

		// The parent of the desc, and the .ttf: a change of either loads the font again.
		std::vector<::res::res_dep> collect_dependencies(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const override;
		using core::res::adapter_interface::deserialize;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
			const ::res::res_deps& deps) const override;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const override;
		// Throws std::runtime_error: a font is written as its font.desc by the editor, never from a font_resource.
		std::vector<std::byte> serialize(const ::res::tag& tag, const std::shared_ptr<::res::resource_entry>& resource) const override;

	private:
		::res::resource_system& m_resources;
		core::desc::desc_adapter_t m_descs;
	};
}
