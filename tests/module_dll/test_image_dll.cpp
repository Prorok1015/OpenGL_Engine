#include <snk/application/app_module_entry.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_module_layout_key.h>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

// A game module that makes pictures while it runs (#1825), loaded by gs_image_dll_tests.cpp: one still decodes when the test
// unloads it, the other comes from a task that has not finished then.

namespace {

// 1 x 1, RGBA.
constexpr std::uint8_t png[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41,
	0x54, 0x78, 0xda, 0x63, 0xf8, 0xdf, 0xe0, 0xf0, 0x1f, 0x00, 0x07, 0x00, 0x02, 0xbf, 0xf4, 0x89, 0xd5, 0xf2, 0x00, 0x00,
	0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };

class image_dll_module final : public gs::game_module
{
public:
	std::string_view name() const override { return "test_image_dll"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		auto* context = &data.require<gs::module_context>();
		if (!context->register_image("decoding.png", std::as_bytes(std::span{ png })).is_valid()) {
			throw std::runtime_error("the picture is refused");
		}
		// Registers whatever became of the task: the unload runs this continuation, and its picture must go too.
		context->run(ds::lane::compute, ds::task_desc{ .name = "test.generate" }, [](ds::task_context&) {})
			.then_main([context](ds::task_result<void>&) {
				const std::vector<std::uint8_t> pixel(4, std::uint8_t{ 255 });
				context->register_pixels("generated.png", pixel, { 1, 1 });
			});
	}
};

}

SNK_DECLARE_MODULE(image_dll_module)
