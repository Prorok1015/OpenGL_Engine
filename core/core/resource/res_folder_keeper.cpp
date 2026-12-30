#include <snk/resource/res_folder_keeper.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace {
	constexpr std::array k_retry_after{ std::chrono::seconds(1), std::chrono::seconds(5), std::chrono::seconds(30) };
}

res::folder_keeper::folder_keeper(std::function<void()> start_copy) : m_start_copy(std::move(start_copy)) {}

std::uint64_t res::folder_keeper::request()
{
	if (m_running) {
		m_again = true;
		return m_started + 1;
	}
	const std::uint64_t copy = m_started + 1;
	start();
	return copy;
}

void res::folder_keeper::finished(std::string error)
{
	if (!std::exchange(m_running, false)) {
		return;
	}
	if (error.empty()) {
		m_kept = m_started;
		m_failures = 0;
	} else {
		++m_failures;
	}
	m_error = std::move(error);
	if (std::exchange(m_again, false)) {
		start();
	}
}

std::optional<std::string> res::folder_keeper::answer(std::uint64_t copy) const
{
	if (copy <= m_kept) {
		return std::string{};
	}
	if (m_running || copy > m_started) {
		return std::nullopt;
	}
	return m_error;
}

void res::folder_keeper::retry(std::chrono::steady_clock::time_point now)
{
	if (m_running || m_failures == 0) {
		return;
	}
	if (!m_next_try) {
		m_next_try = now + k_retry_after[std::min<std::size_t>(m_failures, k_retry_after.size()) - 1];
	} else if (now >= *m_next_try) {
		start();
	}
}

void res::folder_keeper::start()
{
	m_next_try.reset();
	++m_started;
	m_running = true;
	m_start_copy();
}
