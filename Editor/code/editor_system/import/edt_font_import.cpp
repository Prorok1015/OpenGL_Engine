#include "edt_font_import.h"

#if SNK_HAS_FREETYPE

#include "edt_file_menu.h"
#include "edt_model_import_limits.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/editor/edt_job_service.h>
#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/platform/plt_beneath.h>
#include <snk/render/text/rnd_font_desc.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_free_name.h>
#include <snk/resource/res_pretty_json.h>
#include <algorithm>
#include <array>
#include <boost/json/serialize.hpp>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;

static_assert(edt::k_font_file_limit == fnt::k_max_font_file_bytes, "the import takes the files the font adapter loads, no more and no fewer");

namespace
{
	using edt::import_support::extension_of;
	using edt::import_support::from_utf8;
	using edt::import_support::joined;
	using edt::import_support::name_held;
	using edt::import_support::shown;
	using edt::import_support::size_text;
	using edt::import_support::write_new;

	bool known_extension(std::string_view extension)
	{
		const auto& known = edt::font_importer::k_extensions;
		return std::ranges::find(known, extension) != std::end(known);
	}

	// The name of a font file without its extension: the `.font.desc` is named by it.
	std::string stem_of(const std::string& name)
	{
		const std::string extension = extension_of(name);
		return extension.empty() ? name : name.substr(0, name.size() - extension.size());
	}

	edt::import_support::source_state state_of(const edt::font_import_plan& plan)
	{
		return { plan.source, plan.size, plan.modified, plan.id, plan.stamp };
	}

	// In the order they are written.
	std::vector<std::string> relatives_of(const edt::font_import_plan& plan)
	{
		return { std::string(plan.meta.relative()), std::string(plan.desc_meta.relative()),
			std::string(plan.font.relative()), std::string(plan.desc.relative()) };
	}

	// The first bytes of the file tell what it is, before anything reads the rest: a TrueType font (00 01 00 00, or "true"), a CFF font ("OTTO")
	// or a collection ("ttcf") the font library does not take.
	std::string container_problem(std::span<const std::byte> bytes)
	{
		const auto tag_is = [&bytes](const char (&tag)[5]) {
			return bytes.size() >= 4 && std::equal(bytes.begin(), bytes.begin() + 4, tag, [](std::byte a, char b) { return static_cast<char>(a) == b; });
		};
		if (tag_is("OTTO")) {
			return "the font has CFF outlines, which are not supported (the font library has the TrueType driver only)";
		}
		if (tag_is("ttcf")) {
			return "a font collection (.ttc) is not supported: import one font file";
		}
		const bool true_type = bytes.size() >= 12 && ((bytes[0] == std::byte{ 0 } && bytes[1] == std::byte{ 1 } && bytes[2] == std::byte{ 0 } && bytes[3] == std::byte{ 0 }) || tag_is("true"));
		return true_type ? std::string{} : std::string{ "the file is not a TrueType font" };
	}

	struct job_inputs
	{
		edt::font_import_plan plan;
		std::vector<fs::path> layers;
		fs::path top;
		std::function<bool(std::string_view)> fail_step;
		bool agent = false;
		edt::source_volume_ports volumes;
	};

	json::value run_import(const job_inputs& in, ds::task_context& ctx)
	{
		ctx.throw_if_stopped();
		if (in.agent) {
			const std::string why = edt::agent_source_path_problem(fs_paths::utf8_of(in.plan.source), in.volumes);
			if (!why.empty()) throw std::runtime_error(why);
		}
		ctx.set_progress(0.f, "Reading the font");
		const std::vector<std::byte> bytes = edt::import_support::read_checked_source(state_of(in.plan), in.agent ? &in.volumes : nullptr);
		ctx.set_progress(0.3f, "Reading the font's tables");
		std::vector<std::string> warnings;
		if (const std::string why = edt::font_importer::font_problem(bytes, &warnings); !why.empty()) {
			throw std::runtime_error(why);
		}
		ctx.throw_if_stopped();
		// A name may have been taken since the question: the writes refuse it anyway, this says which.
		for (const std::string& relative : relatives_of(in.plan)) {
			if (const auto held = name_held(in.layers, relative)) {
				throw std::runtime_error(held->second + ": nothing was written");
			}
		}
		ctx.set_progress(0.8f, "Writing the files");
		const edt::font_import_written written = edt::font_importer::write_files(in.top, in.plan, bytes, in.fail_step);
		if (!written.ok()) throw std::runtime_error(written.error);
		json::array notes;
		for (std::string& warning : warnings) notes.emplace_back(std::move(warning));
		return json::object{ { "font", std::string(written.font.view()) }, { "resource", std::string(written.meta.view()) },
			{ "desc", std::string(written.desc.view()) }, { "desc_resource", std::string(written.desc_meta.view()) },
			{ "guid", res::to_text(written.guid) }, { "desc_guid", res::to_text(written.desc_guid) }, { "warnings", std::move(notes) } };
	}

