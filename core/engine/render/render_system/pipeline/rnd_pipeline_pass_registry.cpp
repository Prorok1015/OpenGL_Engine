#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/common/engine_assert.h>

#include <algorithm>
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
	m_types.push_back(std::move(type));
	return pass_type_registration(*this, std::move(name));
}

const rnd::pipeline_pass_type* rnd::pipeline_pass_registry::find(std::string_view name) const
{
	const auto it = std::ranges::find_if(m_types, [&](const auto& type) { return type->name() == name; });
	return it == m_types.end() ? nullptr : it->get();
}

std::vector<std::string_view> rnd::pipeline_pass_registry::names() const
{
	std::vector<std::string_view> out;
	out.reserve(m_types.size());
	for (const auto& type : m_types) {
		out.push_back(type->name());
	}
	return out;
}

void rnd::pipeline_pass_registry::remove(std::string_view name)
{
	std::erase_if(m_types, [&](const auto& type) { return type->name() == name; });
}
