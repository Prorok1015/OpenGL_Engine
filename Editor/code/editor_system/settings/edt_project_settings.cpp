#include "edt_project_settings.h"

#include <snk/project/prj_game_version.h>
#include <snk/project/prj_json_text.h>
#include <snk/project/prj_manifest.h>

#include <algorithm>
#include <format>

namespace edt::project_settings
{
	namespace
	{
		constexpr std::string_view k_key = "default_pipeline";
		constexpr std::string_view k_bloom_key = "bloom";
		constexpr std::string_view k_start_key = "start_scene";
		constexpr std::string_view k_changed = "project.snkproj changed on disk; it was read again, choose once more";

		constexpr std::string_view k_set_at_launch = "render/default_pipeline was set at launch and wins over the project's setting";

		std::string manifest_name()
		{
			return std::string(prj::k_manifest_file_name);
		}

		struct manifest_text
		{
			std::string text;
			std::string error;
		};

		manifest_text read_manifest(const ports& from)
		{
			const std::optional<std::filesystem::path> root = from.project_root();
			if (!root) return { {}, "no project is open" };
			prj::project_file_text read = prj::read_project_file(*root, manifest_name());
			if (!read.error.empty()) return { {}, std::move(read.error) };
			if (!read.exists) return { {}, std::format("the project has no {}", prj::k_manifest_file_name) };
			return { std::move(read.text), {} };
		}
	}

	void model::open()
	{
		reload();
		apply_outside_change();
		m_opened = m_state.pipeline;
		m_opened_bloom = m_state.bloom;
	}

	void model::reload()
	{
		manifest_text read = read_manifest(m_ports);
		m_text = std::move(read.text);
		m_state = {};
		m_state.error = std::move(read.error);
		if (m_state.error.empty()) {
			const prj::manifest_result parsed = prj::parse_manifest(
				std::string_view(m_text).substr(m_text.starts_with("\xEF\xBB\xBF") ? 3 : 0));
			if (parsed.error) {
				m_state.error = std::format("{}: {}", parsed.error->json_path, parsed.error->reason);
			} else {
				m_state.pipeline = parsed.default_pipeline;
				m_state.bloom = parsed.bloom;
				m_state.start_level = parsed.data->start_scene;
				m_state.game_version = parsed.game_version;
				m_state.game_version_wrong = std::ranges::any_of(parsed.warnings,
					[](const std::string& warning) { return warning.starts_with("$.package.version"); });
			}
		}
		refresh();
	}

	void model::follow_disk()
	{
		if (read_manifest(m_ports).text == m_text) return;
		reload();
		apply_outside_change();
	}

	void model::apply_outside_change()
	{
		if (m_state.error.empty() && m_ports.apply_start_level && m_ports.start_level && m_state.start_level != m_ports.start_level()) {
			m_ports.apply_start_level(m_state.start_level);
		}
		if (m_state.error.empty() && !m_state.forced && m_state.pipeline != m_ports.drawn()) {
			m_ports.apply(m_state.pipeline);
		}
		if (m_state.error.empty() && m_state.bloom != m_ports.drawn_bloom()) {
			m_ports.draw_bloom(m_state.bloom);
		}
	}

	void model::refresh()
	{
		m_state.linear_available = m_ports.exists(std::string(k_linear_pipeline));
		m_state.forced = m_ports.forced();
		m_state.missing = false;
		m_state.start_level_missing = !m_state.start_level.empty() && !m_ports.exists(m_state.start_level);
		m_state.takes_bloom = m_ports.bloom_of(m_state.pipeline);
		m_state.bloom_forced = m_ports.bloom_forced();
		if (m_state.pipeline.empty() || m_state.pipeline == k_engine_pipeline) {
			m_state.choice = lighting::classic;
		} else if (m_state.pipeline == k_linear_pipeline && m_state.linear_available) {
			m_state.choice = lighting::linear;
		} else {
			m_state.choice = lighting::custom;
			m_state.missing = !m_ports.exists(m_state.pipeline);
		}
	}

