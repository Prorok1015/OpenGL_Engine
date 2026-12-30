#include "edt_game_package_component.h"
#include "edt_path_text.h"
#include "edt_project_trust_service.h"
#include "edt_ui_metrics.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_dialog_service.h>
#include <boost/json/object.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <boost/json/parse.hpp>
#include <charconv>
#include <chrono>
#include <future>
#include <imgui.h>
#include <algorithm>
#include <cstddef>
#include <format>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
namespace json = boost::json;

namespace
{
	constexpr const char* k_window = "Package Game##edt_package";
	constexpr int k_stages = 6;
	constexpr const char* k_stage_names[k_stages] = { "Building the game module", "Building the game", "Cooking the resources",
		"Putting the package together", "Trying the packaged game", "Replacing the previous package" };
}

std::vector<edt::problem> edt::package_problems(const gck::cook_report& report)
{
	std::vector<problem> out;
	out.reserve(report.problems.size());
	for (const gck::problem& found : report.problems) {
		problem row;
		row.severity = found.level == gck::severity::error ? problem_severity::error : problem_severity::warning;
		row.file = found.file;
		row.code = std::string(gck::name_of(found.kind));
		row.message = found.json_pointer.empty() ? found.message : std::format("{}: {}", found.json_pointer, found.message);
		std::string chain;
		for (const std::string& step : found.chain) chain += (chain.empty() ? "" : " -> ") + step;
		if (!chain.empty()) row.notes.push_back(std::move(chain));
		out.push_back(std::move(row));
	}
	return out;
}

std::string_view edt::package_pointer(const problem& row)
{
	const std::string_view message = row.message;
	const std::size_t end = message.find(": ");
	return message.starts_with('/') && end != std::string_view::npos ? message.substr(0, end) : std::string_view{};
}

edt::package_node edt::package_node_of(const json::value& document, std::string_view pointer)
{
	package_node out;
	const json::value* node = &document;
	const auto token = [&pointer]() -> std::string_view {
		if (!pointer.starts_with('/')) return {};
		const std::size_t end = pointer.find('/', 1);
		const std::string_view found = pointer.substr(1, end == std::string_view::npos ? std::string_view::npos : end - 1);
		pointer.remove_prefix(end == std::string_view::npos ? pointer.size() : end);
		return found;
	};
	const auto id_of = [](const json::value& holder) -> std::optional<std::uint64_t> {
		const json::object* object = holder.if_object();
		const json::value* id = object ? object->if_contains("__id") : nullptr;
		if (!id || !id->is_string()) return std::nullopt;
		const std::string_view text = id->as_string();
		std::uint64_t value = 0;
		if (std::from_chars(text.data(), text.data() + text.size(), value, 16).ec != std::errc{}) return std::nullopt;
		return value;
	};
	std::string_view name = token();
	for (; name == "worlds" || name == "children"; name = token()) {
		const std::string_view number = token();
		std::size_t index = 0;
		const auto parsed = std::from_chars(number.data(), number.data() + number.size(), index);
		if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) break;
		const json::object* object = node->if_object();
		const json::value* list = object ? object->if_contains(name) : nullptr;
		if (!list || !list->is_array() || index >= list->as_array().size()) break;
		node = &list->as_array()[index];
		if (name == "worlds") {
			out.world = index;
			continue;
		}
		const std::optional<std::uint64_t> id = id_of(*node);
		if (!id) return out;
		out.path.push_back(*id);
	}
	if (name != "components") return out;
	const std::string_view key = token();
	if (key.empty()) return out;
	for (std::size_t at = 0; at < key.size(); ++at) {
		if (key[at] == '~' && at + 1 < key.size()) out.component += key[++at] == '1' ? '/' : '~';
		else out.component += key[at];
	}
	out.field = std::string(pointer);
	out.node_id = id_of(*node).value_or(0);
	return out;
}

bool edt::inside_project(const fs::path& path, const fs::path& project)
{
	std::error_code ec;
	const fs::path resolved = fs::weakly_canonical(path, ec);
	if (ec) return false;
	const fs::path root = fs::weakly_canonical(project, ec);
	if (ec) return false;
	const fs::path relative = resolved.lexically_relative(root);
	return !relative.empty() && relative != "." && *relative.begin() != "..";
}

