#include <snk/game/gs_package_assets.h>
#include <algorithm>

void gs::package_assets::add(const void* layer, std::string_view module, std::string_view tag)
{
	const bool known = std::ranges::any_of(m_declared, [&](const declared& d) { return d.layer == layer && d.asset.tag == tag; });
	if (!known) {
		m_declared.push_back({ layer, { std::string{ module }, std::string{ tag } } });
	}
}

void gs::package_assets::remove(const void* layer)
{
	std::erase_if(m_declared, [layer](const declared& d) { return d.layer == layer; });
}

std::vector<gs::package_assets::entry> gs::package_assets::all() const
{
	std::vector<entry> out;
	for (const declared& d : m_declared) {
		out.push_back(d.asset);
	}
	return out;
}
