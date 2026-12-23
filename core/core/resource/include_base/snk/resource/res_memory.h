#pragma once
#include <snk/common/snk_api.h>
#include <snk/resource/res_system.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace ds { class memory_rows; }

namespace res
{
	struct resource_size
	{
		// The row it goes into; a literal.
		std::string_view what;
		std::uint64_t bytes = 0;
		// Another resource it keeps alive, counted once however many hold it; null: none.
		std::shared_ptr<const resource_entry> part{};
	};

	// How large a loaded resource is, by its type (#1816). The types of the resource system are known; a component above it adds
	// a function for its own. Main thread only.
	class SNK_API resource_sizes
	{
	public:
		// No value: not a type it knows. A plain function: the engine's code outlives every registry.
		using size_fn = std::optional<resource_size> (*)(const resource_entry&);

		resource_sizes();
		void add(size_fn size);
		std::optional<resource_size> of(const resource_entry& resource) const;

	private:
		std::vector<size_fn> m_known;
	};

	// The rows of the loaded resources in `blocks`, each counted once; those of a type nobody knows the size of have no bytes. The
	// displaced ones are a row of their own. Main thread.
	SNK_API void report_memory(const resource_system::live_blocks& blocks, const resource_sizes& sizes, ds::memory_rows& rows);
	// Of `resources` and its layers. The cache lock is held just to copy the list.
	SNK_API void report_memory(resource_system& resources, const resource_sizes& sizes, ds::memory_rows& rows);
}
