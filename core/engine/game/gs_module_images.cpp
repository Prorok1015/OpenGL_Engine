#include "gs_module_images.h"
#include <snk/common/logger/engine_log.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/scene/level/scn_context_set.h>
#include <format>
#include <utility>

namespace {

	// '%' never comes out of encoded() before anything but 25, 2f, 3a, 3f or 5c, so no set has this name.
	constexpr std::string_view layer_folder = "%module";

	// A set's name as one folder: a preview's holds a whole tag. Two names never give the same folder.
	std::string encoded(std::string_view name)
	{
		std::string out;
		out.reserve(name.size());
		for (const char c : name) {
			switch (c) {
			case '%': out += "%25"; break;
			case '/': out += "%2f"; break;
			case ':': out += "%3a"; break;
			case '?': out += "%3f"; break;
			case '\\': out += "%5c"; break;
			default: out += c;
			}
		}
		return out;
	}

	// The refused name may hold control characters: they stay out of the log.
	std::string printable(std::string_view name)
	{
		std::string out{ name.substr(0, res::max_sanitized_part_length) };
		for (char& c : out) {
			if (res::has_control_chars({ &c, 1 })) c = '?';
		}
		return out;
	}

}

std::string gs::module_images::name_problem(std::string_view name)
{
	if (name.size() > res::max_sanitized_path_length) return std::format("longer than {} bytes", res::max_sanitized_path_length);
	// A tag turns '\' into '/', which would get past the check of "..", and '?' starts a smaller variant (#1611).
	if (name.find_first_of("\\?") != std::string_view::npos) return "a name cannot hold '\\' or '?'";
	return res::portable_path_problem(name);
}

// Kept by a set until its level goes: then the images registered for it are released.
struct gs::module_images::set_end
{
	explicit set_end(std::weak_ptr<module_images> owner) : images(std::move(owner)) {}
	set_end(const set_end&) = delete;
	set_end& operator=(const set_end&) = delete;
	~set_end()
	{
		if (const auto alive = images.lock()) alive->release_of(this);
	}

	std::weak_ptr<module_images> images;
};

gs::module_images::module_images(rnd::texture_manager& textures, std::string_view module)
	: m_textures(textures), m_prefix(std::format("memory://runtime/{}/", module))
{
}

gs::module_images::~module_images() = default;

res::tag gs::module_images::tag_for(const scn::context_set* set, std::string_view name) const
{
	if (const std::string why = name_problem(name); !why.empty()) {
		egLOG_ERROR("render/texture", "the module's image '{}' is not registered: {}", printable(name), why);
		return {};
	}
	return res::tag{ std::format("{}{}/{}", m_prefix, set ? encoded(set->name()) : std::string{ layer_folder }, name) };
}

void gs::module_images::add(const std::shared_ptr<module_images>& self, const res::tag& image, scn::context_set* set)
{
	std::shared_ptr<set_end> owner;
	if (set) {
		std::erase_if(m_sets, [](const auto& entry) { return entry.second.expired(); });
		owner = m_sets[set].lock();
		if (!owner) {
			owner = std::make_shared<set_end>(self);
			m_sets[set] = owner;
			set->keep_until_clear(owner);
		}
	}
	m_images.insert_or_assign(image.string(), owner.get());
}

bool gs::module_images::has_room_for(const res::tag& image) const
{
	if (m_images.size() < max_images || contains(image)) {
		return true;
	}
	egLOG_ERROR("render/texture", "the module's image '{}' is not registered: the module has {} already; name a place, not a request, "
		"or release some", image.view(), max_images);
	return false;
}

bool gs::module_images::release(const res::tag& image)
{
	const auto found = m_images.find(image.view());
	if (found == m_images.end()) {
		return false;
	}
	m_images.erase(found);
	return m_textures.release(image);
}

void gs::module_images::close()
{
	m_closed = true;
	for (const auto& [image, owner] : std::exchange(m_images, {})) {
		m_textures.release(res::tag{ image });
	}
}

void gs::module_images::release_of(const set_end* owner)
{
	std::erase_if(m_images, [&](const auto& entry) {
		if (entry.second != owner) return false;
		m_textures.release(res::tag{ entry.first });
		return true;
	});
}
