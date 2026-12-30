#include <GLFW/glfw3.h>
#include "wnd_window_context.h"
#ifdef __EMSCRIPTEN__
#include <GLFW/emscripten_glfw3.h>
#endif
 
wnd::context::context(wnd::context::header title_)
	: title(std::move(title_))
{
	if (title.api == graphics_api::opengl) {
#ifdef __EMSCRIPTEN__
		// The version is WebGL's here. Without alpha: the page would show through a translucent frame.
		glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
		glfwWindowHint(GLFW_ALPHA_BITS, 0);
		glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_TRUE);
#else
		// 4.5 is what the GL backend actually requires (DSA); asking for 4.6 fails on 4.5-only drivers.
		glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
		glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
		glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
#endif
	} else {
		glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	}
	internal_id = glfwCreateWindow(title.size.x, title.size.y, title.title.data(), NULL, NULL);
	ASSERT_MSG(internal_id, "Window didn't create!");
	if (!internal_id)
		throw std::runtime_error("Window didn't create!");
#ifdef __EMSCRIPTEN__
	// The canvas fills the page and follows its size.
	emscripten_glfw_make_canvas_resizable(internal_id, "window", nullptr);
#endif
}

wnd::context::~context() {
	glfwDestroyWindow(internal_id);
}

void wnd::context::swap_buffers()
{
#ifndef __EMSCRIPTEN__
	// The browser shows the frame when the step returns to it.
	glfwSwapBuffers(internal_id);
#endif
	set_next_frame();
}
 
