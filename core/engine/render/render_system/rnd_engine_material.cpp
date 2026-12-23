#include <snk/render/rnd_engine_material.h>
#include <snk/render/rnd_material_desc.h>

#include <utility>

rnd::engine_material::engine_material(res::resource_system& resources, res::tag file)
	: m_resources(resources)
	, m_file(std::move(file))
{
	m_resources.watch(m_file, this, [this](const res::tag&) { m_wanted = true; });
}

rnd::engine_material::~engine_material()
{
	m_resources.unwatch(m_file, this);
}

std::shared_ptr<rnd::material_desc> rnd::engine_material::get()
{
	if (m_wanted) {
		m_wanted = false;
		m_next = m_resources.require<material_desc>(m_file);
	}
	if (m_next.is_valid() && (m_next.is_ready() || m_next.has_error())) {
		if (m_next.is_ready()) {
			m_current = m_next;
		}
		m_next = {};
	}
	return m_current.get();
}
