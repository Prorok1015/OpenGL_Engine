#pragma once
#include <snk/model_codec/res_tag.h>

#include <string>
#include <string_view>

namespace rnd
{
	// A material of the transparent or mix queue whose shader desc has no transparent path (#1440).
	inline constexpr std::string_view k_no_transparent_path_code = "shader/no_transparent_path";

	// A material a `shader_pass` pass leaves out: its shader declares no such mode and the engine has no program for it (#1620).
	inline constexpr std::string_view k_no_pass_mode_code = "shader/no_pass_mode";

	// A block of a shader at a slot of set 2 the engine binds a block of its own to (#1623).
	inline constexpr std::string_view k_reserved_slot_code = "shader/reserved_slot";

	// One reason a shader program did not build, at the file and line it is about: an engine preprocessing error or
	// a line of the compiler's or the linker's log mapped back through the #line directives of the source (#1201).
	struct shader_problem
	{
		// The stage or included file; the vertex stage's for a link error.
		res::tag file;
		// 1-based; 0: none.
		int line = 0;
		// 1-based; 0: none.
		int column = 0;
		// "shader/compile", "shader/link", "shader/include", "shader/macro", "shader/load", "shader/params",
		// k_reserved_slot_code, k_no_transparent_path_code or k_no_pass_mode_code. "shader/params", a warning about the
		// declared MaterialParams block (#1461), and k_reserved_slot_code do not stop the program from building. "shader/load", k_no_transparent_path_code and
		// k_no_pass_mode_code are a material's: `program` is the material's tag, `file` its shader desc.
		std::string code;
		std::string message;
		// The stages of the program and its defines, as the log names it.
		std::string program;

		bool operator==(const shader_problem&) const = default;
	};
}