	std::string model::choose(lighting choice, std::string_view custom)
	{
		std::string pipeline;
		if (choice == lighting::linear) {
			if (!m_state.linear_available) return "this engine has no linear pipeline";
			pipeline = k_linear_pipeline;
		} else if (choice == lighting::custom) {
			pipeline = custom;
			if (!pipeline.starts_with("res://") || pipeline.find("..") != std::string::npos) return "a pipeline of a project is a res:// path";
			if (!m_ports.exists(pipeline)) return std::format("{} does not exist", pipeline);
		}
		if (m_ports.forced()) return std::string(k_set_at_launch);
		return write(pipeline, m_state.bloom);
	}

	std::string model::revert()
	{
		if (m_opened != m_state.pipeline && m_ports.forced()) return std::string(k_set_at_launch);
		return write(m_opened, m_opened_bloom);
	}

	std::string model::set_bloom(std::optional<float> strength)
	{
		if (m_ports.bloom_forced()) return "render/bloom was set at launch and wins over the project's setting";
		if (!m_state.takes_bloom) return "the pipeline of the project has no bloom";
		const bloom_range& takes = *m_state.takes_bloom;
		if (strength && !(*strength >= takes.min && *strength <= takes.max)) {
			return std::format("the bloom of this pipeline is {} to {}", takes.min, takes.max);
		}
		std::string why = write(m_state.pipeline, strength);
		if (!why.empty()) end_preview();
		return why;
	}

	void model::end_preview()
	{
		m_ports.draw_bloom(m_state.bloom);
	}

	std::string model::set_start_level(const std::string& tag)
	{
		if (!tag.starts_with("res://") || tag.find("..") != std::string::npos) return "a level of a project is a res:// path";
		if (!m_ports.exists(tag)) return std::format("{} does not exist", tag);
		std::string why = write_manifest([&tag](const std::string& text) { return set_manifest_string(text, k_start_key, tag); });
		if (!why.empty()) return why;
		m_state.start_level = tag;
		refresh();
		if (m_ports.apply_start_level) m_ports.apply_start_level(tag);
		return {};
	}

	std::string model::set_game_version(const std::string& version)
	{
		if (!version.empty() && !prj::parse_game_version(version)) {
			return std::format("the version of the game is {}, each number up to 65535", prj::k_game_version_form);
		}
		std::string why = write_manifest([&version](const std::string& text) {
			return set_manifest_string_in(text, "package", "version", version.empty() ? std::nullopt : std::optional<std::string_view>(version));
		});
		if (!why.empty()) return why;
		m_state.game_version = version;
		m_state.game_version_wrong = false;
		return {};
	}

	std::string model::write_manifest(const std::function<manifest_patch_result(const std::string& text)>& patch)
	{
		if (!m_state.error.empty()) return m_state.error;
		if (std::optional<std::string> blocked = m_ports.write_blocker()) return std::move(*blocked);

		const manifest_text now = read_manifest(m_ports);
		if (!now.error.empty()) return now.error;
		if (now.text != m_text) {
			reload();
			apply_outside_change();
			return std::string(k_changed);
		}

		manifest_patch_result patched = patch(m_text);
		if (!patched.error.empty()) return patched.error;
		if (patched.text != m_text) {
			if (std::optional<std::string> failed = prj::write_project_file(*m_ports.project_root(), manifest_name(), patched.text)) {
				return std::move(*failed);
			}
			m_text = std::move(patched.text);
		}
		return {};
	}

	std::string model::write(const std::string& pipeline, std::optional<float> bloom)
	{
		std::string why = write_manifest([&](const std::string& text) {
			manifest_patch_result patched = set_manifest_string(text, k_key,
				pipeline.empty() ? std::nullopt : std::optional<std::string_view>(pipeline));
			// One a person wrote stays as it is, also one that is not read.
			if (patched.error.empty() && bloom != m_state.bloom) patched = set_manifest_number(patched.text, k_bloom_key, bloom);
			return patched;
		});
		if (!why.empty()) return why;
		const bool other_pipeline = m_state.pipeline != pipeline;
		m_state.pipeline = pipeline;
		m_state.bloom = bloom;
		refresh();
		if (other_pipeline) m_ports.apply(pipeline);
		m_ports.draw_bloom(bloom);
		return {};
	}
}