edt::game_package_component::game_package_component(ports from)
	: m_ports(std::move(from))
{
	cmd::command_desc command;
	command.id = k_action_id;
	command.summary = "Package Game";
	command.category = cmd::agent_category::build;
	command.args_schema = json::parse(R"({"type":"object","properties":{"output":{"type":"string","description":"a folder inside the project; <project>/build/package by default"}},"additionalProperties":false})");
	command.result_schema = json::parse(R"({"type":"object","properties":{"started":{"type":"boolean"},"job":{"type":"integer"}},"required":["started","job"],"additionalProperties":false})");
	command.starts_job = true;
	command.expose_as_tool = true;
	command.mutates = true;
	// Runs the project's CMake code and the built game: as build.game_module.
	command.risk = cmd::danger::deny_by_default;
	command.enabled = [this] { return m_ports.disabled_reason().empty(); };
	command.invoke = [this](const cmd::call& request) {
		std::string output;
		if (const json::value* given = request.args.as_object().if_contains("output")) output = std::string(given->as_string());
		const bool person = request.from.kind == cmd::origin_kind::ui;
		fs::path folder = output.empty() ? fs::path{} : fs_paths::path_from_utf8(output);
		if (!folder.empty() && folder.is_relative()) folder = m_ports.project_root / folder;
		return start(std::move(folder), person);
	};

	action_ui ui;
	ui.label = "Package Game...";
	ui.menu_path = "Build";
	ui.disabled_reason = [this] { return m_ports.disabled_reason(); };
	ui.activate = [this] { open_window(); };
	m_action = m_ports.actions.add(std::move(command), std::move(ui));
}

edt::game_package_component::~game_package_component()
{
	m_stop.request_stop();
}

std::optional<std::string> edt::game_package_component::blocker() const
{
	if (running() && !m_loading) return "a game is being packaged";
	return std::nullopt;
}

bool edt::game_package_component::running() const
{
	return m_job != 0 && m_ports.jobs.is_running(m_job);
}

void edt::game_package_component::cancel()
{
	m_stop.request_stop();
}

edt::action_result edt::game_package_component::start(fs::path output, bool person)
{
	if (const std::string reason = m_ports.disabled_reason(); !reason.empty()) return action_result::failure("disabled", reason);
	if (running()) return action_result::failure("busy", "A game is being packaged already");
	if (auto why = m_ports.busy_reason()) return action_result::failure("busy", *why);
	if (!person) {
		if (!m_ports.trusted()) return action_result::failure(cmd::codes::denied, std::string(k_untrusted_project_error));
		if (!output.empty() && !inside_project(output, m_ports.project_root)) {
			return action_result::failure("invalid_args", "An agent packages into a folder inside the project only");
		}
	}
	if (auto why = m_ports.unsaved_reason()) return action_result::failure(cmd::codes::needs_input, *why);
	auto checked = m_ports.precheck(output);
	if (const std::string* why = std::get_if<std::string>(&checked)) return action_result::failure("refused", *why);

	m_stop = std::stop_source{};
	m_ports.problems.clear(k_problem_source);
	if (m_ports.started) m_ports.started();
	// Taken before the module is built: the shipping build must see the same sources.
	const std::string sources = m_ports.sources();
	// What the job asks of the main thread; `alive` there, for this component may be gone by then.
	const auto load = [this, alive = std::weak_ptr<int>(m_alive), output, sources](std::stop_token stop,
		const std::shared_ptr<std::promise<std::variant<package_work, std::string>>>& answer) {
		if (alive.expired() || stop.stop_requested()) {
			answer->set_value(std::string("cancelled"));
			return;
		}
		// An edit made while the module was built would not be in the pack.
		if (auto why = m_ports.unsaved_reason()) {
			answer->set_value(*why);
			return;
		}
		m_loading = true;
		answer->set_value(m_ports.prepare(output, sources));
		m_loading = false;
	};
	m_job = m_ports.jobs.start(ds::lane::io, { "Package game", "build" }, m_lifetime,
		[build = m_ports.build_module, post_main = m_ports.post_main, load, stop = m_stop,
			held = std::get<std::shared_ptr<void>>(std::move(checked))](ds::task_context& ctx) {
			// The job's cancel and the window's both stop the pass.
			std::stop_source both = stop;
			const std::stop_callback forward(ctx.stop, [both]() mutable { both.request_stop(); });
			const std::stop_token token = both.get_token();
			const auto progress = [&ctx](package_stage stage) {
				const auto index = static_cast<int>(stage);
				ctx.set_progress(static_cast<float>(index) / k_stages, k_stage_names[index]);
			};
			const auto ended = [&token](int code, std::string why) {
				package_result result;
				result.code = code;
				result.cancelled = token.stop_requested();
				result.message = std::move(why);
				return result;
			};
			progress(package_stage::module_build);
			std::vector<problem> problems;
			const std::string failed = build(token, problems);
			if (token.stop_requested()) return ended(k_package_refused, "the packaging was cancelled");
			if (!failed.empty()) {
				package_result result = ended(k_package_build, failed);
				result.build_problems = std::move(problems);
				return result;
			}

			auto answer = std::make_shared<std::promise<std::variant<package_work, std::string>>>();
			auto ready = answer->get_future();
			post_main([load, token, answer] { load(token, answer); });
			// The editor going away cancels the job and waits for it: the main thread does not run what was posted then.
			while (ready.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
				if (token.stop_requested()) return ended(k_package_refused, "the packaging was cancelled");
			}
			auto prepared = ready.get();
			if (const std::string* why = std::get_if<std::string>(&prepared)) return ended(k_package_build, *why);
			return std::get<package_work>(prepared)(token, progress);
		},
		[this, person](ds::task_result<package_result>& result) {
			if (!result.ok()) {
				fail(std::format("the packaging job failed: {}", result.error), person);
				return;
			}
			finished(*result.value, person);
		});
	return action_result::success(json::object{ { "started", true }, { "job", m_job } });
}

