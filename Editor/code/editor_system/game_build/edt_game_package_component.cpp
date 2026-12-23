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
	command.result_schema = json::parse(R"({"type":"object","properties":{"started":{"type":"boolean"}},"required":["started"],"additionalProperties":false})");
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
	if (m_job != 0 && m_ports.jobs.is_running(m_job)) return "a game is being packaged";
	return std::nullopt;
}

bool edt::game_package_component::running() const
{
	return m_building || blocker().has_value();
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

	m_stop = std::stop_source{};
	m_building = true;
	m_ports.problems.clear(k_problem_source);
	// Taken before the module is built: the shipping build must see the same sources.
	const std::string sources = m_ports.sources();
	m_ports.build_module([this, alive = std::weak_ptr<int>(m_alive), output = std::move(output), sources, person](
		const std::optional<std::string>& failed) {
		if (alive.expired()) return;
		module_ready(output, sources, person, failed);
	});
	return action_result::success(json::object{ { "started", true } });
}

void edt::game_package_component::module_ready(const fs::path& output, const std::string& sources, bool person,
	const std::optional<std::string>& failed)
{
	m_building = false;
	if (failed) {
		fail(std::format("the game module was not built or loaded: {}", *failed), person);
		return;
	}
	if (m_stop.stop_requested()) return;
	// An edit made while the module was built would not be in the pack.
	if (auto why = m_ports.unsaved_reason()) {
		fail(*why, person);
		return;
	}
	auto prepared = m_ports.prepare(output, sources);
	if (const std::string* why = std::get_if<std::string>(&prepared)) {
		fail(*why, person);
		return;
	}
	m_job = m_ports.jobs.start(ds::lane::io, { "Package game", "build" }, m_lifetime,
		[work = std::get<package_work>(std::move(prepared)), stop = m_stop](ds::task_context& ctx) {
			// The job's cancel and the window's both stop the pass.
			std::stop_source both = stop;
			const std::stop_callback forward(ctx.stop, [both]() mutable { both.request_stop(); });
			return work(both.get_token(), [&ctx](package_stage stage) {
				const auto index = static_cast<int>(stage);
				ctx.set_progress(static_cast<float>(index) / k_stages, k_stage_names[index]);
			});
		},
		[this, person](ds::task_result<package_result>& result) {
			if (!result.ok()) {
				fail(std::format("the packaging job failed: {}", result.error), person);
				return;
			}
			finished(*result.value, person);
		});
}

void edt::game_package_component::finished(const package_result& result, bool person)
{
	if (result.report) m_ports.problems.set(k_problem_source, package_problems(*result.report));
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
		ImGui::SetNextItemWidth(edt::em(30.0f));
		if (ImGui::InputTextWithHint("Folder", "build/package", buffer, sizeof(buffer))) m_output_text = buffer;
		if (ImGui::Button("Package")) {
			fs::path folder = m_output_text.empty() ? fs::path{} : fs_paths::path_from_utf8(m_output_text);
			if (!folder.empty() && folder.is_relative()) folder = m_ports.project_root / folder;
			const auto package = [this, folder, alive = std::weak_ptr<int>(m_alive)] {
				if (alive.expired()) return;
				const auto build = [this, folder, alive] {
					if (alive.expired()) return;
					if (const auto outcome = start(folder, true); !outcome.ok) {
						m_ports.dialogs.message(message_level::warning, std::format("The game was not packaged: {}", outcome.error));
					}
				};
				if (!m_ports.trusted() && m_ports.ask_trust) m_ports.ask_trust(build);
				else build();
			};
			package();
		}
		ImGui::EndDisabled();
		if (busy) {
			const auto progress = m_job != 0 ? m_ports.jobs.progress(m_job) : std::nullopt;
			ImGui::ProgressBar(progress ? progress->fraction : 0.0f, ImVec2(edt::em(30.0f), 0.0f),
				progress ? progress->note.c_str() : k_stage_names[0]);
			if (ImGui::Button("Cancel")) cancel();
		}
	}
	ImGui::End();
	return true;
}
