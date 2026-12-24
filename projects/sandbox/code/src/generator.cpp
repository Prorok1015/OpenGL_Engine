#include "generator.h"
#include "ui_nodes.h"

#include <snk/common/logger/engine_log.h>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <entt/entt.hpp>
#include <glm/geometric.hpp>
#include <glm/vec4.hpp>

#include <cmath>
#include <cstddef>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
	constexpr int k_picture_side = 256;
	constexpr int k_rows_per_step = 4;
	// One name: every picture takes the place of the one before it.
	constexpr std::string_view k_picture_name = "generated";
	const glm::vec4 k_empty_frame{ 0.2f, 0.22f, 0.28f, 1.f };

	std::uint8_t wave(float at, float phase)
	{
		return static_cast<std::uint8_t>(127.5f + 127.5f * std::sin(at + phase));
	}

	void draw_row(sandbox::picture& out, int y, std::uint32_t seed)
	{
		const float phase = static_cast<float>(seed % 1000u) * 0.7f;
		const glm::vec2 centre{ 128.f + 60.f * std::cos(phase), 128.f + 60.f * std::sin(phase) };
		for (int x = 0; x < out.size.x; ++x) {
			const float away = glm::distance(glm::vec2{ static_cast<float>(x), static_cast<float>(y) }, centre) * 0.12f;
			std::uint8_t* pixel = &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(out.size.x) + static_cast<std::size_t>(x)) * 4];
			pixel[0] = wave(away, phase);
			pixel[1] = wave(away, phase + 2.1f);
			pixel[2] = wave(away, phase + 4.2f);
			pixel[3] = 255;
		}
	}

	void set_disabled(entt::registry& reg, entt::entity under, std::string_view button, bool disabled)
	{
		const entt::entity e = scn::find_node(reg, under, button);
		if (e == entt::null) return;
		const auto* capture = reg.try_get<scn::ui_capture>(e);
		if (!capture || capture->disabled == disabled) return;
		reg.patch<scn::ui_capture>(e, [disabled](scn::ui_capture& changed) { changed.disabled = disabled; });
	}

	void set_picture(entt::registry& reg, entt::entity under, std::string_view node, const res::tag& texture)
	{
		const entt::entity e = scn::find_node(reg, under, node);
		if (e == entt::null) return;
		const auto* image = reg.try_get<scn::ui_image>(e);
		const glm::vec4 color = texture.is_valid() ? glm::vec4{ 1.f } : k_empty_frame;
		if (!image || (image->texture == texture && image->color == color)) return;
		reg.patch<scn::ui_image>(e, [&](scn::ui_image& changed) {
			changed.texture = texture;
			changed.color = color;
		});
	}

	// One per world, made again with it and after a module reload: the first picture is asked for anew then, since the engine
	// released the old one with the module.
	class generator_system final : public ecs::system_interface
	{
	public:
		generator_system(gs::module_context* context, sandbox::picture_generator generator)
			: m_context(context), m_generator(std::move(generator))
		{}
		~generator_system() override { m_work.cancel(); }

		void update(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
		{
			if (m_phase == phase::created) ask();
			for (const auto& event : events.events()) {
				if (event.payload.kind == scn::ui_pointer_kind::click && reg.valid(event.payload.element)) click(reg, event.payload.element);
			}
			if (m_phase == phase::waiting && m_work.done()) take_answer();
			show(reg);
		}

	private:
		enum class phase : std::uint8_t { created, waiting, shown, failed };

		void click(const entt::registry& reg, entt::entity element)
		{
			const auto* named = reg.try_get<scn::name_component>(element);
			if (!named) return;
			if (named->name == "refuse") {
				m_request.refuse = !m_request.refuse;
			} else if (named->name == "create" && m_phase != phase::waiting) {
				++m_request.seed;
				ask();
			} else if (named->name == "retry" && m_phase == phase::failed) {
				ask();
			}
		}

		void ask()
		{
			m_phase = phase::waiting;
			m_answer = std::make_shared<sandbox::picture>();
			// The io lane: a real service is waited for, not computed.
			m_work = m_context->run(ds::lane::io, ds::task_desc{ .name = "sandbox.generate_picture" },
				[generator = m_generator, request = m_request, answer = m_answer](ds::task_context& task) { *answer = generator(request, task); });
		}

		void take_answer()
		{
			const std::shared_ptr<sandbox::picture> answer = std::exchange(m_answer, nullptr);
			if (m_work.status() != ds::task_status::ready) {
				fail(m_work.status() == ds::task_status::error ? m_work.error() : "запрос отменён");
				return;
			}
			const res::tag shown = m_context->register_pixels(k_picture_name, answer->rgba, answer->size);
			if (!shown.is_valid()) {
				fail("движок не принял картинку");
				return;
			}
			m_picture = shown;
			m_phase = phase::shown;
			egLOG_INFO("sandbox", "generator: picture {} is shown", m_request.seed);
		}

		void fail(std::string why)
		{
			m_error = std::move(why);
			m_phase = phase::failed;
			egLOG_INFO("sandbox", "generator: no picture {}: {}", m_request.seed, m_error);
		}

		std::string status() const
		{
			switch (m_phase) {
			case phase::shown: return std::format("Готово: картинка №{}", m_request.seed);
			case phase::failed: return std::format("Ошибка: {}", m_error);
			default: return std::format("Ждём картинку №{}: {} %", m_request.seed, static_cast<int>(m_work.progress() * 100.f));
			}
		}

		void show(entt::registry& reg) const
		{
			const entt::entity root = reg.view<const scn::world_root_component>().front();
			sandbox::set_text(reg, root, "status", status());
			sandbox::set_text(reg, scn::find_node(reg, root, "refuse"), "label", m_request.refuse ? "Отказ: включён" : "Отказ: выключен");
			set_disabled(reg, root, "create", m_phase == phase::waiting);
			set_disabled(reg, root, "retry", m_phase != phase::failed);
			set_picture(reg, root, "picture", m_picture);
		}

		gs::module_context* m_context;
		sandbox::picture_generator m_generator;
		sandbox::picture_request m_request{ .seed = 1 };
		phase m_phase = phase::created;
		ds::task_handle<void> m_work;
		// Written by the task, read after it is done.
		std::shared_ptr<sandbox::picture> m_answer;
		res::tag m_picture;
		std::string m_error;
	};
}

sandbox::picture sandbox::draw_test_picture(const picture_request& request, ds::task_context& task, std::chrono::milliseconds answer_time)
{
	constexpr int steps = k_picture_side / k_rows_per_step;
	picture out{ .size = { k_picture_side, k_picture_side }, .rgba = {} };
	out.rgba.resize(static_cast<std::size_t>(k_picture_side) * k_picture_side * 4);
	for (int step = 0; step < steps; ++step) {
		task.throw_if_stopped();
		if (request.refuse && step == steps / 2) throw std::runtime_error("генератор отказал");
		for (int row = 0; row < k_rows_per_step; ++row) draw_row(out, step * k_rows_per_step + row, request.seed);
		task.set_progress(static_cast<float>(step + 1) / steps);
		std::this_thread::sleep_for(answer_time / steps);
	}
	return out;
}

void sandbox::register_generator_system(ecs::system_factory& factory, gs::module_context& context, picture_generator generator)
{
	factory.register_system<&generator_system::update, generator_system>(k_generator_system,
		{ .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } }, &context, std::move(generator));
}
