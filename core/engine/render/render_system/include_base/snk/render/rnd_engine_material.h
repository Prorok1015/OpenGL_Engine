#pragma once
#include <snk/resource/res_system.h>

#include <memory>

namespace rnd
{
	class material_desc;

	// A material the engine draws with, from a file it names itself (res::resource_system::engine_file). A handle does not
	// follow its file: a change asks again, and the last one that loaded draws until the new one has. One thread.
	class engine_material
	{
	public:
		engine_material(res::resource_system& resources, res::tag file);
		~engine_material();
		engine_material(const engine_material&) = delete;
		engine_material& operator=(const engine_material&) = delete;

		// Asked for on the first call; null until loaded.
		std::shared_ptr<material_desc> get();
		// Whether get() may give another one later: the file is being read.
		bool is_loading() const { return m_next.is_valid() && !m_next.is_ready() && !m_next.has_error(); }

	private:
		res::resource_system& m_resources;
		res::tag m_file;
		res::res_handle<material_desc> m_current;
		res::res_handle<material_desc> m_next;
		bool m_wanted = true;
	};
}
