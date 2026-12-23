#pragma once
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace rnd { class texture_manager; }
namespace scn { class context_set; }

namespace gs
{
	// The runtime images a game module registered (#1825) and what each one ends with: the level of a set of its layer or the layer.
	// Main thread only.
	class module_images
	{
	public:
		static constexpr std::size_t max_images = 4096;

		// Why `name` cannot be a part of an image's tag (of a module or of an image), or empty.
		static std::string name_problem(std::string_view name);

		module_images(rnd::texture_manager& textures, std::string_view module);
		~module_images();
		module_images(const module_images&) = delete;
		module_images& operator=(const module_images&) = delete;

		// Where `name` registered for `set` goes (null: for the layer); an empty tag, logged, for a bad name.
		res::tag tag_for(const scn::context_set* set, std::string_view name) const;
		void add(const std::shared_ptr<module_images>& self, const res::tag& image, scn::context_set* set);
		bool contains(const res::tag& image) const { return m_images.contains(image.view()); }
		// False, logged, for one name too many; a registered one is always taken again.
		bool has_room_for(const res::tag& image) const;
		bool release(const res::tag& image);
		// Releases every image and takes no more.
		void close();
		bool closed() const { return m_closed; }
		rnd::texture_manager& textures() const { return m_textures; }

	private:
		struct set_end;
		void release_of(const set_end* owner);

		rnd::texture_manager& m_textures;
		std::string m_prefix;
		// By tag; null: the layer's.
		std::map<std::string, const set_end*, std::less<>> m_images;
		std::map<const scn::context_set*, std::weak_ptr<set_end>> m_sets;
		bool m_closed = false;
	};
}
