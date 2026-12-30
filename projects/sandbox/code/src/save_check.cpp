#include "save_check.h"

#include <snk/common/logger/engine_log.h>
#include <snk/game/gs_saves.h>
#include <snk/input/inp_action_state.h>
#include <entt/entity/registry.hpp>

#include <cstdint>

namespace
{
	constexpr const char* k_slot = "save_check";
	constexpr std::uint32_t k_format = 1;

	class save_check final : public ecs::system_interface
	{
	public:
		explicit save_check(gs::saves* saves) : m_saves(saves) {}

		void update(entt::registry& reg)
		{
			if (!m_asked) {
				m_asked = true;
				m_load = m_saves->load(k_slot);
			}
			if (m_load.valid()) take_load();
			if (m_save.valid()) take_answer();
			const auto* keys = reg.ctx().find<inp::action_state>();
			if (keys && keys->pressed("Jump") && !m_load.valid() && !m_save.valid()) {
				++m_number;
				m_save = m_saves->save(k_slot, &m_number, sizeof(m_number), k_format);
			}
		}

	private:
		void take_load()
		{
			gs::load_outcome loaded;
			if (!m_saves->poll_load(m_load, loaded)) return;
			if (loaded.size == sizeof(m_number)) m_saves->take_loaded(m_load, &m_number, sizeof(m_number));
			else if (loaded.size > 0) m_saves->drop(m_load);
			m_load = {};
			egLOG_INFO("sandbox", "save_check: loaded {}", m_number);
		}

		void take_answer()
		{
			gs::save_outcome saved;
			if (!m_saves->poll_save(m_save, saved)) return;
			m_save = {};
			if (saved.status == gs::save_state::ok) egLOG_INFO("sandbox", "save_check: saved {}", m_number);
			else egLOG_INFO("sandbox", "save_check: {} is not saved: {}", m_number, saved.error);
		}

		gs::saves* m_saves;
		gs::save_ticket m_load;
		gs::save_ticket m_save;
		std::uint32_t m_number = 0;
		bool m_asked = false;
	};
}

void sandbox::register_save_check_system(ecs::system_factory& systems, gs::saves& saves)
{
	systems.register_system<&save_check::update, save_check>(k_save_check_system, {}, &saves);
}
