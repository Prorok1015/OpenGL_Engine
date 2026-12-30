#pragma once

namespace rnd::driver::gl
{
	// The browser spike (#2264): the GL 4.5 entry points the driver calls, made of WebGL2. Null for what WebGL2 cannot do.
	void* web_gl_proc(const char* name);
}
