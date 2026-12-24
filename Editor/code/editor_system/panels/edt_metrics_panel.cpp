#include "edt_metrics_panel.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>
#include <boost/json/array.hpp>
#include <imgui.h>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	const json::object* object_of(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found ? found->if_object() : nullptr;
	}

	double number_of(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found && found->is_number() ? found->to_number<double>() : 0.0;
	}

	long long count_of(const json::object& from, std::string_view key)
	{
		return static_cast<long long>(number_of(from, key));
	}

	const char* text_of(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found && found->is_string() ? found->as_string().c_str() : "";
	}

	void draw_rows(const char* id, const char* name_header, const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		const json::array* rows = found ? found->if_array() : nullptr;
		if (!rows || rows->empty()) {
			ImGui::TextDisabled("Nothing was measured");
			return;
		}
		constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
		if (ImGui::BeginTable(id, 4, flags)) {
			ImGui::TableSetupColumn(name_header);
			ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, edt::em(70.f));
			ImGui::TableSetupColumn("worst", ImGuiTableColumnFlags_WidthFixed, edt::em(70.f));
			ImGui::TableSetupColumn("calls", ImGuiTableColumnFlags_WidthFixed, edt::em(60.f));
			ImGui::TableHeadersRow();
			for (const json::value& item : *rows) {
				const json::object& row = item.as_object();
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(text_of(row, "name"));
				ImGui::TableSetColumnIndex(1);
				ImGui::Text("%.3f", number_of(row, "ms"));
				ImGui::TableSetColumnIndex(2);
				ImGui::Text("%.3f", number_of(row, "worst_ms"));
				ImGui::TableSetColumnIndex(3);
				ImGui::Text("%.1f", number_of(row, "calls"));
			}
			ImGui::EndTable();
		}
	}

	void draw_gpu(const json::object& answer)
	{
		const std::string_view state = text_of(answer, "gpu_state");
		if (state == "unsupported") {
			ImGui::TextDisabled("The graphics driver has no timer queries");
		} else if (const json::object* gpu = object_of(answer, "gpu")) {
			ImGui::TextDisabled("Of frames drawn three frames earlier. Without the editor's interface and the frame's uploads");
			draw_rows("##gpu_passes", "Pass", *gpu, "passes");
		} else {
			ImGui::TextDisabled("Measuring...");
		}
	}

	std::string bytes_text(double bytes)
	{
		return bytes >= 1024.0 * 1024.0 ? std::format("{:.1f} MB", bytes / (1024.0 * 1024.0)) : std::format("{:.1f} KB", bytes / 1024.0);
	}

	std::string bytes_text(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found && found->is_number() ? bytes_text(found->to_number<double>()) : "unknown";
	}

	void draw_held(const char* id, const json::object& from)
	{
		const json::value* found = from.if_contains("rows");
		const json::array* rows = found ? found->if_array() : nullptr;
		if (!rows || rows->empty()) return;
		constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
		if (ImGui::BeginTable(id, 4, flags)) {
			ImGui::TableSetupColumn("Module", ImGuiTableColumnFlags_WidthFixed, edt::em(70.f));
			ImGui::TableSetupColumn("What");
			ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, edt::em(80.f));
			ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, edt::em(60.f));
			ImGui::TableHeadersRow();
			for (const json::value& item : *rows) {
				const json::object& row = item.as_object();
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(text_of(row, "module"));
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(text_of(row, "what"));
				ImGui::TableSetColumnIndex(2);
				ImGui::TextUnformatted(bytes_text(row, "bytes").c_str());
				ImGui::TableSetColumnIndex(3);
				ImGui::Text("%lld", count_of(row, "count"));
			}
			ImGui::EndTable();
		}
	}

	void draw_memory(const json::object& memory)
	{
		const double process = number_of(memory, "process_bytes");
		const double accounted = number_of(memory, "accounted_bytes");
		if (process > 0.0) {
			const bool resident = std::string_view(text_of(memory, "process_kind")) == "resident";
			ImGui::Text("Process: %s (%s)", bytes_text(process).c_str(), resident ? "resident: in RAM now" : "committed: asked of the system");
			ImGui::Text("Accounted for: %s, %.0f %% of it", bytes_text(accounted).c_str(), accounted / process * 100.0);
			if (resident) {
				ImGui::TextDisabled("Resident memory may be less than the owners hold: what was never touched is not in RAM");
			}
		} else {
			ImGui::TextUnformatted("Process: unknown");
			ImGui::Text("Accounted for: %s", bytes_text(accounted).c_str());
		}
		ImGui::Text("Not accounted for: %s", bytes_text(memory, "unaccounted_bytes").c_str());
		ImGui::SameLine();
		ImGui::TextDisabled("(graphics driver, interface, code, strings)");
		draw_held("##memory", memory);
		ImGui::TextDisabled("Measured once a second, in %.2f ms", number_of(memory, "walk_ms"));
	}

	void draw_video_memory(const json::object& video)
	{
		const double budget = number_of(video, "texture_budget_bytes");
		ImGui::Text("Textures: %s of %s, %lld unloaded by the budget", bytes_text(video, "texture_bytes").c_str(),
			budget > 0.0 ? bytes_text(budget).c_str() : "no budget", count_of(video, "textures_unloaded"));
		ImGui::TextDisabled("The engine's estimate. Without the editor's interface, the window's buffers and small constant buffers");
		draw_held("##video_memory", video);
	}

	void draw_lane(const char* name, const json::object& tasks, std::string_view key)
	{
		if (const json::object* lane = object_of(tasks, key)) {
			ImGui::Text("%s: %lld running, %lld waiting, %lld threads", name, count_of(*lane, "running"), count_of(*lane, "queued"),
				count_of(*lane, "threads"));
		}
	}

	void draw_tasks(const json::object& tasks)
	{
		draw_lane("Compute", tasks, "compute");
		draw_lane("Files and processes", tasks, "io");
		ImGui::Text("Main thread: %lld waiting, %lld GPU uploads waiting", count_of(tasks, "main_queued"), count_of(tasks, "gpu_upload_queued"));
		const json::value* list = tasks.if_contains("list");
		if (!list || !list->is_array()) return;
		for (const json::value& item : list->as_array()) {
			const json::object& task = item.as_object();
			const json::value* running = task.if_contains("running");
			const bool runs = running && running->is_bool() && running->as_bool();
			ImGui::BulletText("%s: %s %.0f %% %s", text_of(task, "name"), runs ? "running" : "waiting", number_of(task, "progress") * 100.0,
				text_of(task, "note"));
		}
	}
}

