#include "edt_sound_problems.h"
#include <snk/common/text_escape.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <format>
#include <set>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::size_t k_max_message_bytes = 1000;
	constexpr double k_mb = 1024.0 * 1024.0;

	edt::problem row(edt::problem_severity severity, const res::tag& sound, std::string_view message, std::string code)
	{
		edt::problem item;
		item.severity = severity;
		item.file = std::string(sound.view());
		item.message = text_escape::escaped_message(message, k_max_message_bytes);
		item.code = std::move(code);
		return item;
	}

	std::vector<edt::problem> why_not_loaded(const res::tag& sound, const res::res_handle<aud::sound_resource>& handle)
	{
		res::diagnostics_collector collector;
		handle.collect_into(collector);
		std::vector<edt::problem> out;
		// One row a field. A file it names reports its own failure too: the row of the field says the same.
		std::set<std::string> told;
		for (const res::diagnostic& item : collector.items()) {
			const bool own = item.resource.empty() || item.resource == sound.view();
			if (!own || item.severity != res::diagnostic_severity::error || !told.insert(item.json_path).second) continue;
			out.push_back(row(edt::problem_severity::error, sound, item.json_path.empty() ? item.reason : std::format("{}: {}", item.json_path, item.reason), item.kind));
		}
		if (out.empty()) out.push_back(row(edt::problem_severity::error, sound, handle.error_text(), {}));
		return out;
	}

	bool kept_whole_in_vain(const aud::sound_desc& settings, const aud::sound_info& info)
	{
		if (settings.load != aud::sound_load::memory) return false;
		aud::sound_desc by_length = settings;
		by_length.load = aud::sound_load::automatic;
		return aud::is_streamed(by_length, info);
	}

	bool same_row(const edt::problem& a, const edt::problem& b)
	{
		return a.severity == b.severity && a.file == b.file && a.message == b.message && a.code == b.code;
	}
}

std::string edt::sound_problem_publisher::stamp_of(const std::vector<res::tag>& files, const stamper& stamp)
{
	std::string text;
	for (const res::tag& file : files) text += stamp(file) + '|';
	return text;
}

void edt::sound_problem_publisher::relist(const lister& list, const stamper& stamp)
{
	std::vector<res::tag> sounds = list();
	std::ranges::sort(sounds, {}, &res::tag::view);
	const auto listed = [&sounds](std::string_view name) { return std::ranges::binary_search(sounds, name, {}, &res::tag::view); };
	std::erase_if(m_verdicts, [&](const auto& known) { return !listed(known.first); });
	std::erase_if(m_judged_now, [&](const judged& now) { return !listed(now.sound.view()); });
	m_waiting.clear();
	for (const res::tag& sound : sounds) {
		if (std::ranges::find(m_judged_now, sound, &judged::sound) != m_judged_now.end()) continue;
		const auto known = m_verdicts.find(sound.view());
		if (known == m_verdicts.end() || known->second.stamp.empty() || known->second.stamp != stamp_of(known->second.files, stamp)) m_waiting.push_back(sound);
	}
	std::ranges::reverse(m_waiting);
}

bool edt::sound_problem_publisher::judge(const judged& now, const stamper& stamp)
{
	verdict out;
	if (now.handle.has_error()) {
		out.rows = why_not_loaded(now.sound, now.handle);
	} else if (now.handle.is_ready()) {
		const std::shared_ptr<aud::sound_resource> sound = now.handle.get();
		out.files.push_back(now.sound);
		if (const res::tag parent = sound->settings().get_parent(); parent.is_valid()) out.files.push_back(parent);
		for (const auto& clip : sound->clips()) {
			out.clips.push_back(clip->get_tag());
			out.files.push_back(clip->get_tag());
			if (!kept_whole_in_vain(sound->settings(), clip->info())) continue;
			out.rows.push_back(row(problem_severity::warning, now.sound,
				std::format("/load: 'memory' keeps '{}' decoded whole, {:.1f} MB; with 'auto' it is decoded while it plays", clip->get_tag().view(),
					static_cast<double>(aud::decoded_bytes(clip->info())) / k_mb), "sound_in_memory"));
		}
		out.stamp = stamp_of(out.files, stamp);
	} else {
		return false;
	}
	m_verdicts[std::string(now.sound.view())] = std::move(out);
	return true;
}

void edt::sound_problem_publisher::file_is_damaged(const res::tag& file)
{
	if (m_damaged.contains(file.view())) return;
	m_damaged.emplace(std::string(file.view()), std::string{});
	m_damage_told = true;
}

bool edt::sound_problem_publisher::is_damaged_now(const res::tag& file, const stamper& stamp)
{
	const auto told = m_damaged.find(file.view());
	if (told == m_damaged.end()) return false;
	std::string now = stamp(file);
	if (told->second.empty()) told->second = now;
	return told->second == now;
}

void edt::sound_problem_publisher::follow(problem_list& problems, std::uint64_t revision, res::resource_system& resources,
	const lister& list, const stamper& stamp)
{
	const bool moved = std::exchange(m_revision, revision) != revision;
	if (moved) relist(list, stamp);
	if (!std::exchange(m_damage_told, false) && !moved && !judging()) return;
	while (!m_waiting.empty() && m_judged_now.size() < k_max_at_once) {
		const res::tag sound = m_waiting.back();
		m_waiting.pop_back();
		m_judged_now.push_back({ .sound = sound, .handle = resources.require<aud::sound_resource>(sound) });
	}
	std::erase_if(m_judged_now, [&](const judged& now) { return judge(now, stamp); });
	publish(problems, stamp);
}

void edt::sound_problem_publisher::publish(problem_list& problems, const stamper& stamp)
{
	std::vector<problem> rows;
	std::size_t left_out = 0;
	const auto add = [&](problem item) {
		if (rows.size() < k_max_rows) rows.push_back(std::move(item));
		else ++left_out;
	};
	for (const auto& [name, known] : m_verdicts) {
		for (const problem& item : known.rows) add(item);
		for (std::size_t i = 0; i < known.clips.size(); ++i) {
			if (!is_damaged_now(known.clips[i], stamp)) continue;
			add(row(problem_severity::warning, res::tag{ name },
				std::format("/clips/{}: '{}' is damaged: it plays without the broken parts", i, known.clips[i].view()), "sound_damaged"));
		}
	}
	if (left_out > 0) {
		problem rest;
		rest.severity = problem_severity::warning;
		rest.message = std::format("and {} more problem(s) of sounds", left_out);
		rows.push_back(std::move(rest));
	}
	if (std::ranges::equal(rows, m_rows, same_row)) return;
	m_rows = rows;
	if (rows.empty()) problems.clear(source);
	else problems.set(source, std::move(rows));
}

void edt::sound_problem_publisher::clear(problem_list& problems)
{
	if (!m_rows.empty()) problems.clear(source);
	m_rows.clear();
	m_verdicts.clear();
	m_waiting.clear();
	m_judged_now.clear();
	m_revision = ~std::uint64_t{ 0 };
}
