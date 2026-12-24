#pragma once
#include <snk/common/snk_api.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Who holds how much memory, for the Metrics panel and `metrics.get` (EPIC-73 section 3, #1816): the owners say it themselves,
// asked only while somebody looks.
namespace ds
{
	class frame_metrics;

	// What the operating system calls the memory of a process is not one number.
	enum class process_memory_kind : std::uint8_t
	{
		// What the process asked for, touched or not (Windows).
		committed,
		// What is in RAM now, shared libraries too; may be less than the owners hold (Linux).
		resident,
	};

	struct process_memory
	{
		std::uint64_t bytes = 0;
		process_memory_kind kind = process_memory_kind::committed;
	};

	struct memory_row
	{
		std::string module;
		std::string what;
		// No value: the owner knows how many there are, not how large.
		std::optional<std::uint64_t> bytes;
		std::uint64_t count = 0;
	};

	struct texture_budget_use
	{
		std::uint64_t bytes = 0;
		// 0: no budget.
		std::uint64_t budget = 0;
		// Textures the budget unloaded since the start.
		std::uint64_t unloaded = 0;
	};

	struct memory_snapshot
	{
		std::vector<memory_row> cpu;
		std::vector<memory_row> video;
		std::optional<texture_budget_use> textures;
		// No value: the system did not tell.
		std::optional<process_memory> process;
		// What asking the owners took; part of the frame it was done in.
		float walk_ms = 0.f;

		SNK_API std::uint64_t accounted() const;
		// The process without the rows of `cpu`, 0 when they are more; no value while the process is unknown.
		SNK_API std::optional<std::uint64_t> unaccounted() const;
	};

	// What an owner writes its rows into.
	class SNK_API memory_rows
	{
	public:
		void cpu(std::string_view what, std::optional<std::uint64_t> bytes, std::uint64_t count);
		void video(std::string_view what, std::optional<std::uint64_t> bytes, std::uint64_t count);
		void textures(const texture_budget_use& use) { m_to.textures = use; }

	private:
		friend class memory_report;
		memory_rows(memory_snapshot& to, std::string_view module) : m_to(to), m_module(module) {}

		memory_snapshot& m_to;
		std::string_view m_module;
	};

	namespace detail
	{
		struct memory_owners;
		struct memory_owner;
	}

	// The owner's rows go with it. It may outlive the report.
	class SNK_API memory_registration
	{
	public:
		memory_registration() = default;
		memory_registration(memory_registration&& other) noexcept;
		memory_registration& operator=(memory_registration&& other) noexcept;
		~memory_registration();
		memory_registration(const memory_registration&) = delete;
		memory_registration& operator=(const memory_registration&) = delete;

		void reset();
		bool active() const;

	private:
		friend class memory_report;
		std::weak_ptr<detail::memory_owners> m_owners;
		std::shared_ptr<detail::memory_owner> m_owner;
	};

	// Main thread only. Owned by frame_metrics, which asks the owners between frames, at most once in k_period, while it is watched.
	class SNK_API memory_report
	{
	public:
		using owner_fn = std::function<void(memory_rows&)>;

		static constexpr std::chrono::milliseconds k_period{ 1000 };

		memory_report();
		~memory_report();
		memory_report(const memory_report&) = delete;
		memory_report& operator=(const memory_report&) = delete;

		// `report` writes the rows of `module`; it may add and drop registrations, its own too.
		[[nodiscard]] memory_registration add(std::string module, owner_fn report);
		void set_process_probe(std::function<std::optional<process_memory>()> probe) { m_probe = std::move(probe); }
		// Null until the owners were asked since the measuring began.
		const memory_snapshot* snapshot() const { return m_snapshot ? &*m_snapshot : nullptr; }

	private:
		friend class frame_metrics;
		void refresh(const frame_metrics& clock);
		void forget();

		std::shared_ptr<detail::memory_owners> m_owners;
		std::function<std::optional<process_memory>()> m_probe;
		std::optional<memory_snapshot> m_snapshot;
		std::chrono::steady_clock::time_point m_asked{};
	};

	struct frame_allocator_buffers
	{
		std::uint64_t bytes = 0;
		std::uint64_t threads = 0;
	};
	// The buffers of ds::frame_allocator() of every thread that has one, without what an overflow took on top. Any thread.
	SNK_API frame_allocator_buffers frame_allocator_held();
}