	std::string call_key(const edt::font_import_request& request, const cmd::origin& caller)
	{
		const std::string folder = request.folder ? "=" + *request.folder : std::string{ "-" };
		return std::format("{}:{}|{}:{}|{}:{}|{}:{}", caller.session.size(), caller.session, request.path.size(), request.path,
			folder.size(), folder, request.name.size(), request.name);
	}
}

json::object edt::font_importer::font_desc_json(const res::tag& font, const res::asset_id& guid)
{
	return json::object{ { "__type", std::string(rnd::font_desc::__type) }, { "__version", std::int64_t{ 1 } },
		{ "source", json::object{ { "guid", res::to_text(guid) }, { "path", std::string(font.view()) } } } };
}

json::object edt::font_importer::font_settings_json()
{
	return json::object{ { "version", k_font_settings_version }, { "face_index", std::int64_t{ 0 } } };
}

bool edt::font_import_plan::same_as(const font_import_plan& other) const
{
	return folder == other.folder && name == other.name && font == other.font && meta == other.meta && desc == other.desc
		&& desc_meta == other.desc_meta;
}

edt::font_importer::font_importer(job_service& jobs, font_import_options options)
	: m_jobs(jobs), m_options(std::move(options))
{
}

edt::font_importer::~font_importer() = default;

bool edt::font_importer::running() const
{
	return m_job != 0 && m_jobs.is_running(m_job);
}

std::chrono::steady_clock::time_point edt::font_importer::now() const
{
	return m_options.now ? m_options.now() : std::chrono::steady_clock::now();
}

edt::source_volume_ports edt::font_importer::volumes() const
{
	source_volume_ports ports;
	ports.drive_type = m_options.drive_type;
	ports.mount_table = m_options.mount_table;
	return ports;
}

void edt::font_importer::remember(std::string key, std::string session, std::string ticket, font_import_plan plan)
{
	const auto at = now();
	std::erase_if(m_shown, [&](const shown_plan& item) { return item.key == key || at - item.at > k_shown_lifetime; });
	const auto of_session = [&](const shown_plan& item) { return item.session == session; };
	if (static_cast<std::size_t>(std::ranges::count_if(m_shown, of_session)) >= k_max_shown) {
		m_shown.erase(std::ranges::find_if(m_shown, of_session));
	}
	m_shown.push_back({ std::move(key), std::move(session), std::move(ticket), std::move(plan), at });
}

std::optional<edt::font_import_plan> edt::font_importer::take(const std::string& key, std::string_view ticket)
{
	const auto at = now();
	std::erase_if(m_shown, [&](const shown_plan& item) { return at - item.at > k_shown_lifetime; });
	const auto found = std::ranges::find_if(m_shown, [&](const shown_plan& item) { return item.key == key; });
	if (found == m_shown.end()) return std::nullopt;
	const bool same_ticket = found->ticket == ticket;
	font_import_plan plan = std::move(found->plan);
	m_shown.erase(found);
	if (!same_ticket) return std::nullopt;
	return plan;
}

edt::font_import_plan edt::font_importer::resolve(const font_import_request& request, bool person) const
{
	font_import_plan plan;
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	if (!m_options.project_open || !m_options.project_open()) return refuse(cmd::codes::disabled, "no project is open");
	if (request.path.empty()) return refuse(cmd::codes::invalid_args, "the source path is empty");
	// A person may pick a file on a share in the native dialog; an agent's source stays on a local disk.
	if (!person) {
		if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
			return refuse(cmd::codes::invalid_args, std::move(why));
		}
	}
	const fs::path given = from_utf8(request.path);
	if (!given.is_absolute()) {
		return refuse(cmd::codes::invalid_args, "the source must be an absolute path to a font file");
	}
	// Nothing on the way to an agent's source is followed: a link is refused where it is, before any stat goes through.
	if (!person) {
		std::string why;
		const fs::path spelled = agent_source_spelled(given, volumes(), why);
		if (!why.empty()) return refuse(cmd::codes::invalid_args, std::move(why));
		return resolve_for_agent(request, spelled, plan);
	}
	resolve_person_source(request.path, plan);
	if (!plan.ok()) return plan;
	plan_targets(request, fs_paths::utf8_of(plan.source.filename()), plan);
	return plan;
}

