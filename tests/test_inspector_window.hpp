#pragma once
#include "edt_schema_inspector.h"
#include <imgui.h>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

namespace test_util
{
	// Headless ImGui context: enough to run the widgets without a GPU.
	struct imgui_ctx
	{
		imgui_ctx()
		{
			ctx = ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.IniFilename = nullptr;
			io.DisplaySize = ImVec2(800.f, 600.f);
			unsigned char* px = nullptr;
			int w = 0, h = 0;
			io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
		}
		~imgui_ctx() { ImGui::DestroyContext(ctx); }

		template<typename F>
		void frame(F&& body)
		{
			ImGui::NewFrame();
			body();
			ImGui::EndFrame();
		}

		ImGuiContext* ctx = nullptr;
	};

	// A headless ImGui window over the fields of a desc, driven by a real mouse and keyboard at the places the inspector reports
	// (schema_ui::context::on_target). `draw` draws the fields with a context `follow` has set up.
	class inspector_window
	{
	public:
		virtual ~inspector_window() = default;
		virtual void draw() = 0;

		void follow(edt::schema_ui::context& ctx)
		{
			ctx.map_state = &state;
			ctx.assets = assets;
			ctx.on_target = [this](std::string_view target, float x, float y) { targets[std::string(target)] = ImVec2(x, y); };
		}

		void frames(int count)
		{
			for (int i = 0; i < count; ++i) {
				imgui.frame([&] {
					// A fixed size: a new window fits its content for two frames only, so a button after a drag (whose width
					// follows the window's) could stay past the edge, clipped and not clickable.
					ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
					ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
					ImGui::Begin("schema_test");
					draw();
					ImGui::End();
				});
			}
		}

		void click(const std::string& target)
		{
			const auto found = targets.find(target);
			if (found == targets.end()) throw std::runtime_error("nothing to click at " + target);
			const ImVec2 at = found->second;
			ImGuiIO& io = ImGui::GetIO();
			io.AddMousePosEvent(at.x, at.y);
			frames(2);
			io.AddMouseButtonEvent(0, true);
			frames(2);
			io.AddMouseButtonEvent(0, false);
			frames(2);
		}

		void press(ImGuiKey key)
		{
			ImGuiIO& io = ImGui::GetIO();
			io.AddKeyEvent(key, true);
			frames(2);
			io.AddKeyEvent(key, false);
			frames(2);
		}

		// Clicks the text field and replaces what is in it.
		void type_into(const std::string& target, const char* text)
		{
			click(target);
			ImGuiIO& io = ImGui::GetIO();
			io.AddKeyEvent(ImGuiMod_Ctrl, true);
			press(ImGuiKey_A);
			io.AddKeyEvent(ImGuiMod_Ctrl, false);
			frames(2);
			io.AddInputCharactersUTF8(text);
			frames(3);
		}

		// Ctrl+click turns a number into a text field with everything selected.
		void type_into_number(const std::string& target, const char* text)
		{
			ImGuiIO& io = ImGui::GetIO();
			io.AddKeyEvent(ImGuiMod_Ctrl, true);
			click(target);
			io.AddKeyEvent(ImGuiMod_Ctrl, false);
			frames(2);
			io.AddInputCharactersUTF8(text);
			frames(3);
			press(ImGuiKey_Enter);
		}

		imgui_ctx imgui;
		edt::schema_ui::map_edit_state state;
		const edt::picker::catalog* assets = nullptr;
		std::map<std::string, ImVec2> targets;
	};
}
