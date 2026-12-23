#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/registry.hpp>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace rnd { class texture_manager; }

namespace scn
{
	class context_manager;
}

namespace scn::detail
{
	// The textures of the embedded worlds (#1785). Every instance of a prefab names the same memory:// target, so each embedded
	// world draws into one of its own: memory://__world/<number>/<the name in the file>. The components keep the tag of the file.
	// The number is the world's while it lives, then another's: a texture slot is never given back, and there are only as many as
	// worlds at once. A target the host gave (scn::window_camera, scn::tool_camera) stays as it is: the host finds it by its tag.
	class SNK_API own_targets
	{
	public:
		static constexpr std::string_view folder = "__world/";

		// Once a frame, before of(): names the targets of the living worlds, drawn or not, and drops the textures nothing names.
		void update(context_manager& contexts, rnd::texture_manager& textures);

		// Where the camera draws when its component says `target`. Good until the next update().
		const res::tag& of(const entt::registry& world, entt::entity camera, const res::tag& target) const;

	private:
		struct entry
		{
			res::tag in_file;
			res::tag own;
			bool named = true;
		};
		struct slot
		{
			std::vector<entry> targets;
			bool taken = false;
			bool alive = false;
		};

		std::uint32_t number_of(entt::registry& world);
		std::optional<std::uint32_t> known_number(const entt::registry& world) const;
		void name(std::uint32_t number, const res::tag& target);

		std::vector<slot> m_slots;
	};

	// Whether a file names a target only own_targets gives.
	bool is_own_target(const res::tag& target);
}