void edt::font_importer::resolve_person_source(const std::string& path, font_import_plan& plan) const
{
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
	};
	const fs::path given = from_utf8(path);
	std::error_code ec;
	const fs::file_status status = fs::symlink_status(given, ec);
	if (ec || status.type() == fs::file_type::not_found) {
		return refuse(cmd::codes::not_found, "no such file: " + shown(path));
	}
	if (status.type() == fs::file_type::symlink) {
		return refuse(cmd::codes::invalid_args, "the source is a link: name the file itself");
	}
	if (status.type() != fs::file_type::regular) {
		return refuse(cmd::codes::invalid_args, "the source is not a regular file");
	}
	if (!known_extension(extension_of(fs_paths::utf8_of(given.filename())))) {
		return refuse(cmd::codes::invalid_args, "the source is not a font file this import takes (.ttf or .otf)");
	}
	const fs::path resolved = fs::canonical(given, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the source path cannot be resolved");
	if (fs::symlink_status(resolved, ec).type() != fs::file_type::regular) {
		return refuse(cmd::codes::invalid_args, "the source is not a regular file");
	}
	plan.source = resolved;
	plan.on_disk = true;
	plan.size = fs::file_size(resolved, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the size of the source cannot be read");
	if (plan.size == 0) return refuse(cmd::codes::invalid_args, "the source file is empty");
	const std::uintmax_t limit = m_options.max_person_bytes;
	if (plan.size > limit) {
		return refuse(cmd::codes::invalid_args, std::format("the font of {} exceeds {} for an import ({})",
			size_text(plan.size), limit_text(limit), k_step_source));
	}
	plan.modified = fs::last_write_time(resolved, ec);
	if (ec) return refuse(cmd::codes::invalid_args, "the time of the source cannot be read");
	plan.id = file_id_of(resolved);
	if (!plan.id.valid) return refuse(cmd::codes::invalid_args, "the identity of the source on the disk cannot be read");
	// A person sees at once, in the window, that the file is no font the import takes: four bytes, not the whole file. An agent's source
	// is not looked at before a person approved it; the job reads it once and judges it again.
	std::array<std::byte, 12> head{};
	std::size_t read = 0;
	{
		std::ifstream in(resolved, std::ios::binary);
		in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
		read = static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0));
	}
	if (std::string why = container_problem(std::span<const std::byte>(head.data(), read)); !why.empty()) {
		return refuse(cmd::codes::invalid_args, std::move(why));
	}
}

edt::font_import_plan edt::font_importer::resolve_for_agent(const font_import_request& request, const fs::path& given,
	font_import_plan& plan) const
{
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	if (!known_extension(extension_of(fs_paths::utf8_of(given.filename())))) {
		return refuse(cmd::codes::invalid_args, "the source is not a font file this import takes (.ttf or .otf)");
	}
	// Judged by the handle the walk opens (#1412): nothing is looked at by the path, which a swap could redirect.
	const fs::path source = given.lexically_normal();
	std::chrono::nanoseconds settle = k_stamp_settle_margin;
	const agent_file_read stamped = read_agent_stamp_settled(source, volumes(), settle);
	if (stamped.missing) return refuse(cmd::codes::not_found, "no such file: " + shown(request.path));
	if (!stamped.problem.empty()) return refuse(cmd::codes::invalid_args, stamped.problem);
	plan.source = source;
	plan.on_disk = true;
	plan.size = stamped.stamp->size;
	plan.stamp = stamped.stamp;
	if (plan.size == 0) return refuse(cmd::codes::invalid_args, "the source file is empty");
	if (plan.size > m_options.max_agent_bytes) {
		return refuse(cmd::codes::invalid_args, std::format("the font of {} exceeds {} for an agent's import ({})",
			size_text(plan.size), limit_text(m_options.max_agent_bytes), k_step_source));
	}
	plan_targets(request, fs_paths::utf8_of(source.filename()), plan);
	return plan;
}

