#pragma once
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_swapchain_interface.h>

#include <memory>

namespace engine::render {
	// render_init over a backend the caller made (a test's recording swapchain) instead of the one render/backend names.
	// render/validate still wraps it in the validation decorator. Base-only: not a module API, and named apart from render_init (check_sdk_base_only.py compares full names).
	SNK_API void render_init_with_backend(ds::app_data_storage& data, std::unique_ptr<rnd::driver::swapchain_interface> backend);
}
