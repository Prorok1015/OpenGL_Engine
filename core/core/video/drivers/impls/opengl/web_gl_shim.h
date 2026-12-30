#pragma once

namespace rnd::driver::gl
{
	// The GL 4.5 entry points the driver calls, made of WebGL2 (#2281). Null for what WebGL2 cannot do.
	void* web_gl_proc(const char* name);
}