edt::font_import_plan edt::font_importer::text_plan(const font_import_request& request) const
{
	font_import_plan plan;
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
		return plan;
	};
	if (!m_options.project_open || !m_options.project_open()) return refuse(cmd::codes::disabled, "no project is open");
	if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
		return refuse(cmd::codes::invalid_args, std::move(why));
	}
	const fs::path given = from_utf8(request.path);
	if (!given.is_absolute()) {
		return refuse(cmd::codes::invalid_args, "the source must be an absolute path to a font file");
	}
	const std::string source_name = fs_paths::utf8_of(given.filename());
	if (!known_extension(extension_of(source_name))) {
		return refuse(cmd::codes::invalid_args, "the source is not a font file this import takes (.ttf or .otf)");
	}
	plan.source = given;
	plan_targets(request, source_name, plan);
	return plan;
}

void edt::font_importer::plan_targets(const font_import_request& request, std::string_view source_name, font_import_plan& plan) const
{
	const auto refuse = [&plan](const char* code, std::string why) {
		plan.code = code;
		plan.error = std::move(why);
	};
	const std::string source_extension = extension_of(source_name);
	std::string name = request.name.empty() ? std::string(source_name) : request.name;
	if (!request.name.empty() && !known_extension(extension_of(name))) name += source_extension;
	if (extension_of(name) != source_extension) {
		return refuse(cmd::codes::invalid_args,
			std::format("the name '{}' has another extension than the source ({})", shown(name), source_extension));
	}
	if (const agent_level_path checked = check_agent_name(name); !checked.ok()) {
		return refuse(cmd::codes::invalid_args, "the name: " + checked.error);
	}
	if (res::is_skipped_asset_name(name, false)) {
		return refuse(cmd::codes::invalid_args, "the asset list hides a name like this (a leading dot, a temporary file)");
	}
	plan.name = name;
	if (!request.folder) {
		plan.folder = std::string(k_font_default_folder);
	} else if (!request.folder->empty()) {
		const agent_level_path folder = check_agent_folder(*request.folder);
		if (!folder.ok()) return refuse(cmd::codes::invalid_args, "the folder: " + folder.error);
		plan.folder = folder.path;
	}
	const std::string relative = joined(plan.folder, plan.name);
	const std::string desc = joined(plan.folder, stem_of(plan.name) + std::string(k_font_desc_suffix));
	const agent_level_path whole = check_agent_level_path(desc);
	if (!whole.ok()) {
		return refuse(cmd::codes::invalid_args, "the path: " + whole.error);
	}
	plan.font = res::tag::make(relative);
	plan.meta = res::tag::make(relative + std::string(res::asset_meta_suffix));
	plan.desc = res::tag::make(desc);
	plan.desc_meta = res::tag::make(desc + std::string(res::asset_meta_suffix));

	// The project's own layers: looking at them is no look at the source.
	const std::vector<fs::path> layers = m_options.resource_layers ? m_options.resource_layers() : std::vector<fs::path>{};
	for (const std::string& target : relatives_of(plan)) {
		if (auto held = name_held(layers, target)) return refuse(held->first, std::move(held->second));
	}
	if (m_options.blocker) {
		if (std::optional<std::string> why = m_options.blocker()) return refuse(cmd::codes::busy, *why);
	}
	if (running()) return refuse(cmd::codes::busy, "a font import is already running");
}

std::optional<std::string> edt::font_importer::describe(const font_import_request& request, const cmd::origin& caller,
	std::string_view ticket)
{
	const bool person = caller.kind == cmd::origin_kind::ui;
	font_import_plan plan = person ? resolve(request, true) : text_plan(request);
	if (!plan.ok()) return "This request will be refused: " + text_escape::escaped_message(plan.error, 1024);
	const std::string size = plan.on_disk ? size_text(plan.size) : std::string{ "(its size is read once approved)" };
	std::string text = std::format("Import the font file\n  {}\n  {}\ninto the project as\n  {}  (the bytes as they are)\n"
		"  {}  (importer font)\n  {}  (its default settings)\n  {}  (the desc's ID)\nNothing is overwritten.",
		shown(fs_paths::generic_utf8_of(plan.source)), size, shown(plan.font.view()), shown(plan.meta.view()),
		shown(plan.desc.view()), shown(plan.desc_meta.view()));
	remember(call_key(request, caller), caller.session, std::string(ticket), std::move(plan));
	return text;
}

