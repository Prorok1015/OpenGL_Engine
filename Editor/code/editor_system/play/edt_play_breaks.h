#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace edt
{
	// Pause Play when more than `count` entities of its worlds have the component with this catalog name (#565).
	struct play_break
	{
		std::string component;
		std::uint64_t count = 0;
		bool enabled = true;

		bool operator==(const play_break&) const = default;
	};

	// The person's Play breakpoints, a tool of theirs and not data of the game: <project>/.snk/play_breaks.json. A break
	// fires when its count goes from "not more" to "more"; a Play starts at "not more". Main thread only.
	class play_breaks
	{
	public:
		// Entities with the component; nullopt: the catalog has no such name.
		using count_fn = std::function<std::optional<std::uint64_t>(const std::string& component)>;

		static constexpr std::size_t k_max_breaks = 64;
		static constexpr std::size_t k_max_name = 200;

		// Empty `file`: kept in memory only.
		explicit play_breaks(std::filesystem::path file = {});

		const std::vector<play_break>& list() const { return m_breaks; }
		// Why the file is not used (broken or of a newer editor); it is not written over until set(). Empty: none.
		const std::string& problem() const { return m_problem; }
		bool watching() const;

		// Replaces the list and writes it; the error, or nullopt. A break left as it was keeps what it has counted.
		std::optional<std::string> set(std::vector<play_break> breaks);
		// A new Play: reads the file again and every break starts at "not more".
		void restart();
		// The first break that crossed its count since the last check, as "name: n > count".
		std::optional<std::string> check(const count_fn& count);

	private:
		void load();

		std::filesystem::path m_file;
		std::vector<play_break> m_breaks;
		// As m_breaks: whether it had more at the last check.
		std::vector<bool> m_more;
		std::string m_problem;
	};
}
