#include <snk/common/eng_memory_report.h>
#include <snk/common/eng_frame_metrics.h>

#include <algorithm>
#include <utility>

struct ds::detail::memory_owner
{
	std::string module;
	memory_report::owner_fn report;
	bool alive = true;
};

struct ds::detail::memory_owners
{
	std::vector<std::shared_ptr<memory_owner>> list;
};

std::uint64_t ds::memory_snapshot::accounted() const
{
	std::uint64_t sum = 0;
	for (const memory_row& row : cpu) {
		sum += row.bytes.value_or(0);
	}
	return sum;
}

std::optional<std::uint64_t> ds::memory_snapshot::unaccounted() const
{
	if (!process) {
		return std::nullopt;
	}
	const std::uint64_t known = accounted();
	return process->bytes > known ? process->bytes - known : 0;
}

void ds::memory_rows::cpu(std::string_view what, std::optional<std::uint64_t> bytes, std::uint64_t count)
{
	m_to.cpu.push_back({ std::string(m_module), std::string(what), bytes, count });
}

void ds::memory_rows::video(std::string_view what, std::optional<std::uint64_t> bytes, std::uint64_t count)
{
	m_to.video.push_back({ std::string(m_module), std::string(what), bytes, count });
}

ds::memory_registration::memory_registration(memory_registration&& other) noexcept
	: m_owners(std::move(other.m_owners)), m_owner(std::move(other.m_owner))
{
}

ds::memory_registration& ds::memory_registration::operator=(memory_registration&& other) noexcept
{
	if (this != &other) {
		reset();
		m_owners = std::move(other.m_owners);
		m_owner = std::move(other.m_owner);
	}
	return *this;
}

ds::memory_registration::~memory_registration()
{
	reset();
}

void ds::memory_registration::reset()
{
	const std::shared_ptr<detail::memory_owner> owner = std::exchange(m_owner, nullptr);
	if (!owner) {
		return;
	}
	owner->alive = false;
	if (const auto owners = m_owners.lock()) {
		std::erase(owners->list, owner);
	}
	m_owners.reset();
}

bool ds::memory_registration::active() const
{
	return m_owner && !m_owners.expired();
}

ds::memory_report::memory_report()
	: m_owners(std::make_shared<detail::memory_owners>())
{
}

ds::memory_report::~memory_report() = default;

ds::memory_registration ds::memory_report::add(std::string module, owner_fn report)
{
	memory_registration out;
	out.m_owner = std::make_shared<detail::memory_owner>(detail::memory_owner{ std::move(module), std::move(report) });
	out.m_owners = m_owners;
	m_owners->list.push_back(out.m_owner);
	return out;
}

void ds::memory_report::refresh(const frame_metrics& clock)
{
	const auto started = clock.now();
	if (m_snapshot && started - m_asked < k_period) {
		return;
	}
	m_asked = started;
	memory_snapshot next;
	// A copy holds the owners: one may drop itself or another while it is asked.
	const std::vector<std::shared_ptr<detail::memory_owner>> owners = m_owners->list;
	for (const auto& owner : owners) {
		if (owner->alive) {
			memory_rows rows(next, owner->module);
			owner->report(rows);
		}
	}
	if (m_probe) {
		next.process = m_probe();
	}
	next.walk_ms = std::chrono::duration<float, std::milli>(clock.now() - started).count();
	m_snapshot = std::move(next);
}

void ds::memory_report::forget()
{
	m_snapshot.reset();
}
