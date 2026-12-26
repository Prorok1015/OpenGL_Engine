#pragma once
#include <snk/audio/aud_sound_resource.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/res_system.h>

namespace aud
{
	class clip_adapter final : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<clip_resource>({ "wav", "ogg" });

		using core::res::adapter_interface::deserialize;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const override;
		std::vector<std::byte> serialize(const ::res::tag& tag, const std::shared_ptr<::res::resource_entry>& resource) const override;
	};

	// `require<aud::sound_resource>(tag)` for a `*.sound.desc` (the adapter key is the type and the last extension, "desc").
	class sound_desc_adapter final : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<sound_resource>({ "desc" });

		sound_desc_adapter(::res::resource_system& resources, ::desc::desc_system& descs);

		// The parent of the desc and the sound files.
		std::vector<::res::res_dep> collect_dependencies(const ::res::tag& tag, const std::vector<std::byte>& raw_data) const override;
		using core::res::adapter_interface::deserialize;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
			const ::res::res_deps& deps) const override;
		// Throws std::runtime_error: the editor writes the desc, never a sound_resource.
		std::vector<std::byte> serialize(const ::res::tag& tag, const std::shared_ptr<::res::resource_entry>& resource) const override;

	private:
		::res::resource_system& m_resources;
		::desc::desc_system& m_desc_system;
		core::desc::desc_adapter_t m_descs;
	};
}
