#include "gck_texture_plan.h"
#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_texture = "texture_2d_desc";
	constexpr std::string_view k_material = "material_desc";
	constexpr std::string_view k_shader = "shader_desc";
	constexpr std::array<std::string_view, 3> k_pictures{ "png", "jpg", "jpeg" };
	constexpr int k_max_parents = 16;

	using resolver = std::function<std::optional<std::size_t>(const json::value&)>;

	class texture_planner
	{
	public:
		texture_planner(const std::vector<gck::planned_file>& files, const resolver& resolve) : m_files(files), m_resolve(resolve), m_users(files.size())
		{
			for (std::size_t i = 0; i < files.size(); ++i) {
				for (const std::size_t on : files[i].dependencies) m_users[on].push_back(i);
			}
		}

		std::map<std::size_t, img::block_format> plan()
		{
			for (const gck::planned_file& file : m_files) {
				if (file.type == k_material) see_material(*file.document.if_object());
			}
			const bool misread = a_foreign_shader_misreads();
			std::map<std::size_t, std::vector<std::size_t>> textures_of;
			for (std::size_t i = 0; i < m_files.size(); ++i) {
				if (m_files[i].type != k_texture) continue;
				if (const auto picture = picture_of(*m_files[i].document.if_object())) textures_of[*picture].push_back(i);
			}
			std::map<std::size_t, img::block_format> out;
			for (const auto& [picture, textures] : textures_of) {
				if (!may_change(picture) || std::ranges::any_of(textures, [this](std::size_t i) { return is_nearest(i); })) continue;
				const bool normals = !misread && std::ranges::all_of(textures, [this](std::size_t i) { return is_normal_map(i); });
				out.emplace(picture, normals ? img::block_format::bc5 : img::block_format::bc7);
			}
			return out;
		}

	private:
		// The first object of the __parent chain of `start`, itself included, for which `found` is true.
		template<class Found>
		const json::object* in_chain(const json::object& start, Found&& found) const
		{
			const json::object* at = &start;
			for (int depth = 0; at && depth < k_max_parents; ++depth) {
				if (found(*at)) return at;
				const json::value* parent = at->if_contains("__parent");
				const auto file = parent ? m_resolve(*parent) : std::nullopt;
				at = file ? m_files[*file].document.if_object() : nullptr;
			}
			return nullptr;
		}

		const json::value* field(const json::object& start, std::string_view key) const
		{
			const auto has = [key](const json::object& object) {
				const json::value* value = object.if_contains(key);
				return value && !value->is_null();
			};
			const json::object* holder = in_chain(start, has);
			return holder ? holder->if_contains(key) : nullptr;
		}

		std::optional<std::size_t> picture_of(const json::object& texture) const
		{
			const auto has = [](const json::object& object, std::string_view key) {
				const json::value* value = object.if_contains(key);
				return value && !value->is_null();
			};
			const json::object* holder = in_chain(texture, [&](const json::object& object) { return has(object, "data") || has(object, "pixels"); });
			return holder && has(*holder, "data") ? m_resolve(holder->at("data")) : std::nullopt;
		}

		bool is_nearest(std::size_t texture) const
		{
			const auto filter = [](const json::object& object) -> const json::value* {
				const json::value* header = object.if_contains("header");
				return header && header->is_object() ? header->get_object().if_contains("mag") : nullptr;
			};
			const json::object* holder = in_chain(*m_files[texture].document.if_object(), [&](const json::object& object) { return filter(object) != nullptr; });
			return holder && *filter(*holder) == "nearest";
		}

		bool may_change(std::size_t picture) const
		{
			const gck::planned_file& file = m_files[picture];
			return !file.asked_by_code && std::ranges::find(k_pictures, file.type) != k_pictures.end()
				&& std::ranges::all_of(m_users[picture], [this](std::size_t user) { return m_files[user].type == k_texture; });
		}

		bool is_normal_map(std::size_t texture) const
		{
			const auto known = [this](std::size_t user) { return m_files[user].type == k_material || m_files[user].type == k_texture; };
			return m_normal.contains(texture) && !m_other.contains(texture) && !m_files[texture].asked_by_code
				&& std::ranges::all_of(m_users[texture], known);
		}

		// Which slots of `shader` take a normal map.
		bool is_normal_slot(std::size_t shader, std::size_t slot) const
		{
			const json::object* desc = m_files[shader].document.if_object();
			const json::value* samplers = desc ? field(*desc, "samplers") : nullptr;
			if (!samplers || !samplers->is_array()) return false;
			return std::ranges::any_of(samplers->get_array(), [slot](const json::value& entry) {
				const json::object* sampler = entry.if_object();
				const json::value* number = sampler ? sampler->if_contains("slot") : nullptr;
				const json::value* type = sampler ? sampler->if_contains("type") : nullptr;
				return number && type && *number == slot && *type == "normal";
			});
		}

		// Every texture a material draws with, the inherited ones too, is read by the shader it ends up with.
		void see_material(const json::object& material)
		{
			const json::value* named = field(material, "shader");
			const std::optional<std::size_t> shader = named ? m_resolve(*named) : std::nullopt;
			const json::value* samplers = field(material, "samplers");
			if (!samplers || !samplers->is_array()) return;
			const json::array& slots = samplers->get_array();
			for (std::size_t slot = 0; slot < slots.size(); ++slot) {
				const std::optional<std::size_t> texture = m_resolve(slots[slot]);
				if (!texture) continue;
				const bool normal = shader && is_normal_slot(*shader, slot);
				(normal ? m_normal : m_other).insert(*texture);
				if (normal) m_normal_slots.insert(slot);
			}
		}

		// Whether `shader` could read a normal map of some material without snkNormal: it says nothing of its slots, or that a slot
		// the normal maps lie in is something else.
		bool misreads_normals(std::size_t shader) const
		{
			const json::object* desc = m_files[shader].document.if_object();
			const json::value* samplers = desc ? field(*desc, "samplers") : nullptr;
			if (!samplers || !samplers->is_array()) return true;
			return std::ranges::any_of(samplers->get_array(), [&](const json::value& entry) {
				const json::object* sampler = entry.if_object();
				const json::value* number = sampler ? sampler->if_contains("slot") : nullptr;
				return std::ranges::any_of(m_normal_slots, [&](std::size_t slot) { return number && *number == slot && !is_normal_slot(shader, slot); });
			});
		}

		// A level or a prefab may put another shader on a material, and code on any: of which one is not looked at.
		bool a_foreign_shader_misreads() const
		{
			for (const gck::planned_file& file : m_files) {
				if (file.type == k_material) continue;
				for (const std::size_t on : file.dependencies) {
					if (file.type != k_shader && m_files[on].type == k_shader && misreads_normals(on)) return true;
				}
			}
			for (std::size_t i = 0; i < m_files.size(); ++i) {
				if (m_files[i].type == k_shader && m_files[i].asked_by_code && misreads_normals(i)) return true;
			}
			return false;
		}

		const std::vector<gck::planned_file>& m_files;
		const resolver& m_resolve;
		std::vector<std::vector<std::size_t>> m_users;
		std::set<std::size_t> m_normal;
		std::set<std::size_t> m_other;
		std::set<std::size_t> m_normal_slots;
	};
}

std::map<std::size_t, img::block_format> gck::plan_textures(const std::vector<planned_file>& files,
	const std::function<std::optional<std::size_t>(const json::value& reference)>& resolve)
{
	return texture_planner{ files, resolve }.plan();
}
