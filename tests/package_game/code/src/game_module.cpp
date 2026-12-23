#include <snk/application/app_loop_service_interface.h>
#include <snk/application/app_module_entry.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/desc/desc_system.h>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_game_module.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_time.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

// The game tools/ci/check_linux_package.sh packages (#1821), laid over the project template. It shows two pictures, each held
// for a while and named in the log, then asks the loop to stop: two different pictures mean the code inside the executable
// runs, the text of the second one that a file only the code names came along in the pack.

namespace {

constexpr std::string_view k_message = "res://package/message.desc";
constexpr float k_first_picture = 1.0f;
constexpr float k_second_picture = 9.0f;
constexpr float k_end = 17.0f;

class message_desc final : public desc::schema_desc<message_desc>
{
public:
	static constexpr std::string_view __type = "package_game.message";
	using base_type = desc::desc_base;

	std::string text;

	BOOST_DESCRIBE_CLASS(message_desc, (), (text), (), ())
};

struct show_state {
	float time = 0.0f;
	int picture = 0;
};

class show final : public ecs::system_interface
{
public:
	show(res::resource_system& resources, ds::app_data_storage& data) : m_resources(resources), m_data(data) {}

	void run(entt::registry& reg, show_state& state, ecs::event<scn::transform_updated>& moved, const scn::delta_time& time)
	{
		m_message = m_resources.require<message_desc>(res::tag{ std::string{ k_message } });
		// A slow first frame must not skip a picture.
		state.time += std::min(time.dt, 0.1f);
		if (state.picture == 0 && state.time >= k_first_picture) {
			show_picture(reg, moved, 20.0f, "FIRST");
			egLOG_INFO("package_game", "picture 1");
			state.picture = 1;
		} else if (state.picture == 1 && state.time >= k_second_picture) {
			const std::shared_ptr<message_desc> message = m_message.get();
			if (!message) {
				egLOG_ERROR("package_game", "{} did not load", k_message);
			}
			show_picture(reg, moved, 45.0f, message ? message->text : std::string{});
			egLOG_INFO("package_game", "picture 2: '{}'", message ? message->text : std::string{});
			state.picture = 2;
		} else if (state.picture == 2 && state.time >= k_end) {
			state.picture = 3;
			m_data.require<app::app_loop_service_interface>().request_stop();
		}
	}

private:
	static void show_picture(entt::registry& reg, ecs::event<scn::transform_updated>& moved, float turn, const std::string& text)
	{
		for (auto&& [entity, name, transform] : reg.view<const scn::name_component, scn::local_transform>().each()) {
			if (name.name != "Cube") continue;
			const glm::mat4 turned = glm::rotate(transform.local, glm::radians(turn), glm::vec3{ 0.3f, 1.0f, 0.0f });
			transform.set(entity, turned, moved);
		}
		for (auto&& [entity, label] : reg.view<scn::text_component>().each()) {
			label.text = text;
		}
	}

	res::resource_system& m_resources;
	ds::app_data_storage& m_data;
	res::res_handle<message_desc> m_message;
};

class package_game_module final : public gs::game_module
{
public:
	std::string_view name() const override { return SNK_GAME_MODULE_NAME; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		layer.descs().register_document<message_desc>(message_desc::__type);
		data.require<gs::module_context>().package_asset(k_message);
		layer.systems().register_system<&show::run, show>("package_game::show", {}, std::ref(layer.resources()), std::ref(data));
	}
};

}

SNK_DECLARE_MODULE(package_game_module)
