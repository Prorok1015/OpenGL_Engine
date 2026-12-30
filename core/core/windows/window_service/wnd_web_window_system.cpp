#ifdef __EMSCRIPTEN__
#include "wnd_web_window_system.h"
#include <snk/common/engine_assert.h>
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>

namespace {
	constexpr const char* k_canvas = "#canvas";

	class canvas_surface final : public rnd::driver::gl_surface
	{
	public:
		canvas_surface()
		{
			EmscriptenWebGLContextAttributes attributes;
			emscripten_webgl_init_context_attributes(&attributes);
			attributes.majorVersion = 2;
			attributes.alpha = false;
			attributes.antialias = false;
#ifdef __EMSCRIPTEN_PTHREADS__
			// main() is in a worker that never returns to its event loop: the page's thread draws and shows the frame.
			attributes.explicitSwapControl = true;
			attributes.renderViaOffscreenBackBuffer = true;
			attributes.proxyContextToMainThread = EMSCRIPTEN_WEBGL_CONTEXT_PROXY_ALWAYS;
#endif
			m_context = emscripten_webgl_create_context(k_canvas, &attributes);
			ASSERT_MSG(m_context > 0, "no WebGL2 context: {}", static_cast<int>(m_context));
			make_current();
			emscripten_webgl_enable_extension(m_context, "EXT_color_buffer_float");
		}
		~canvas_surface() override { emscripten_webgl_destroy_context(m_context); }

		void make_current() override { emscripten_webgl_make_context_current(m_context); }
		void swap_buffers() override
		{
#ifdef __EMSCRIPTEN_PTHREADS__
			emscripten_webgl_commit_frame();
#endif
		}
		void set_swap_interval(int) override {}
		void* get_proc_address(const char* name) const override { return emscripten_webgl_get_proc_address(name); }

	private:
		EMSCRIPTEN_WEBGL_CONTEXT_HANDLE m_context = 0;
	};

	class canvas_window final : public wnd::window
	{
	public:
		canvas_window() { emscripten_get_canvas_element_size(k_canvas, &m_size.x, &m_size.y); }

		bool is_shutdown() const override { return m_closed; }
		void shutdown(bool close) override { m_closed = close; }
		void set_cursor_mode(wnd::CURSOR_MODE) override {}
		void set_logo(const ds::fixed_vector<wnd::window_image, 2>&) override {}
		void set_title(std::string_view) override {}
		void set_cursor_shape(wnd::cursor_shape) override {}
		std::string get_clipboard_text() const override { return {}; }
		void set_clipboard_text(std::string_view) override {}
		glm::ivec2 get_backbuffer_size() const override { return m_size; }
		const glm::ivec2& get_size() const override { return m_size; }
		float get_content_scale() const override { return 1.f; }
		rnd::driver::gl_surface* gl_surface_ptr() const override { return &m_surface; }

	private:
		glm::ivec2 m_size{};
		bool m_closed = false;
		mutable canvas_surface m_surface;
	};
}

wnd::web_window_system::web_window_system() : m_window(std::make_shared<canvas_window>()) {}
#endif
