#include "edt_material_window_model.h"
#include "edt_data_document.h"
#include "edt_material_preview_content.h"
#include "edt_schema_inspector.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/shader/rnd_shader_bindings.h>
#include <snk/render/shader/rnd_shader_includes.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <format>
#include <memory>
#include <optional>
#include <system_error>
#include <ranges>
#include <utility>

namespace json = boost::json;

namespace {

bool is_name_start(char c)
{
	return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool is_name_char(char c)
{
	return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string_view skip_blanks(std::string_view text)
{
	const std::size_t first = text.find_first_not_of(" \t");
	return first == std::string_view::npos ? std::string_view{} : text.substr(first);
}

// The identifier at the start of `text` (empty: none) and what follows it.
std::string_view take_name(std::string_view& text)
{
	if (text.empty() || !is_name_start(text.front())) return {};
	std::size_t length = 1;
	while (length < text.size() && is_name_char(text[length])) ++length;
	const std::string_view name = text.substr(0, length);
	text.remove_prefix(length);
	return name;
}

void add_unique(std::vector<std::string>& names, std::string_view name)
{
	if (std::ranges::find(names, name) == names.end()) names.emplace_back(name);
}

void add_unique_tag(std::vector<res::tag>& tags, const res::tag& tag)
{
	if (std::ranges::find(tags, tag) == tags.end()) tags.push_back(tag);
}

// "NAME" or "NAME VALUE": the define an entry of `defines` sets.
std::string_view entry_name(std::string_view entry)
{
	entry = skip_blanks(entry);
	return entry.substr(0, entry.find_first_of(" \t"));
}

std::vector<std::string> define_names(const json::value& shown)
{
	std::vector<std::string> names;
	const json::value* field = shown.is_object() ? shown.as_object().if_contains("defines") : nullptr;
	if (!field || !field->is_array()) return names;
	for (const json::value& entry : field->as_array()) {
		if (!entry.is_string()) continue;
		const std::string_view name = entry_name(entry.as_string());
		if (!name.empty()) add_unique(names, name);
	}
	return names;
}

bool holds(const std::vector<std::string>& names, std::string_view name)
{
	return std::ranges::find(names, name) != names.end();
}

// The string entries of the shown `defines`, as written.
std::vector<std::string> define_entries(const json::value& shown)
{
	std::vector<std::string> out;
	const json::value* field = shown.is_object() ? shown.as_object().if_contains("defines") : nullptr;
	if (!field || !field->is_array()) return out;
	for (const json::value& entry : field->as_array()) {
		if (entry.is_string()) out.emplace_back(entry.as_string());
	}
	return out;
}

// X of an #if whose whole condition is "!defined(X)" or "!defined X"; empty otherwise.
std::string_view not_defined_name(std::string_view condition)
{
	condition = skip_blanks(condition);
	if (!condition.starts_with('!')) return {};
	condition = skip_blanks(condition.substr(1));
	if (take_name(condition) != "defined") return {};
	condition = skip_blanks(condition);
	const bool parenthesis = condition.starts_with('(');
	if (parenthesis) condition = skip_blanks(condition.substr(1));
	const std::string_view name = take_name(condition);
	condition = skip_blanks(condition);
	if (parenthesis) {
		if (!condition.starts_with(')')) return {};
		condition = skip_blanks(condition.substr(1));
	}
	return condition.empty() ? name : std::string_view{};
}

// The names `source` tests (#ifdef, #ifndef, defined), the ones it #defines and, of those, the ones it #defines
// whatever is set before it (`fixed`: not a default under its own #ifndef), each once, in order.
void scan_names(std::string_view source, std::vector<std::string>& tested, std::vector<std::string>& defined,
	std::vector<std::string>* fixed = nullptr)
{
	// Comments blanked as the shader compiler reads them: a /* */ block may span lines.
	const std::string code = rnd::blank_comments(std::string{ source });
	// The open conditionals: the name an #ifndef X / #if !defined(X) guards, empty for any other.
	std::vector<std::string_view> guards;
	for (std::string_view text = code; !text.empty();) {
		const std::size_t end = text.find('\n');
		std::string_view line = text.substr(0, end);
		text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
		line = skip_blanks(line);
		if (!line.starts_with('#')) continue;
		line = skip_blanks(line.substr(1));
		const std::string_view directive = take_name(line);
		if (directive == "define") {
			line = skip_blanks(line);
			if (const std::string_view name = take_name(line); !name.empty()) {
				add_unique(defined, name);
				if (fixed && (guards.empty() || guards.back() != name)) add_unique(*fixed, name);
			}
			continue;
		}
		if (directive == "endif") {
			if (!guards.empty()) guards.pop_back();
			continue;
		}
		if (directive == "else") {
			if (!guards.empty()) guards.back() = {};
			continue;
		}
		if (directive == "ifdef" || directive == "ifndef") {
			line = skip_blanks(line);
			const std::string_view name = take_name(line);
			if (!name.empty()) add_unique(tested, name);
			guards.push_back(directive == "ifndef" ? name : std::string_view{});
			continue;
		}
		if (directive == "if") {
			guards.push_back(not_defined_name(line));
		} else if (directive == "elif") {
			if (!guards.empty()) guards.back() = {};
		} else {
			continue;
		}
		for (std::size_t at = line.find("defined"); at != std::string_view::npos; at = line.find("defined", at + 1)) {
			if (at > 0 && is_name_char(line[at - 1])) continue;
			std::string_view rest = line.substr(at + 7);
			if (!rest.empty() && is_name_char(rest.front())) continue;
			rest = skip_blanks(rest);
			if (rest.starts_with('(')) rest = skip_blanks(rest.substr(1));
			if (const std::string_view name = take_name(rest); !name.empty()) add_unique(tested, name);
		}
	}
}

// Takes one `name` out of the sorted `set`; false when it holds none.
bool take_one(std::vector<std::string>& set, std::string_view name)
{
	const auto found = std::ranges::find(set, name);
	if (found == set.end()) return false;
	set.erase(found);
	return true;
}

bool same_place(const rnd::shader_problem& a, const rnd::shader_problem& b)
{
	return a.file == b.file && a.line == b.line && a.column == b.column && a.code == b.code && a.message == b.message;
}

// One row per place: the variants of one error are one row, their define sets in its note.
void merge_row(std::vector<edt::compile_row>& rows, edt::compile_row row)
{
	const auto same = std::ranges::find_if(rows, [&](const edt::compile_row& known) {
		return known.skinned == row.skinned && same_place(known.problem, row.problem);
	});
	if (same == rows.end()) {
		rows.push_back(std::move(row));
		return;
	}
	same->preprocess = same->preprocess || row.preprocess;
	if (!row.define_set.empty() && same->define_set.find(row.define_set) == std::string::npos) {
		same->define_set += same->define_set.empty() ? row.define_set : "; " + row.define_set;
	}
}

// The program title names the stage files of `shader` (shader_config::load: their file names, " + " between, in
// vertex, fragment, geometry order): a shared include's row of another shader's program is not this material's.
bool names_stages_of(std::string_view program, const edt::material_shader& shader)
{
	std::string stages;
	for (const res::tag* stage : { &shader.vertex, &shader.fragment, &shader.geometry }) {
		if (!stage->is_valid()) continue;
		if (!stages.empty()) stages += " + ";
		stages += stage->name();
	}
	return !stages.empty() && rnd::program_title_stages(program) == stages;
}

json::array defines_of(const json::value& shown)
{
	const json::value* field = shown.is_object() ? shown.as_object().if_contains("defines") : nullptr;
	return field && field->is_array() ? field->as_array() : json::array{};
}

// The same entries, in any order.
bool same_entries(const json::array& a, const json::array& b)
{
	const auto sorted = [](const json::array& list) -> std::optional<std::vector<std::string>> {
		std::vector<std::string> out;
		out.reserve(list.size());
		for (const json::value& entry : list) {
			if (!entry.is_string()) return std::nullopt;
			out.emplace_back(entry.as_string());
		}
		std::ranges::sort(out);
		out.erase(std::unique(out.begin(), out.end()), out.end());
		return out;
	};
	const auto left = sorted(a);
	const auto right = sorted(b);
	return left && right ? *left == *right : a == b;
}

bool change_defines(const edt::data_document& document, json::value& shown, const std::function<void(json::array& defines)>& change)
{
	if (!shown.is_object()) return false;
	json::value& field = shown.as_object()["defines"];
	if (!field.is_array()) field = json::array{};
	const json::array before = field.as_array();
	change(field.as_array());
	const json::array inherited = defines_of(document.base());
	// The parents' list as they have it: the edit drops the own field (apply_edit) and the material follows them again.
	// Only when the files' list is that too: a list equal to an open parent's unsaved one stays own (#1574).
	if (same_entries(field.as_array(), inherited) && same_entries(field.as_array(), defines_of(document.file_base()))) field = inherited;
	return !(before == field.as_array());
}

}

bool edt::is_compiler_define(std::string_view name)
{
	return name == "USE_ANIMATION" || name == "OPAQUE" || name == rnd::k_alpha_test_define;
}

bool edt::is_define_name(std::string_view name)
{
	return !name.empty() && is_name_start(name.front()) && std::ranges::all_of(name, is_name_char);
}

std::vector<std::string> edt::scan_define_names(std::string_view source)
{
	std::vector<std::string> names;
	std::vector<std::string> defined;
	scan_names(source, names, defined);
	// What the shader defines itself is no switch of the material.
	std::erase_if(names, [&](const std::string& name) { return holds(defined, name); });
	return names;
}

edt::material_window_model::material_window_model(data_document& document, editor_services& services)
	: m_document(document)
	, m_services(services)
{
	m_document.set_commit_follower([this, alive = std::weak_ptr<bool>(m_alive)](const json::value& before, json::value& shown) {
		return !alive.expired() && follow_shader(before, shown);
	});
}

res::tag edt::material_window_model::shader_of(const json::value& shown) const
{
	const json::value* field = shown.is_object() ? shown.as_object().if_contains("shader") : nullptr;
	if (!field) return {};
	desc::read_context context;
	context.system = m_services.descs();
	return desc::reference_tag(*field, context).value_or(res::tag{});
}

bool edt::material_window_model::follow_shader(const json::value& before, json::value& shown)
{
	const res::tag from = shader_of(before);
	const res::tag to = shader_of(shown);
	res::resource_system* resources = m_services.resources();
	if (from == to || !to.is_valid() || !resources) return false;
	const json::value* samplers = shown.as_object().if_contains("samplers");
	if (!samplers || !samplers->is_array()) return false;
	std::shared_ptr<const rnd::shader_desc> old_program;
	if (from.is_valid()) {
		const auto handle = resources->require_sync<rnd::shader_desc>(from);
		handle.wait();
		old_program = handle.get();
	}
	// Read now: scan() keeps the old shader while an edit is pending.
	m_scanned = false;
	m_has_scan = false;
	scan();
	if (m_shader.shader != to || !m_program) return false;

	std::vector<std::string> off;
	std::vector<std::string> on;
	const json::array& slots = samplers->as_array();
	for (std::size_t slot = 0; slot < slots.size(); ++slot) {
		if (slots[slot].is_null()) continue;
		const auto index = static_cast<std::uint32_t>(slot);
		if (const std::string_view name = rnd::map_define(old_program.get(), index); !name.empty()) add_unique(off, std::string(name));
		if (const std::string_view name = rnd::map_define(m_program.get(), index); !name.empty() && holds(m_shader_names, name)) {
			add_unique(on, std::string(name));
		}
	}
	bool changed = false;
	for (const std::string& name : off) {
		if (!holds(on, name)) changed = switch_define(m_document, shown, name, false) || changed;
	}
	for (const std::string& name : on) changed = switch_define(m_document, shown, name, true) || changed;
	return changed;
}

edt::material_window_model::~material_window_model()
{
	unwatch_files();
}

std::vector<edt::define_row> edt::material_window_model::rows()
{
	scan();
	const json::value shown = m_document.shown();
	const std::vector<std::string> on = define_names(shown);
	const std::vector<std::string> inherited = define_names(m_document.base());
	const bool own_list = m_document.own().contains("defines");

	std::vector<std::string> names = on;
	for (const std::vector<std::string>* source : std::array<const std::vector<std::string>*, 3>{ &inherited, &m_added, &m_shader_names }) {
		for (const std::string& name : *source) add_unique(names, name);
	}
	std::ranges::sort(names);

	std::vector<define_row> out;
	out.reserve(names.size());
	for (std::string& name : names) {
		if (is_compiler_define(name)) continue;
		define_row row;
		row.state = !holds(on, name) ? define_state::off : own_list ? define_state::own_on : define_state::inherited_on;
		row.inherited = holds(inherited, name);
		row.from_shader = holds(m_shader_names, name);
		row.name = std::move(name);
		out.push_back(std::move(row));
	}
	return out;
}

bool edt::material_window_model::write_defines(const std::function<void(json::array& defines)>& change)
{
	// A toggle is a click, not a drag: it is a record of its own, apart from an edit of a field still pending.
	m_document.commit_pending();
	const bool changed = m_document.edit([&](json::value& shown) { return change_defines(m_document, shown, change); });
	m_document.commit_pending();
	return changed;
}

bool edt::switch_define(const data_document& document, json::value& shown, std::string_view name, bool on)
{
	if (holds(define_names(shown), name) == on) return false;
	return change_defines(document, shown, [&](json::array& defines) {
		if (on) {
			defines.emplace_back(json::string(name));
			return;
		}
		const auto named = [&](const json::value& entry) { return entry.is_string() && entry_name(entry.as_string()) == name; };
		defines.erase(std::remove_if(defines.begin(), defines.end(), named), defines.end());
	});
}

bool edt::material_window_model::shader_tests(std::string_view name)
{
	scan();
	return holds(m_shader_names, name);
}

namespace
{
	using edt::schema_ui::float_json;
}

namespace
{
	// What a shader without a declaration gets: the phong block (the compiler packs material_params), its defaults.
	struct phong_entry
	{
		std::string_view name;
		std::vector<float> value;
		std::vector<float> range;
		bool color;
	};

	std::vector<phong_entry> phong_entries()
	{
		const rnd::material_params phong;
		return {
			{ "albedo", { phong.diffuse_color.r, phong.diffuse_color.g, phong.diffuse_color.b, phong.diffuse_color.a }, {}, true },
			{ "emissive", { phong.emissive_color.r, phong.emissive_color.g, phong.emissive_color.b, phong.emissive_color.a }, {}, true },
			{ "shininess", { phong.shininess }, {}, false },
			{ "alpha_cutoff", { phong.alpha_cutoff }, { 0.0f, 1.0f, 0.01f }, false },
		};
	}

	bool declares_parameters(const std::shared_ptr<const rnd::shader_desc>& program)
	{
		return program && std::ranges::any_of(program->parameters, &rnd::shader_parameter::usable);
	}
}

edt::uniform_row edt::material_window_model::describe_uniform(std::string_view name) const
{
	uniform_row row;
	row.name = std::string{ name };
	if (declares_parameters(m_program)) {
		const auto found = std::ranges::find_if(m_program->parameters, [&](const rnd::shader_parameter& parameter) {
			return parameter.usable && parameter.name == name;
		});
		if (found != m_program->parameters.end()) {
			row.declared = true;
			row.label = found->label;
			row.range = found->range;
			row.color = found->color;
			row.value = found->default_value;
		}
		return row;
	}
	for (const phong_entry& entry : phong_entries()) {
		if (entry.name == name) {
			row.declared = true;
			row.range = entry.range;
			row.color = entry.color;
			row.value = entry.value;
		}
	}
	return row;
}

std::vector<edt::uniform_row> edt::material_window_model::uniform_rows() const
{
	std::vector<uniform_row> rows;
	const json::value shown = m_document.shown();
	const json::value* field = shown.is_object() ? shown.as_object().if_contains("uniforms") : nullptr;
	const json::value* own_field = m_document.own().if_contains("uniforms");
	const json::object* own_values = own_field ? own_field->if_object() : nullptr;
	if (const json::object* values = field ? field->if_object() : nullptr) {
		for (const auto& member : *values) {
			uniform_row row = describe_uniform(std::string_view{ member.key() });
			row.set = true;
			row.own = own_values && own_values->contains(member.key());
			row.value.clear();
			if (const auto numbers = rnd::uniform_numbers(member.value())) {
				row.value = *numbers;
			} else {
				row.text = json::serialize(member.value());
			}
			rows.push_back(std::move(row));
		}
	}
	const auto listed = [&](std::string_view name) { return std::ranges::any_of(rows, [&](const uniform_row& row) { return row.name == name; }); };
	if (declares_parameters(m_program)) {
		for (const rnd::shader_parameter& parameter : m_program->parameters) {
			if (parameter.usable && !listed(parameter.name)) {
				rows.push_back(describe_uniform(parameter.name));
			}
		}
	} else {
		for (const phong_entry& entry : phong_entries()) {
			if (!listed(entry.name)) rows.push_back(describe_uniform(entry.name));
		}
	}
	return rows;
}

std::string edt::material_window_model::shader_name() const
{
	return m_program ? m_program->display_name() : std::string{};
}

bool edt::material_window_model::set_uniform(std::string_view name, const std::vector<float>& value)
{
	if (name.empty() || value.empty() || value.size() > 4) return false;
	json::value written;
	if (value.size() == 1) {
		written = float_json(value.front());
	} else {
		json::array numbers;
		for (const float number : value) numbers.push_back(float_json(number));
		written = std::move(numbers);
	}
	// "uniforms" is diffed by name (a keyed field): the edit writes this one value into the material, and a value equal to
	// the parent's (an integer and its double too) takes it out again, so the material follows its parent.
	return m_document.edit([&](json::value& shown) {
		if (!shown.is_object()) return false;
		json::value& field = shown.as_object()["uniforms"];
		if (!field.is_object()) field = json::object{};
		json::value& slot = field.as_object()[name];
		if (slot == written) return false;
		slot = written;
		return true;
	});
}

bool edt::material_window_model::toggle(std::string_view name)
{
	if (!is_define_name(name)) return false;
	const bool on = holds(define_names(m_document.shown()), name);
	const auto named = [&](const json::value& entry) { return entry.is_string() && entry_name(entry.as_string()) == name; };
	return write_defines([&](json::array& defines) {
		if (on) {
			for (const json::value& entry : defines) {
				if (named(entry) && skip_blanks(entry.as_string()) != name) m_values.insert_or_assign(std::string{ name }, std::string{ entry.as_string() });
			}
			defines.erase(std::remove_if(defines.begin(), defines.end(), named), defines.end());
			return;
		}
		std::string entry{ name };
		if (const auto known = m_values.find(name); known != m_values.end()) {
			entry = known->second;
		} else {
			// Off here and set by a parent with a value: on again is the parent's entry.
			const json::array inherited = defines_of(m_document.base());
			if (const auto parent = std::ranges::find_if(inherited, named); parent != inherited.end()) entry = std::string_view{ parent->as_string() };
		}
		defines.emplace_back(json::string(entry));
	});
}

std::string edt::material_window_model::add(std::string_view name)
{
	if (!is_define_name(name)) {
		return std::format("'{}' is not a define name: a letter or '_', then letters, digits or '_'", name);
	}
	if (is_compiler_define(name)) {
		return std::format("{} is set by the material compiler", name);
	}
	if (holds(define_names(m_document.shown()), name)) {
		return std::format("{} is on already", name);
	}
	if (!toggle(name)) {
		return std::format("{} could not be added", name);
	}
	add_unique(m_added, name);
	return {};
}

bool edt::material_window_model::remove(std::string_view name)
{
	std::erase(m_added, name);
	if (!holds(define_names(m_document.shown()), name)) return false;
	return toggle(name);
}

bool edt::material_window_model::can_reset_to_inherited() const
{
	return !m_document.parents().empty() && m_document.own().contains("defines");
}

bool edt::material_window_model::reset_to_inherited()
{
	if (!can_reset_to_inherited()) return false;
	m_document.commit_pending();
	// The generic inspector's Reset: a request applied with the edit (apply_resets), one record.
	const bool changed = m_document.edit_marked([](json::value&, const schema_ui::field_origin& origin) {
		origin.requests.resets.emplace_back("/defines");
		return false;
	});
	m_document.commit_pending();
	return changed;
}

const edt::material_shader& edt::material_window_model::shader()
{
	scan();
	return m_shader;
}

void edt::material_window_model::scan()
{
	const std::uint64_t generation = m_document.generation();
	if (m_scanned && !m_scan_pending && m_scan_generation == generation) return;
	// A shader typed in is a sync load per value: the field is read again once its edit is committed.
	m_scan_pending = m_document.has_pending_edit();
	m_scan_generation = generation;
	res::tag tag = m_shader.shader;
	if (!m_has_scan || !m_scan_pending) {
		const json::value shown = m_document.shown();
		tag = shader_of(shown);
	}
	if (m_scanned && tag == m_shader.shader) return;
	m_scanned = true;
	m_has_scan = true;
	++m_scan_serial;
	m_shader = material_shader{};
	m_shader.shader = tag;
	m_program.reset();
	m_shader_files.clear();
	m_source_defines.clear();
	m_shader_names.clear();
	std::vector<res::tag> files;
	const auto watch_file = [&](const res::tag& file) {
		if (std::ranges::find(files, file) == files.end()) files.push_back(file);
	};
	const auto fail = [&](std::string message) {
		if (!m_shader.error.empty()) m_shader.error += '\n';
		m_shader.error += std::move(message);
	};
	res::resource_system* resources = m_services.resources();
	if (tag.is_valid() && !resources) {
		m_shader.error = "the project resources are not available";
	} else if (tag.is_valid()) {
		watch_file(tag);
		const auto program_handle = resources->require_sync<rnd::shader_desc>(tag);
		program_handle.wait();
		if (const std::shared_ptr<rnd::shader_desc> program = program_handle.get()) {
			m_program = program;
			m_shader.vertex = program->vertex;
			m_shader.fragment = program->fragment;
			m_shader.geometry = program->geometry;
		} else {
			fail(std::format("'{}' could not be read: {}", tag.view(), program_handle.error_text()));
		}
		for (const res::tag* stage : { &m_shader.vertex, &m_shader.fragment, &m_shader.geometry }) {
			if (!stage->is_valid()) continue;
			watch_file(*stage);
			add_unique_tag(m_shader_files, *stage);
			const auto text_handle = resources->require_sync<res::text_resource>(*stage);
			text_handle.wait();
			const std::shared_ptr<res::text_resource> text = text_handle.get();
			if (!text) {
				fail(std::format("'{}' could not be read: {}", stage->view(), text_handle.error_text()));
				continue;
			}
			// The shader compiler's expansion: the same files, guards and limits.
			std::string source = text->str();
			std::vector<res::tag> included;
			std::string problems = rnd::expand_includes(source, *stage, *resources, &included);
			for (const res::tag& file : included) {
				watch_file(file);
				add_unique_tag(m_shader_files, file);
			}
			while (problems.ends_with('\n')) problems.pop_back();
			if (!problems.empty()) fail(std::move(problems));
			std::vector<std::string> tested;
			std::vector<std::string> defined;
			std::vector<std::string> fixed;
			scan_names(source, tested, defined, &fixed);
			std::erase_if(tested, [&](const std::string& name) { return holds(defined, name); });
			for (const std::string& name : tested) add_unique(m_shader_names, name);
			for (const std::string& name : fixed) add_unique(m_source_defines, name);
		}
	}
	// Watched also when a read failed: the file that appears or is fixed is read again.
	sync_watches(files);
	if (!m_shader.error.empty()) egLOG_WARN("editor", "material window: {}", m_shader.error);
}

void edt::material_window_model::sync_watches(const std::vector<res::tag>& wanted)
{
	res::resource_system* resources = m_services.writable_resources();
	if (m_watching != resources) {
		unwatch_files();
		m_watching = resources;
	}
	if (!m_watching) return;
	// As data_document: a watcher registered again would miss a signal still waiting for the main thread.
	for (auto it = m_watched.begin(); it != m_watched.end();) {
		if (std::ranges::find(wanted, *it) == wanted.end()) {
			m_watching->unwatch(*it, this);
			it = m_watched.erase(it);
		} else {
			++it;
		}
	}
	for (const res::tag& tag : wanted) {
		if (std::ranges::find(m_watched, tag) != m_watched.end()) continue;
		m_watching->watch(tag, this, [this](const res::tag&) { m_scanned = false; });
		m_watched.push_back(tag);
	}
}

void edt::material_window_model::unwatch_files()
{
	if (m_watching) {
		for (const res::tag& tag : m_watched) m_watching->unwatch(tag, this);
	}
	m_watched.clear();
	m_watching = nullptr;
}

const std::vector<std::string>& edt::material_window_model::expected_defines()
{
	if (m_has_expected && m_expected_generation == m_document.generation() && m_expected_scan == m_scan_serial) return m_expected;
	m_has_expected = true;
	m_expected_generation = m_document.generation();
	m_expected_scan = m_scan_serial;
	const std::vector<std::string> entries = define_entries(m_document.shown());
	m_expected = m_program ? rnd::program_define_entries(m_program->config(entries).cdata) : entries;
	std::ranges::sort(m_expected);
	return m_expected;
}

edt::compile_errors edt::material_window_model::compile_rows(const std::vector<rnd::shader_problem>& problems, const res::tag& preview_tag)
{
	compile_errors out;
	out.sky = is_sky_material(m_shader);
	const std::vector<std::string>& expected = expected_defines();
	const std::string_view document = m_document.source().view();
	const auto row_of = [](const rnd::shader_problem& problem) {
		compile_row row;
		row.problem = problem;
		row.define_set = rnd::format_program_defines(rnd::parse_program_defines(problem.program));
		return row;
	};
	for (const rnd::shader_problem& problem : problems) {
		// A material's own rows: its shader did not load, does not suit the material's queue (#1440) or lacks a pass mode (#1620).
		const bool own_load = (problem.code == "shader/load" || problem.code == rnd::k_no_transparent_path_code
			|| problem.code == rnd::k_no_pass_mode_code) && !problem.program.empty()
			&& (problem.program == document || (preview_tag.is_valid() && problem.program == preview_tag.view()));
		if (own_load) {
			compile_row row = row_of(problem);
			row.define_set.clear();
			merge_row(out.material, std::move(row));
			continue;
		}
		if (std::ranges::find(m_shader_files, problem.file) == m_shader_files.end()) continue;
		compile_row row = row_of(problem);
		std::vector<std::string> set = rnd::parse_program_defines(problem.program);
		std::ranges::sort(set);
		// The pass and skinning defines the compiler adds on its own; the material's set is the rest.
		if (!holds(expected, "OPAQUE")) take_one(set, "OPAQUE");
		if (!holds(expected, rnd::k_alpha_test_define)) take_one(set, rnd::k_alpha_test_define);
		const bool skinned = !holds(expected, "USE_ANIMATION") && take_one(set, "USE_ANIMATION");
		if (set == expected && names_stages_of(problem.program, m_shader)) {
			row.skinned = skinned;
			merge_row(out.material, std::move(row));
		} else {
			if (row.define_set.empty()) row.define_set = "no defines";
			merge_row(out.others, std::move(row));
		}
	}
	for (const rnd::shader_problem& problem : m_preprocessed) {
		compile_row row = row_of(problem);
		row.preprocess = true;
		merge_row(out.material, std::move(row));
	}
	return out;
}

const edt::compile_errors& edt::material_window_model::errors(std::uint64_t generation,
	const std::function<std::vector<rnd::shader_problem>()>& snapshot, const res::tag& preview_tag)
{
	if (m_has_errors && m_errors_generation == generation && m_errors_document == m_document.generation()
		&& m_errors_scan == m_scan_serial && m_errors_runs == m_preprocess_runs && m_errors_preview == preview_tag) {
		return m_errors;
	}
	m_has_errors = true;
	m_errors_generation = generation;
	m_errors_document = m_document.generation();
	m_errors_scan = m_scan_serial;
	m_errors_runs = m_preprocess_runs;
	m_errors_preview = preview_tag;
	m_errors = compile_rows(snapshot ? snapshot() : std::vector<rnd::shader_problem>{}, preview_tag);
	return m_errors;
}

const std::vector<std::string>& edt::material_window_model::pre_check()
{
	if (m_has_pre_check && m_pre_check_generation == m_document.generation() && m_pre_check_scan == m_scan_serial) return m_pre_check;
	m_has_pre_check = true;
	m_pre_check_generation = m_document.generation();
	m_pre_check_scan = m_scan_serial;
	std::vector<std::string>& out = m_pre_check;
	out.clear();
	const auto is_space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
	const auto trim = [&](std::string_view text) {
		while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
		while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
		return text;
	};
	for (const std::string& entry : define_entries(m_document.shown())) {
		std::string_view rest = trim(entry);
		const std::string_view name = take_name(rest);
		if (!name.empty() && rest.starts_with('=')) {
			out.push_back(std::format("'{}': use 'NAME VALUE', not 'NAME=VALUE'", entry));
		} else if (name.empty() || (!rest.empty() && !is_space(rest.front()))) {
			out.push_back(std::format("'{}' does not start with a define name: write NAME or NAME VALUE", entry));
			continue;
		} else if (std::ranges::any_of(trim(rest), is_space)) {
			out.push_back(std::format("'{}': unsupported by the program title format: one value token only", entry));
		}
		if (rnd::is_engine_define(name)) {
			out.push_back(std::format("{} is defined by the engine before the shader's source: the shader does not build", name));
		} else if (is_compiler_define(name)) {
			out.push_back(std::format("{} is set by the material compiler: setting it here changes every pass", name));
		}
		if (m_program) {
			for (const std::string& own : m_program->defines) {
				if (entry_name(own) == name && skip_blanks(own) != skip_blanks(entry)) {
					out.push_back(std::format("'{}' replaces the shader's define '{}'", entry, own));
				}
			}
		}
		if (holds(m_source_defines, name)) {
			out.push_back(std::format("{} is #defined by the shader's source as well: the macro is defined twice", name));
		}
	}
	return out;
}

bool edt::material_window_model::preprocess(std::chrono::steady_clock::time_point now, const rnd::driver::binding_table& bindings)
{
	const std::uint64_t generation = m_document.generation();
	// The same document and scan: the same shader and define set (expected_defines depends on nothing else).
	const bool same_input = m_preprocess_seen && m_preprocess_generation == generation && m_preprocess_scan == m_scan_serial;
	if (!same_input) {
		const std::vector<std::string>& expected = expected_defines();
		const bool changed = !m_preprocess_seen || m_preprocess_scan != m_scan_serial || m_preprocess_shader != m_shader.shader
			|| m_preprocess_defines != expected;
		m_preprocess_seen = true;
		m_preprocess_generation = generation;
		m_preprocess_scan = m_scan_serial;
		if (changed) {
			m_preprocess_shader = m_shader.shader;
			m_preprocess_defines = expected;
			m_preprocessed.clear();
			m_preprocess_pending = true;
			m_preprocess_due = now + preprocess_delay;
			return false;
		}
	}
	if (!m_preprocess_pending || now < m_preprocess_due) return false;
	m_preprocess_pending = false;
	res::resource_system* resources = m_services.resources();
	std::vector<rnd::shader_problem> problems;
	if (m_program && resources) {
		const rnd::shader_config config = m_program->config(define_entries(m_document.shown()));
		problems = rnd::shader_config::load(config.cdata, *resources, bindings).problems;
	}
	m_preprocessed = std::move(problems);
	++m_preprocess_runs;
	return true;
}
