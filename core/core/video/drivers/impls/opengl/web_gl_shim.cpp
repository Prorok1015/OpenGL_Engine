#ifdef __EMSCRIPTEN__
#include "web_gl_shim.h"
#include <snk/common/logger/engine_log.h>
#include <GLES3/gl3.h>
#include <emscripten/html5_webgl.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
	constexpr GLenum k_debug_output = 0x92E0;
	constexpr GLenum k_max_storage_block_size = 0x90DE;
	constexpr GLenum k_storage_offset_alignment = 0x90DF;
	constexpr GLenum k_storage_buffer = 0x90D2;
	constexpr GLenum k_clamp_to_border = 0x812D;
	constexpr GLenum k_fill = 0x1B02;

	struct attribute
	{
		GLint count = 0;
		GLenum type = GL_FLOAT;
		GLboolean normalized = GL_FALSE;
		bool integer = false;
		GLuint offset = 0;
		GLuint binding = 0;
	};

	struct vertex_binding
	{
		GLuint buffer = 0;
		GLsizei stride = 0;
		GLuint divisor = 0;
	};

	struct vertex_layout
	{
		std::map<GLuint, attribute> attributes;
		std::map<GLuint, vertex_binding> bindings;
	};

	struct declared_bindings
	{
		std::vector<std::pair<std::string, GLuint>> blocks;
		std::vector<std::pair<std::string, GLuint>> samplers;
	};

	std::unordered_map<GLuint, vertex_layout> s_layouts;
	std::unordered_map<GLuint, GLenum> s_texture_targets;
	std::unordered_map<GLuint, declared_bindings> s_shader_bindings;
	std::unordered_map<GLuint, declared_bindings> s_program_bindings;
	GLuint s_vertex_array = 0;
	GLuint s_framebuffer = 0;
	GLuint s_program = 0;

	void unsupported(const std::string& what)
	{
		static std::set<std::string> told;
		if (told.insert(what).second) egLOG_WARN("opengl/web", "WebGL2 has no {}", what);
	}

	// The last unit is the shim's own: the driver's bindings stay.
	GLenum edit_texture(GLuint texture)
	{
		static const GLint units = [] { GLint value = 0; glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &value); return value; }();
		glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(units - 1));
		const GLenum target = s_texture_targets.at(texture);
		glBindTexture(target, texture);
		return target;
	}

	template <class Edit>
	void with_framebuffer(GLuint framebuffer, Edit&& edit)
	{
		if (framebuffer != s_framebuffer) glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
		edit();
		if (framebuffer != s_framebuffer) glBindFramebuffer(GL_FRAMEBUFFER, s_framebuffer);
	}

	// WebGL fixes what a buffer is at its first binding: an index buffer or anything else. The driver says it only when it
	// uses the buffer, so the bytes wait until then.
	struct web_buffer
	{
		GLenum target = 0;
		GLenum usage = GL_STATIC_DRAW;
		std::vector<std::byte> waiting;
	};
	std::unordered_map<GLuint, web_buffer> s_buffers;

	template <class Edit>
	void edit_buffer(GLuint id, GLenum target, Edit&& edit)
	{
		// The index buffer binding is a part of the vertex array.
		const bool leaves_array = target == GL_ELEMENT_ARRAY_BUFFER && s_vertex_array != 0;
		if (leaves_array) glBindVertexArray(0);
		glBindBuffer(target, id);
		edit();
		if (leaves_array) glBindVertexArray(s_vertex_array);
	}

	void decide_buffer(GLuint id, GLenum target)
	{
		web_buffer& buffer = s_buffers[id];
		if (buffer.target != 0) return;
		buffer.target = target;
		edit_buffer(id, target, [&] {
			glBufferData(target, static_cast<GLsizeiptr>(buffer.waiting.size()), buffer.waiting.data(), buffer.usage);
		});
		buffer.waiting = {};
	}

	void create_buffers(GLsizei n, GLuint* ids)
	{
		glGenBuffers(n, ids);
		for (GLsizei i = 0; i < n; ++i) s_buffers[ids[i]] = {};
	}
	void delete_buffers(GLsizei n, const GLuint* ids)
	{
		for (GLsizei i = 0; i < n; ++i) s_buffers.erase(ids[i]);
		glDeleteBuffers(n, ids);
	}
	void named_buffer_data(GLuint id, GLsizeiptr size, const void* data, GLenum usage)
	{
		web_buffer& buffer = s_buffers[id];
		buffer.usage = usage;
		if (buffer.target != 0) {
			edit_buffer(id, buffer.target, [&] { glBufferData(buffer.target, size, data, usage); });
			return;
		}
		buffer.waiting.assign(static_cast<std::size_t>(size), std::byte{});
		if (data) std::memcpy(buffer.waiting.data(), data, static_cast<std::size_t>(size));
	}
	void named_buffer_sub_data(GLuint id, GLintptr offset, GLsizeiptr size, const void* data)
	{
		web_buffer& buffer = s_buffers[id];
		if (buffer.target != 0) {
			edit_buffer(id, buffer.target, [&] { glBufferSubData(buffer.target, offset, size, data); });
			return;
		}
		std::memcpy(buffer.waiting.data() + offset, data, static_cast<std::size_t>(size));
	}
	void bind_buffer(GLenum target, GLuint id)
	{
		if (id != 0) decide_buffer(id, target);
		glBindBuffer(target, id);
	}
	void bind_buffer_range(GLenum target, GLuint index, GLuint id, GLintptr offset, GLsizeiptr size)
	{
		// Every draw binds the bones, also of what has none: a shader that reads them is told of in shader_source.
		if (target == k_storage_buffer) return;
		decide_buffer(id, target);
		glBindBufferRange(target, index, id, offset, size);
	}

	void create_vertex_arrays(GLsizei n, GLuint* ids) { glGenVertexArrays(n, ids); }
	void delete_vertex_arrays(GLsizei n, const GLuint* ids)
	{
		for (GLsizei i = 0; i < n; ++i) s_layouts.erase(ids[i]);
		glDeleteVertexArrays(n, ids);
	}
	void bind_vertex_array(GLuint array)
	{
		s_vertex_array = array;
		glBindVertexArray(array);
	}
	void vertex_buffer(GLuint array, GLuint binding, GLuint buffer, GLintptr, GLsizei stride)
	{
		decide_buffer(buffer, GL_ARRAY_BUFFER);
		s_layouts[array].bindings[binding] = { buffer, stride, 0 };
	}
	void attribute_format(GLuint array, GLuint index, GLint count, GLenum type, GLboolean normalized, GLuint offset)
	{
		s_layouts[array].attributes[index] = { count, type, normalized, false, offset, 0 };
	}
	void attribute_integer_format(GLuint array, GLuint index, GLint count, GLenum type, GLuint offset)
	{
		s_layouts[array].attributes[index] = { count, type, GL_FALSE, true, offset, 0 };
	}
	void point_attribute(const vertex_layout& layout, GLuint index, const attribute& a, GLuint base_vertex)
	{
		const vertex_binding& source = layout.bindings.at(a.binding);
		glBindBuffer(GL_ARRAY_BUFFER, source.buffer);
		const auto* at = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a.offset + base_vertex * static_cast<GLuint>(source.stride)));
		if (a.integer) {
			glVertexAttribIPointer(index, a.count, a.type, source.stride, at);
		} else {
			glVertexAttribPointer(index, a.count, a.type, a.normalized, source.stride, at);
		}
	}
	void attribute_binding(GLuint array, GLuint index, GLuint binding)
	{
		vertex_layout& layout = s_layouts[array];
		layout.attributes[index].binding = binding;
		glBindVertexArray(array);
		point_attribute(layout, index, layout.attributes[index], 0);
		glBindVertexArray(s_vertex_array);
	}
	void enable_attribute(GLuint array, GLuint index)
	{
		glBindVertexArray(array);
		glEnableVertexAttribArray(index);
		glBindVertexArray(s_vertex_array);
	}
	void binding_divisor(GLuint array, GLuint binding, GLuint divisor)
	{
		s_layouts[array].bindings[binding].divisor = divisor;
		glBindVertexArray(array);
		for (const auto& [index, a] : s_layouts[array].attributes) {
			if (a.binding == binding) glVertexAttribDivisor(index, divisor);
		}
		glBindVertexArray(s_vertex_array);
	}
	void draw_elements_base_vertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base_vertex)
	{
		const vertex_layout& layout = s_layouts[s_vertex_array];
		const auto point_all = [&](GLuint base) {
			for (const auto& [index, a] : layout.attributes) {
				// The base vertex moves what goes by vertices, not by instances.
				if (layout.bindings.at(a.binding).divisor == 0) point_attribute(layout, index, a, base);
			}
		};
		if (base_vertex != 0) point_all(static_cast<GLuint>(base_vertex));
		glDrawElements(mode, count, type, indices);
		if (base_vertex != 0) point_all(0);
	}

	void create_textures(GLenum target, GLsizei n, GLuint* ids)
	{
		glGenTextures(n, ids);
		for (GLsizei i = 0; i < n; ++i) s_texture_targets[ids[i]] = target;
	}
	void delete_textures(GLsizei n, const GLuint* ids)
	{
		for (GLsizei i = 0; i < n; ++i) s_texture_targets.erase(ids[i]);
		glDeleteTextures(n, ids);
	}
	void bind_texture_unit(GLuint unit, GLuint texture)
	{
		glActiveTexture(GL_TEXTURE0 + unit);
		if (texture == 0) {
			glBindTexture(GL_TEXTURE_2D, 0);
			glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
			return;
		}
		glBindTexture(s_texture_targets.at(texture), texture);
	}
	void texture_parameter(GLuint texture, GLenum name, GLint value)
	{
		if (value == static_cast<GLint>(k_clamp_to_border)) value = GL_CLAMP_TO_EDGE;
		glTexParameteri(edit_texture(texture), name, value);
	}
	void get_texture_parameter(GLuint texture, GLenum name, GLint* value) { glGetTexParameteriv(edit_texture(texture), name, value); }
	GLenum web_format(GLenum format)
	{
		switch (format) {
		case 0x81A7: return GL_DEPTH_COMPONENT32F; // GL_DEPTH_COMPONENT32
		case 0x805A:                               // GL_RGBA12
		case 0x805B:                               // GL_RGBA16
			unsupported("RGBA12 and RGBA16: RGBA16F instead");
			return GL_RGBA16F;
		default: return format;
		}
	}
	void texture_storage_1d(GLuint, GLsizei, GLenum, GLsizei) { unsupported("1D textures"); }
	void texture_storage_2d(GLuint texture, GLsizei levels, GLenum format, GLsizei width, GLsizei height)
	{
		glTexStorage2D(edit_texture(texture), levels, web_format(format), width, height);
	}
	void texture_storage_3d(GLuint texture, GLsizei levels, GLenum format, GLsizei width, GLsizei height, GLsizei depth)
	{
		glTexStorage3D(edit_texture(texture), levels, web_format(format), width, height, depth);
	}
	void texture_sub_image_1d(GLuint, GLint, GLint, GLsizei, GLenum, GLenum, const void*) { unsupported("1D textures"); }
	void texture_sub_image_2d(GLuint texture, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* data)
	{
		glTexSubImage2D(edit_texture(texture), level, x, y, width, height, format, type, data);
	}
	void texture_sub_image_3d(GLuint texture, GLint level, GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth,
		GLenum format, GLenum type, const void* data)
	{
		const GLenum target = edit_texture(texture);
		if (target == GL_TEXTURE_CUBE_MAP) {
			glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + static_cast<GLenum>(z), level, x, y, width, height, format, type, data);
		} else {
			glTexSubImage3D(target, level, x, y, z, width, height, depth, format, type, data);
		}
	}
	void generate_mipmap(GLuint texture) { glGenerateMipmap(edit_texture(texture)); }
	void texture_view(GLuint view, GLenum target, GLuint, GLenum format, GLuint, GLuint levels, GLuint, GLuint)
	{
		unsupported("texture views: an sRGB view is empty");
		s_texture_targets[view] = target;
		glTexStorage2D(edit_texture(view), static_cast<GLsizei>(levels), format, 1, 1);
	}
	void read_texture(GLuint texture, GLint level, GLint x, GLint y, GLint, GLsizei width, GLsizei height, GLsizei, GLenum format, GLenum type, GLsizei, void* out)
	{
		GLuint framebuffer = 0;
		glGenFramebuffers(1, &framebuffer);
		with_framebuffer(framebuffer, [&] {
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, level);
			glReadPixels(x, y, width, height, format, type, out);
		});
		glDeleteFramebuffers(1, &framebuffer);
	}

	void create_renderbuffers(GLsizei n, GLuint* ids) { glGenRenderbuffers(n, ids); }
	void renderbuffer_storage(GLuint buffer, GLenum format, GLsizei width, GLsizei height)
	{
		glBindRenderbuffer(GL_RENDERBUFFER, buffer);
		glRenderbufferStorage(GL_RENDERBUFFER, web_format(format), width, height);
	}

	void create_framebuffers(GLsizei n, GLuint* ids) { glGenFramebuffers(n, ids); }
	void bind_framebuffer(GLenum target, GLuint framebuffer)
	{
		s_framebuffer = framebuffer;
		glBindFramebuffer(target, framebuffer);
	}
	void framebuffer_renderbuffer(GLuint framebuffer, GLenum point, GLenum target, GLuint buffer)
	{
		with_framebuffer(framebuffer, [&] { glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, target, buffer); });
	}
	void framebuffer_texture(GLuint framebuffer, GLenum point, GLuint texture, GLint level)
	{
		if (s_texture_targets.at(texture) != GL_TEXTURE_2D) unsupported("layered framebuffers");
		with_framebuffer(framebuffer, [&] { glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, texture, level); });
	}
	void framebuffer_texture_layer(GLuint framebuffer, GLenum point, GLuint texture, GLint level, GLint layer)
	{
		with_framebuffer(framebuffer, [&] {
			if (s_texture_targets.at(texture) == GL_TEXTURE_CUBE_MAP) {
				glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_CUBE_MAP_POSITIVE_X + static_cast<GLenum>(layer), texture, level);
			} else {
				glFramebufferTextureLayer(GL_FRAMEBUFFER, point, texture, level, layer);
			}
		});
	}
	void framebuffer_draw_buffers(GLuint framebuffer, GLsizei n, const GLenum* buffers)
	{
		with_framebuffer(framebuffer, [&] { glDrawBuffers(n, buffers); });
	}
	void framebuffer_draw_buffer(GLuint framebuffer, GLenum buffer) { framebuffer_draw_buffers(framebuffer, 1, &buffer); }
	void framebuffer_read_buffer(GLuint framebuffer, GLenum buffer)
	{
		with_framebuffer(framebuffer, [&] { glReadBuffer(buffer); });
	}
	GLenum check_framebuffer(GLuint framebuffer, GLenum)
	{
		GLenum status = 0;
		with_framebuffer(framebuffer, [&] { status = glCheckFramebufferStatus(GL_FRAMEBUFFER); });
		return status;
	}
	void clear_framebuffer(GLuint framebuffer, GLenum buffer, GLint index, const GLfloat* value)
	{
		with_framebuffer(framebuffer, [&] { glClearBufferfv(buffer, index, value); });
	}
	void clear_framebuffer_depth_stencil(GLuint framebuffer, GLenum buffer, GLint index, GLfloat depth, GLint stencil)
	{
		with_framebuffer(framebuffer, [&] { glClearBufferfi(buffer, index, depth, stencil); });
	}
	void invalidate_framebuffer(GLuint framebuffer, GLsizei n, const GLenum* attachments)
	{
		with_framebuffer(framebuffer, [&] { glInvalidateFramebuffer(GL_FRAMEBUFFER, n, attachments); });
	}

	// Blending is one for all targets.
	void blend_func(GLuint target, GLenum source, GLenum destination, GLenum source_alpha, GLenum destination_alpha)
	{
		if (target == 0) glBlendFuncSeparate(source, destination, source_alpha, destination_alpha);
	}
	void blend_equation(GLuint target, GLenum equation)
	{
		if (target == 0) glBlendEquation(equation);
	}
	void polygon_mode(GLenum, GLenum mode)
	{
		if (mode != k_fill) unsupported("polygon modes: a wireframe is drawn filled");
	}

	void enable(GLenum what) { if (what != k_debug_output) glEnable(what); }
	void debug_callback(void*, const void*) {}
	void debug_control(GLenum, GLenum, GLenum, GLsizei, const GLuint*, GLboolean) {}

	const GLubyte* get_string(GLenum name)
	{
		// glad loads only what the version has.
		if (name == GL_VERSION) return reinterpret_cast<const GLubyte*>("4.5.0 (WebGL2 shim)");
		return glGetString(name);
	}
	void get_integer(GLenum name, GLint* value)
	{
		if (name == k_max_storage_block_size) *value = 0;
		else if (name == k_storage_offset_alignment) *value = 256;
		else glGetIntegerv(name, value);
	}

	std::vector<std::pair<std::string, GLuint>> take_bindings(std::string& source, const std::regex& declaration, const std::string& replacement)
	{
		std::vector<std::pair<std::string, GLuint>> found;
		for (std::sregex_iterator it(source.begin(), source.end(), declaration), end; it != end; ++it) {
			found.emplace_back((*it)[3].str(), static_cast<GLuint>(std::stoul((*it)[1].str())));
		}
		source = std::regex_replace(source, declaration, replacement);
		return found;
	}

	// ESSL has no default precision for these, and the precision goes after every #extension.
	std::string to_essl(std::string source)
	{
		const auto version = source.find("#version");
		if (version == std::string::npos) return source;
		source.replace(version, source.find('\n', version) - version, "#version 300 es");
		std::size_t at = source.find('\n', version) + 1;
		if (const auto extension = source.rfind("#extension"); extension != std::string::npos) at = source.find('\n', extension) + 1;
		std::string precision = "precision highp float;\nprecision highp int;\n";
		for (const std::string_view sampler : { "sampler2D", "sampler3D", "samplerCube", "sampler2DArray", "sampler2DShadow", "samplerCubeShadow",
				 "sampler2DArrayShadow", "isampler2D", "isampler3D", "isamplerCube", "isampler2DArray", "usampler2D", "usampler3D",
				 "usamplerCube", "usampler2DArray" }) {
			precision += std::format("precision highp {};\n", sampler);
		}
		const auto lines_above = std::count(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(at), '\n');
		source.insert(at, std::format("{}#line {}\n", precision, lines_above + 1));
		return source;
	}

	void shader_source(GLuint shader, GLsizei, const GLchar* const* parts, const GLint*)
	{
		static const std::regex block(R"(layout\s*\(\s*std140\s*,\s*binding\s*=\s*(\d+)\s*\)(\s*)uniform\s+(\w+))");
		static const std::regex sampler(R"(layout\s*\(\s*binding\s*=\s*(\d+)\s*\)\s*(uniform\s+(?:(?:lowp|mediump|highp)\s+)?\w+)\s+(\w+))");
		static const std::regex sampler_array(R"(uniform\s+(?:(?:lowp|mediump|highp)\s+)?[iu]?sampler\w+\s+\w+\s*\[)");
		std::string source = parts[0];
		if (source.find("std430") != std::string::npos) unsupported("storage buffers: a skinned mesh is not drawn");
		if (std::regex_search(source, sampler_array)) unsupported("bindings of sampler arrays: only the first texture is bound");
		declared_bindings declared;
		declared.blocks = take_bindings(source, block, "layout(std140)$2uniform $3");
		declared.samplers = take_bindings(source, sampler, "$2 $3");
		s_shader_bindings[shader] = std::move(declared);
		source = to_essl(std::move(source));
		const char* text = source.c_str();
		glShaderSource(shader, 1, &text, nullptr);
	}
	void attach_shader(GLuint program, GLuint shader)
	{
		glAttachShader(program, shader);
		const declared_bindings& from = s_shader_bindings[shader];
		declared_bindings& to = s_program_bindings[program];
		to.blocks.insert(to.blocks.end(), from.blocks.begin(), from.blocks.end());
		to.samplers.insert(to.samplers.end(), from.samplers.begin(), from.samplers.end());
	}
	void delete_shader(GLuint shader)
	{
		s_shader_bindings.erase(shader);
		glDeleteShader(shader);
	}
	void delete_program(GLuint program)
	{
		s_program_bindings.erase(program);
		if (s_program == program) s_program = 0;
		glDeleteProgram(program);
	}
	void use_program(GLuint program)
	{
		s_program = program;
		glUseProgram(program);
	}
	void link_program(GLuint program)
	{
		glLinkProgram(program);
		GLint linked = 0;
		glGetProgramiv(program, GL_LINK_STATUS, &linked);
		if (!linked) return;
		glUseProgram(program);
		for (const auto& [name, binding] : s_program_bindings[program].blocks) {
			const GLuint index = glGetUniformBlockIndex(program, name.c_str());
			if (index != GL_INVALID_INDEX) glUniformBlockBinding(program, index, binding);
		}
		for (const auto& [name, binding] : s_program_bindings[program].samplers) {
			const GLint location = glGetUniformLocation(program, name.c_str());
			if (location >= 0) glUniform1i(location, static_cast<GLint>(binding));
		}
		glUseProgram(s_program);
	}

	template <class Function>
	void* entry(Function* function) { return reinterpret_cast<void*>(function); }
}