edt::font_importer::started edt::font_importer::start(const font_import_request& request, const cmd::origin& caller,
	std::string_view ticket)
{
	// A person's own call is the approval. Anyone else needs the plan describe remembered for exactly this call (see image_importer::start):
	// without it nothing is looked at; with it, the source is looked at on the disk here for the first time, after the text rule once more.
	const bool person = caller.kind == cmd::origin_kind::ui;
	std::optional<font_import_plan> shown_plan;
	if (!person) {
		shown_plan = take(call_key(request, caller), ticket);
		if (!shown_plan) {
			return { 0, cmd::codes::denied, "this import was not shown to a person or described before it ran, "
				"its approval was given for another question, or that is too old: ask again" };
		}
		if (std::string why = agent_source_path_problem(request.path, volumes()); !why.empty()) {
			return { 0, cmd::codes::invalid_args, std::move(why) };
		}
	}
	font_import_plan plan = resolve(request, person);
	if (!plan.ok()) return { 0, plan.code, plan.error };
	if (shown_plan && !shown_plan->same_as(plan)) {
		return { 0, cmd::codes::denied, "the files to write are not the ones a person was shown: ask again" };
	}
	job_inputs inputs;
	inputs.layers = m_options.resource_layers ? m_options.resource_layers() : std::vector<fs::path>{};
	inputs.top = m_options.resources_path ? m_options.resources_path() : fs::path{};
	inputs.fail_step = m_options.fail_step;
	inputs.agent = !person;
	inputs.volumes = volumes();
	inputs.plan = std::move(plan);
	if (inputs.top.empty()) return { 0, cmd::codes::disabled, "no project is open" };
	std::vector<res::tag> tags{ inputs.plan.meta, inputs.plan.desc_meta, inputs.plan.font, inputs.plan.desc };
	std::string label = "Import " + inputs.plan.name;
	m_job = m_jobs.start_with_result(ds::lane::compute, { std::move(label), "import" }, m_lifetime,
		[inputs = std::move(inputs)](ds::task_context& ctx) -> json::value { return run_import(inputs, ctx); },
		[this, tags = std::move(tags)](ds::task_result<json::value>& result) {
			if (!result.ok()) return;
			if (result.value != nullptr && result.value->is_object()) {
				if (const json::value* notes = result.value->as_object().if_contains("warnings"); notes != nullptr && notes->is_array()) {
					for (const json::value& note : notes->as_array()) {
						if (note.is_string()) egLOG_WARN("font", "import of {}: {}", tags[2].view(), std::string_view(note.as_string()));
					}
				}
			}
			if (m_options.written) m_options.written(tags);
		});
	return { m_job, {}, {} };
}

std::string edt::font_importer::font_problem(std::span<const std::byte> bytes, std::vector<std::string>* warnings)
{
	if (bytes.empty()) return "the font file is empty";
	if (bytes.size() > fnt::k_max_font_file_bytes) {
		return std::format("the font file of {} exceeds {} (the most a font may have)", size_text(bytes.size()), limit_text(fnt::k_max_font_file_bytes));
	}
	if (std::string why = container_problem(bytes); !why.empty()) return why;
	std::vector<rnd::codepoint_range> ranges;
	const std::vector<std::string> charset = rnd::default_font_charset();
	if (const auto problem = rnd::parse_font_charset(charset, ranges)) {
		return "the default character set is not valid: " + problem->message;
	}
	const std::optional<rnd::font_metrics_table> table = fnt::build_font_metrics(bytes, 0, ranges);
	if (!table) {
		return "the font cannot be read: it is no scalable TrueType font the font library opens, has no Unicode charmap, or is damaged";
	}
	if (table->glyphs.empty() || table->cmap.empty()) {
		return "the font has no glyphs";
	}
	if (warnings) {
		if (table->kerning_left_out) {
			warnings->push_back("a kerning table of the font is damaged or asks for more work than a real font does: its kerning is left out");
		}
		const bool any = std::ranges::any_of(ranges, [&table](const rnd::codepoint_range& range) {
			for (char32_t codepoint = range.first; codepoint <= range.last; ++codepoint) {
				if (table->glyph_of(codepoint) != 0) return true;
			}
			return false;
		});
		if (!any) warnings->push_back("the font has no glyph of the default character set (Latin, Cyrillic and common signs)");
	}
	return {};
}

