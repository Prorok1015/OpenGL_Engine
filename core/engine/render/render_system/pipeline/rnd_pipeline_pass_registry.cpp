#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/rnd_pass_desc.h>

#include <boost/json.hpp>

#include <algorithm>
#include <exception>
#include <format>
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
	return insert(std::move(type), true);
}

rnd::pass_type_registration rnd::pipeline_pass_registry::add_engine_type(std::shared_ptr<pipeline_pass_type> type)
{
	return insert(std::move(type), false);
}

rnd::pass_type_registration rnd::pipeline_pass_registry::insert(std::shared_ptr<pipeline_pass_type> type, bool of_module)
{
	ASSERT_MSG(type, "pipeline_pass_registry: no type");
	if (!type) {
		return {};
	}
	registered added;
	// Only the text leaves the handlers: the type of the exception may be the module's.
	std::string why;
	try {
		const running_scope asking(*this);
		added.name = type->name();
		if (is_module_pass_type(added.name) != of_module) {
			why = of_module ? "the name of a module's pass type has a dot, as 'game.outline'" : "the name of an engine's pass type has no dot";
		} else if (find_registered(added.name)) {
			why = "the name is taken";
		} else if (const std::string_view schema = type->params_schema(); !schema.empty()) {
			added.params = desc::parse_type_schema(boost::json::parse(schema).as_object());
		}
	} catch (const std::exception& error) {
		why = std::format("its name() or params_schema() is not usable: {}", error.what());
	} catch (...) {
		why = "its name() or params_schema() threw";
	}
	if (!why.empty()) {
		egLOG_ERROR("render", "pass type '{}' is not registered: {}", added.name, why);
		return {};
	}
	added.type = std::move(type);
	m_types.push_back(std::move(added));
	++m_generation;
	return pass_type_registration(*this, m_types.back().name);
}

const rnd::pipeline_pass_registry::registered* rnd::pipeline_pass_registry::find_registered(std::string_view name) const
{
	const auto it = std::ranges::find(m_types, name, &registered::name);
	return it == m_types.end() ? nullptr : &*it;
}

const rnd::pipeline_pass_type* rnd::pipeline_pass_registry::find(std::string_view name) const
{
	const registered* known = find_registered(name);
	return known ? known->type.get() : nullptr;
}

const desc::type_schema* rnd::pipeline_pass_registry::params_of(std::string_view name) const
{
	const registered* known = find_registered(name);
	return known && known->params ? &*known->params : nullptr;
}

std::vector<std::string> rnd::pipeline_pass_registry::names() const
{
	std::vector<std::string> out;
	out.reserve(m_types.size());
	for (const registered& known : m_types) {
		out.push_back(known.name);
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
	std::erase_if(m_types, [&](const registered& known) { return known.name == name; });
	++m_generation;
}