void* rnd::driver::gl::web_gl_proc(const char* name)
{
	static const std::unordered_map<std::string_view, void*> shim{
		{ "glCreateBuffers", entry(create_buffers) },
		{ "glDeleteBuffers", entry(delete_buffers) },
		{ "glBindBuffer", entry(bind_buffer) },
		{ "glNamedBufferData", entry(named_buffer_data) },
		{ "glNamedBufferSubData", entry(named_buffer_sub_data) },
		{ "glBindBufferRange", entry(bind_buffer_range) },
		{ "glCreateVertexArrays", entry(create_vertex_arrays) },
		{ "glDeleteVertexArrays", entry(delete_vertex_arrays) },
		{ "glBindVertexArray", entry(bind_vertex_array) },
		{ "glVertexArrayVertexBuffer", entry(vertex_buffer) },
		{ "glVertexArrayAttribFormat", entry(attribute_format) },
		{ "glVertexArrayAttribIFormat", entry(attribute_integer_format) },
		{ "glVertexArrayAttribBinding", entry(attribute_binding) },
		{ "glEnableVertexArrayAttrib", entry(enable_attribute) },
		{ "glVertexArrayBindingDivisor", entry(binding_divisor) },
		{ "glDrawElementsBaseVertex", entry(draw_elements_base_vertex) },
		{ "glCreateTextures", entry(create_textures) },
		{ "glDeleteTextures", entry(delete_textures) },
		{ "glBindTextureUnit", entry(bind_texture_unit) },
		{ "glTextureParameteri", entry(texture_parameter) },
		{ "glGetTextureParameteriv", entry(get_texture_parameter) },
		{ "glTextureStorage1D", entry(texture_storage_1d) },
		{ "glTextureStorage2D", entry(texture_storage_2d) },
		{ "glTextureStorage3D", entry(texture_storage_3d) },
		{ "glTextureSubImage1D", entry(texture_sub_image_1d) },
		{ "glTextureSubImage2D", entry(texture_sub_image_2d) },
		{ "glTextureSubImage3D", entry(texture_sub_image_3d) },
		{ "glGenerateTextureMipmap", entry(generate_mipmap) },
		{ "glTextureView", entry(texture_view) },
		{ "glGetTextureSubImage", entry(read_texture) },
		{ "glCreateRenderbuffers", entry(create_renderbuffers) },
		{ "glNamedRenderbufferStorage", entry(renderbuffer_storage) },
		{ "glCreateFramebuffers", entry(create_framebuffers) },
		{ "glBindFramebuffer", entry(bind_framebuffer) },
		{ "glNamedFramebufferRenderbuffer", entry(framebuffer_renderbuffer) },
		{ "glNamedFramebufferTexture", entry(framebuffer_texture) },
		{ "glNamedFramebufferTextureLayer", entry(framebuffer_texture_layer) },
		{ "glNamedFramebufferDrawBuffers", entry(framebuffer_draw_buffers) },
		{ "glNamedFramebufferDrawBuffer", entry(framebuffer_draw_buffer) },
		{ "glNamedFramebufferReadBuffer", entry(framebuffer_read_buffer) },
		{ "glCheckNamedFramebufferStatus", entry(check_framebuffer) },
		{ "glClearNamedFramebufferfv", entry(clear_framebuffer) },
		{ "glClearNamedFramebufferfi", entry(clear_framebuffer_depth_stencil) },
		{ "glInvalidateNamedFramebufferData", entry(invalidate_framebuffer) },
		{ "glBlendFuncSeparatei", entry(blend_func) },
		{ "glBlendEquationi", entry(blend_equation) },
		{ "glPolygonMode", entry(polygon_mode) },
		{ "glEnable", entry(enable) },
		{ "glDebugMessageCallback", entry(debug_callback) },
		{ "glDebugMessageControl", entry(debug_control) },
		{ "glGetString", entry(get_string) },
		{ "glGetIntegerv", entry(get_integer) },
		{ "glShaderSource", entry(shader_source) },
		{ "glAttachShader", entry(attach_shader) },
		{ "glDeleteShader", entry(delete_shader) },
		{ "glDeleteProgram", entry(delete_program) },
		{ "glUseProgram", entry(use_program) },
		{ "glLinkProgram", entry(link_program) },
	};
	static const std::unordered_map<std::string_view, bool> absent{ { "glPushDebugGroup", true }, { "glPopDebugGroup", true },
		{ "glObjectLabel", true }, { "glQueryCounter", true }, { "glGetQueryObjectui64v", true } };
	if (const auto found = shim.find(name); found != shim.end()) return found->second;
	if (absent.contains(name)) return nullptr;
	return emscripten_webgl_get_proc_address(name);
}
#endif