void edt::game_package_component::package_by_person(const fs::path& folder)
{
	const auto package = [this, folder, alive = std::weak_ptr<int>(m_alive)] {
		if (alive.expired()) return;
		if (const auto outcome = start(folder, true); !outcome.ok) {
			m_ports.dialogs.message(message_level::warning, std::format("The game was not packaged: {}", outcome.error));
		}
	};
	const auto trusted_then_package = [this, package, alive = std::weak_ptr<int>(m_alive)] {
		if (alive.expired()) return;
		if (!m_ports.trusted() && m_ports.ask_trust) m_ports.ask_trust(package);
		else package();
	};
	if (const auto unsaved = m_ports.unsaved_reason()) {
		m_ports.dialogs.choose("Package Game", std::format("The package is made from the saved files: {}.", *unsaved),
			{ "Save All and Package", "Cancel" },
			[this, trusted_then_package, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> picked) {
				if (alive.expired() || !picked || *picked != 0) return;
				m_ports.save_all();
				// What could not be saved without a question stays unsaved: start() says what.
				trusted_then_package();
			});
		return;
	}
	trusted_then_package();
}

void edt::game_package_component::finished(const package_result& result, bool person)
{
	if (result.report || !result.build_problems.empty()) {
		std::vector<problem> rows = result.report ? package_problems(*result.report) : std::vector<problem>{};
		rows.insert(rows.end(), result.build_problems.begin(), result.build_problems.end());
		m_ports.problems.set(k_problem_source, std::move(rows));
	}
	if (result.cancelled) {
		egLOG_INFO("project/package", "{}", result.message);
		return;
	}
	if (result.code != k_package_done) {
		fail(result.message, person);
		return;
	}
	egLOG_INFO("project/package", "{}", result.message);
	if (person) m_ports.dialogs.message(message_level::info, result.message);
}

void edt::game_package_component::fail(const std::string& why, bool person)
{
	egLOG_WARN("project/package", "the game was not packaged: {}", why);
	if (m_ports.problems.list().empty() || std::ranges::none_of(m_ports.problems.list(),
			[](const sourced_problem& row) { return row.source == k_problem_source && row.item.severity == problem_severity::error; })) {
		std::vector<problem> rows;
		rows.push_back({});
		rows.back().message = why;
		m_ports.problems.set(k_problem_source, std::move(rows));
	}
	if (person) m_ports.dialogs.message(message_level::error, std::format("The game was not packaged: {}", why));
}

void edt::game_package_component::open_window()
{
	m_window_open = true;
	if (m_window_registered || !m_ports.show_window) return;
	m_window_registered = true;
	m_ports.show_window("edt/package_game", [this, alive = std::weak_ptr<int>(m_alive)] {
		return !alive.expired() && draw();
	});
}

bool edt::game_package_component::draw()
{
	if (!m_window_open) {
		m_window_registered = false;
		return false;
	}
	if (ImGui::Begin(k_window, &m_window_open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse
			| ImGuiWindowFlags_NoSavedSettings)) {
		const bool busy = running();
		ImGui::BeginDisabled(busy);
		char buffer[1024] = {};
		m_output_text.copy(buffer, std::min(m_output_text.size(), sizeof(buffer) - 1));
		ImGui::SetNextItemWidth(edt::em(300.0f));
		if (ImGui::InputTextWithHint("Folder", "build/package", buffer, sizeof(buffer))) m_output_text = buffer;
		if (ImGui::Button("Package")) {
			fs::path folder = m_output_text.empty() ? fs::path{} : fs_paths::path_from_utf8(m_output_text);
			if (!folder.empty() && folder.is_relative()) folder = m_ports.project_root / folder;
			package_by_person(folder);
		}
		ImGui::EndDisabled();
		if (busy) {
			const auto progress = m_job != 0 ? m_ports.jobs.progress(m_job) : std::nullopt;
			ImGui::ProgressBar(progress ? progress->fraction : 0.0f, ImVec2(edt::em(300.0f), 0.0f),
				progress ? progress->note.c_str() : k_stage_names[0]);
			if (ImGui::Button("Cancel")) cancel();
		}
	}
	ImGui::End();
	return true;
}
