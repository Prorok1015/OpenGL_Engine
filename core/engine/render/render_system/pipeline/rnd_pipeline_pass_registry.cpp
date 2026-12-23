#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>

#include <boost/json.hpp>

#include <algorithm>
#include <exception>
#include <utility>

rnd::pass_type_registration::pass_type_registration(pipeline_pass_registry& registry, std::string name)
	: m_registry(&registry)
	, m_name(std::move(name))
{
}

rnd::pass_type_registration::pass_type_registration(pass_type_registration&& other) noexcept
	: m_registry(std::exchange(other.m_registry, nullptr))
	, m_name(std::move(other.m_name))
{
}

rnd::pass_type_registration& rnd::pass_type_registration::operator=(pass_type_registration&& other) noexcept
{
	if (this != &other) {
		reset();
		m_registry = std::exchange(other.m_registry, nullptr);
		m_name = std::move(other.m_name);
	}
	return *this;
}

rnd::pass_type_registration::~pass_type_registration()
{
	reset();
}

void rnd::pass_type_registration::reset()
{
	if (m_registry) {
		m_registry->remove(m_name);
		m_registry = nullptr;
	}
	m_name.clear();
}

rnd::pipeline_pass_registry::pipeline_pass_registry() = default;

rnd::pipeline_pass_registry::~pipeline_pass_registry() = default;

rnd::pass_type_registration rnd::pipeline_pass_registry::add(std::shared_ptr<pipeline_pass_type> type)
{
	ASSERT_MSG(type, "pipeline_pass_registry::add: no type");
	if (!type || find(type->name())) {
		return {};
	}
	std::string name{ type->name() };
	registered added;
	if (const std::string_view schema = type->params_schema(); !schema.empty()) {
		try {
			added.params = desc::parse_type_schema(boost::json::parse(schema).as_object());
		} catch (const std::exception& error) {
			egLOG_ERROR("render", "pass type '{}' is not registered, its params_schema() is no schema: {}", name, error.what());
			return {};
		}
	}
	added.type = std::move(type);
	m_types.push_back(std::move(added));
	++m_generation;
	return pass_type_registration(*this, std::move(name));
}

const rnd::pipeline_pass_type* rnd::pipeline_pass_registry::find(std::string_view name) const
{
	const auto it = std::ranges::find_if(m_types, [&](const registered& known) { return known.type->name() == name; });
	return it == m_types.end() ? nullptr : it->type.get();
}

const desc::type_schema* rnd::pipeline_pass_registry::params_of(std::string_view name) const
{
	const auto it = std::ranges::find_if(m_types, [&](const registered& known) { return known.type->name() == name; });
	return it == m_types.end() || !it->params ? nullptr : &*it->params;
}

std::vector<std::string_view> rnd::pipeline_pass_registry::names() const
{
	std::vector<std::string_view> out;
	out.reserve(m_types.size());
	for (const registered& known : m_types) {
		out.push_back(known.type->name());
	}
	return out;
}

void rnd::pipeline_pass_registry::remove(std::string_view name)
{
	if (!find(name)) {
		return;
	}
	if (m_before_remove) {
		m_before_remove(name);
	}
	std::erase_if(m_types, [&](const registered& known) { return known.type->name() == name; });
	++m_generation;
}