edt::metrics_panel::metrics_panel(metrics_model::invoke_fn invoke)
	: panel_base("metrics", "Metrics"), m_model(std::move(invoke))
{
}

void edt::metrics_panel::on_render()
{
	m_model.refresh(ImGui::GetTime());
	if (!m_model.error().empty()) {
		ImGui::TextColored(colors().error, "%s", m_model.error().c_str());
		return;
	}
	const json::object& answer = m_model.answer();
	if (const json::object* frame = object_of(answer, "frame")) {
		const double ms = number_of(*frame, "ms");
		ImGui::Text("Frame: %.2f ms (%.0f FPS), worst %.2f ms", ms, ms > 0.0 ? 1000.0 / ms : 0.0, number_of(*frame, "worst_ms"));
		if (const double wait = number_of(*frame, "wait_ms"); wait > 0.0) {
			ImGui::Text("Frame rate limit: %.2f ms of it", wait);
		}
		if (const json::object* draws = object_of(answer, "draws")) {
			ImGui::Text("Draws: %.0f, triangles: %.0f", number_of(*draws, "calls"), number_of(*draws, "triangles"));
			ImGui::SameLine();
			ImGui::TextDisabled("(without the editor's interface)");
		}
	} else {
		ImGui::TextDisabled("Measuring...");
	}
	if (const json::object* cpu = object_of(answer, "cpu")) {
		if (ImGui::CollapsingHeader("CPU by frame stage", ImGuiTreeNodeFlags_DefaultOpen)) {
			ImGui::TextDisabled("present includes the wait for vertical sync");
			draw_rows("##cpu_stages", "Stage", *cpu, "stages");
		}
		if (ImGui::CollapsingHeader("CPU by world system")) {
			draw_rows("##cpu_systems", "System", *cpu, "systems");
		}
	}
	if (ImGui::CollapsingHeader("GPU by pass", ImGuiTreeNodeFlags_DefaultOpen)) {
		draw_gpu(answer);
	}
	if (const json::object* memory = object_of(answer, "memory"); memory && ImGui::CollapsingHeader("Memory by module", ImGuiTreeNodeFlags_DefaultOpen)) {
		draw_memory(*memory);
	}
	if (const json::object* video = object_of(answer, "video_memory"); video && ImGui::CollapsingHeader("Video memory", ImGuiTreeNodeFlags_DefaultOpen)) {
		draw_video_memory(*video);
	}
	if (const json::object* tasks = object_of(answer, "tasks"); tasks && ImGui::CollapsingHeader("Tasks", ImGuiTreeNodeFlags_DefaultOpen)) {
		draw_tasks(*tasks);
	}
}