edt::font_import_written edt::font_importer::write_files(const fs::path& top, const font_import_plan& plan,
	std::span<const std::byte> bytes, const std::function<bool(std::string_view)>& fail_step)
{
	font_import_written out;
	out.font = plan.font;
	out.meta = plan.meta;
	out.desc = plan.desc;
	out.desc_meta = plan.desc_meta;
	out.guid = res::generate_asset_id();
	out.desc_guid = res::generate_asset_id();
	if (top.empty()) {
		out.error = "no project is open";
		return out;
	}

	res::asset_meta meta;
	meta.guid = out.guid;
	meta.importer = std::string(k_font_importer);
	meta.settings = font_settings_json();
	const std::string meta_text = res::write_asset_meta(meta);
	// The desc's own ID: an output of the import, not a recipe, so no importer and no settings.
	res::asset_meta desc_meta;
	desc_meta.guid = out.desc_guid;
	const std::string desc_meta_text = res::write_asset_meta(desc_meta);
	const std::vector<std::byte> desc_bytes = res::pretty_json_bytes(font_desc_json(plan.font, out.guid));

	const std::vector<fs::path> roots{ top };
	const auto private_text = [&](std::string text) {
		return shown(without_paths(std::move(text), roots, plan.source));
	};
	const fs::path folder = fs_paths::path_from_utf8(plan.folder);
	platform::beneath::pinned_root pinned{ top };
	if (!plan.folder.empty()) {
		if (std::string error = platform::beneath::make_folders_beneath(pinned, folder); !error.empty()) {
			out.error = std::format("the folder res://{} cannot be made: {}", shown(plan.folder), private_text(error));
			return out;
		}
	}
	struct step
	{
		std::string_view name;
		const res::tag* tag;
		std::span<const std::byte> data;
	};
	// The sidecars first: the asset database, seeing the font or the desc, finds its ID and makes none.
	const std::array<step, 4> steps = { step{ "meta", &plan.meta, std::as_bytes(std::span(meta_text)) },
		step{ "desc_meta", &plan.desc_meta, std::as_bytes(std::span(desc_meta_text)) },
		step{ "font", &plan.font, bytes }, step{ "desc", &plan.desc, desc_bytes } };
	std::vector<fs::path> written;
	for (const step& item : steps) {
		const fs::path leaf = fs_paths::path_from_utf8(std::string(item.tag->relative())).filename();
		std::string error = fail_step && fail_step(item.name) ? std::string{ "a test failed this write" }
			: write_new(pinned, top, folder, leaf, item.data);
		if (!error.empty()) {
			out.error = std::format("{} was not written: {}", shown(item.tag->view()), private_text(error));
			for (auto made = written.rbegin(); made != written.rend(); ++made) {
				if (std::string left = platform::beneath::remove_beneath(pinned, folder, *made, true); !left.empty()) {
					out.error += std::format("; {} could not be taken back: {}", shown(fs_paths::utf8_of(*made)),
						private_text(left));
				}
			}
			return out;
		}
		written.push_back(leaf);
	}
	return out;
}

void edt::font_import_form::open(std::string folder, fs::path source)
{
	m_folder = std::move(folder);
	m_source = std::move(source);
	m_name = fs_paths::utf8_of(m_source.filename());
	m_error.clear();
	check();
}

void edt::font_import_form::set_name(std::string name)
{
	if (name == m_name) {
		return;
	}
	m_name = std::move(name);
	m_error.clear();
	check();
}

edt::font_import_request edt::font_import_form::request() const
{
	font_import_request out;
	out.path = fs_paths::utf8_of(m_source);
	out.folder = m_folder;
	out.name = m_name;
	return out;
}

void edt::font_import_form::check()
{
	m_plan = m_importer.resolve(request(), true);
	m_problem = m_plan.error;
}

std::vector<std::string> edt::font_import_form::final_names() const
{
	if (!m_plan.ok() || !m_plan.font.is_valid()) {
		return {};
	}
	return { std::string(m_plan.font.view()), std::string(m_plan.meta.view()), std::string(m_plan.desc.view()),
		std::string(m_plan.desc_meta.view()) };
}

std::optional<std::uint64_t> edt::font_import_form::submit()
{
	if (m_source.empty()) {
		return std::nullopt;
	}
	const font_importer::started started = m_importer.start(request(), cmd::origin::ui());
	if (!started.ok()) {
		m_error = started.error;
		check();
		return std::nullopt;
	}
	m_error.clear();
	return started.job;
}

#endif
