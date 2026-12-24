#pragma once
#include <snk/common/snk_api.h>
#include <string>
#include <string_view>
#include <vector>

// Base only (include_base/, not installed in the SDK).
namespace gs {
	// The assets the loaded game modules declared with module_context::package_asset (EPIC-71 section 4), for the cook. Main
	// thread only, like the loading of modules.
	class SNK_API package_assets {
	public:
		struct entry {
			std::string module;
			// A res:// file, or a folder when it ends with '/'.
			std::string tag;
		};

		// `layer`: whose loading declares it; two layers of one module exist for a moment while it is reloaded.
		void add(const void* layer, std::string_view module, std::string_view tag);
		void remove(const void* layer);
		std::vector<entry> all() const;

	private:
		struct declared {
			const void* layer = nullptr;
			entry asset;
		};
		std::vector<declared> m_declared;
	};
}
