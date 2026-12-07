#pragma once
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/res_system.h>

namespace desc { class desc_system; }

namespace rnd
{
	// The tag a pass `__parent` loads: `engine://<rel>` is served as `res://<rel>` when engine:// is not mounted.
	::res::tag resolve_pass_tag(const ::res::resource_system& resources, const ::res::tag& tag);

	// Loads *.pass.desc resources with root `__parent` dependency resolution and refuses a field the pass_desc schema
	// does not have or a value that does not fit it.
	class pass_desc_adapter final : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<rnd::pass_desc>({ "desc" });

		pass_desc_adapter(::res::resource_system& res_system, ::desc::desc_system& desc_system);

		std::vector<::res::res_dep> collect_dependencies(const ::res::tag& tag,
			const std::vector<std::byte>& raw_data) const override;
		using core::res::adapter_interface::deserialize;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
			const ::res::res_deps& deps) const override;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag,
			const std::vector<std::byte>& raw_data) const override;
		std::vector<std::byte> serialize(const ::res::tag& tag,
			const std::shared_ptr<::res::resource_entry>& resource) const override;

	private:
		::res::resource_system& m_resources;
		::desc::desc_system& m_desc_system;
		core::desc::desc_adapter_t m_descs;
	};

	// Loads *.pipeline.desc resources. Every `/passes/N/__parent` is a dependency (a pass file loads its own parent, so an
	// edit anywhere in the chain reloads the pipeline); a chain that comes back to itself fails at that link. The load
	// checks the file (check_pipeline_json), then compiles it once (compile_pipeline) and fails on any problem.
	class pipeline_desc_adapter final : public core::res::adapter_interface
	{
	public:
		static inline auto INFO = ::res::adapter_info::make<rnd::pipeline_desc>({ "desc" });

		pipeline_desc_adapter(::res::resource_system& res_system, ::desc::desc_system& desc_system);

		std::vector<::res::res_dep> collect_dependencies(const ::res::tag& tag,
			const std::vector<std::byte>& raw_data) const override;
		using core::res::adapter_interface::deserialize;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag, const std::vector<std::byte>& raw_data,
			const ::res::res_deps& deps) const override;
		std::shared_ptr<::res::resource_entry> deserialize(const ::res::tag& tag,
			const std::vector<std::byte>& raw_data) const override;
		std::vector<std::byte> serialize(const ::res::tag& tag,
			const std::shared_ptr<::res::resource_entry>& resource) const override;

	private:
		::res::resource_system& m_resources;
		::desc::desc_system& m_desc_system;
		core::desc::desc_adapter_t m_descs;
	};
}
