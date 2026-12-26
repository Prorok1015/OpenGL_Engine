#include <snk/common/logger/engine_log_operation.h>
#include <snk/common/logger/engine_log_sinks.h>

#include <spdlog/spdlog.h>
#include <spdlog/details/log_msg.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

#ifdef _WIN32
	// 0: the console's code page was not changed.
	UINT s_console_page_before = 0;

	void restore_console_page()
	{
		if (s_console_page_before != 0) ::SetConsoleOutputCP(s_console_page_before);
		s_console_page_before = 0;
	}

	// Log text is UTF-8; the console reads the bytes in its own code page (866 on a Russian Windows). The console outlives
	// the process: its page comes back on every exit, also one before shutdown_logger (--help, a bad config).
	void show_utf8_in_console()
	{
		const UINT before = ::GetConsoleOutputCP();
		if (before == 0 || before == CP_UTF8 || !::SetConsoleOutputCP(CP_UTF8)) return;
		s_console_page_before = before;
		[[maybe_unused]] static const int registered = std::atexit(restore_console_page);
	}
#else
	void show_utf8_in_console() {}
	void restore_console_page() {}
#endif

	constexpr std::size_t MAX_FILE_SIZE  = 5 * 1024 * 1024; // 5 MB
	constexpr std::size_t MAX_FILE_COUNT = 3;
	constexpr const char* FILE_PATTERN   = "[%Y-%m-%d %H:%M:%S.%e] [%l] [%n] %v";

	std::mutex s_logger_mutex;
	std::unordered_map<std::string, std::shared_ptr<spdlog::logger>> s_loggers;
	std::vector<spdlog::sink_ptr> s_sinks;
	spdlog::sink_ptr s_file_sink;
	bool s_initialized = false;
	engine::console_target s_console_target = engine::console_target::stdout_;
	// Own copy: spdlog::get_level() dereferences the default logger, which spdlog::shutdown() destroys.
	spdlog::level::level_enum s_global_level = spdlog::level::info;

	// Listeners (engine::add_log_sink). Logging happens on resource/io worker threads while the editor adds
	// its console sink on the main thread, so the list is copy-on-write: a logging thread takes the pointer
	// under the lock and calls the listeners outside it, so a listener that logs cannot deadlock.
	struct listener
	{
		std::uint64_t id = 0;
		engine::log_callback_t fn;
		// Held while `fn` runs; remove_log_sink takes it, so once removal returns `fn` is not running. Recursive:
		// a listener may log (into itself and the others) or remove its own handle.
		std::recursive_mutex call_mutex;
		std::atomic<bool> removed{ false };
	};
	using listener_list = std::vector<std::shared_ptr<listener>>;
	std::mutex s_listeners_mutex;
	std::shared_ptr<const listener_list> s_listeners;
	std::uint64_t s_next_listener_id = 1;
	// Listeners running on this thread: a message logged from inside one skips the listeners.
	thread_local int t_listener_depth = 0;
	thread_local std::uint64_t t_running_listener_id = 0;
	thread_local const engine::log_operation* t_operation = nullptr;

	std::string with_operations(std::string_view message)
	{
		std::string out(message);
		out += " [in: ";
		for (const engine::log_operation* at = t_operation; at; at = at->outer()) {
			if (at != t_operation) out += " < ";
			out.append(at->what()).append(" '").append(at->name()).append("'");
			if (!at->owner().empty()) out.append(" of ").append(at->owner_kind()).append(" '").append(at->owner()).append("'");
		}
		out += ']';
		return out;
	}
	struct listener_scope
	{
		listener_scope() { ++t_listener_depth; }
		~listener_scope() { --t_listener_depth; }
	};

	// The journal: a ring of the newest messages, seq contiguous from front to back.
	std::mutex s_journal_mutex;
	std::deque<engine::log_entry> s_journal;
	std::size_t s_journal_capacity = engine::default_log_journal_capacity;
	std::uint64_t s_journal_bytes = 0;
	std::uint64_t s_journal_next_seq = 1;
	// -1: follow the logger's own level; otherwise the lowest engine::log_level the journal keeps.
	std::atomic<int> s_journal_min_level{ -1 };
	// Empty: no log file. The first line a process logs creates the logger, and a default path would put a file in whatever
	// folder the process was started from; the host names the file when it knows where logs belong (core::resolve_log_path).
	std::string s_log_file_path;
	// set_category_file's sinks: a logger is made again with them, never changed while another thread may write it.
	std::unordered_map<std::string, std::vector<spdlog::sink_ptr>> s_category_sinks;

	spdlog::level::level_enum to_spdlog_level(engine::log_level level)
	{
		switch (level) {
		case engine::log_level::trace: return spdlog::level::trace;
		case engine::log_level::debug: return spdlog::level::debug;
		case engine::log_level::info:  return spdlog::level::info;
		case engine::log_level::warn:  return spdlog::level::warn;
		case engine::log_level::error: return spdlog::level::err;
		}
		return spdlog::level::info;
	}

	spdlog::sink_ptr make_file_sink(std::string_view path)
	{
		if (path.empty()) {
			return nullptr;
		}
		try {
			auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
				std::string(path), MAX_FILE_SIZE, MAX_FILE_COUNT);
			sink->set_pattern(FILE_PATTERN);
			return sink;
		} catch (const spdlog::spdlog_ex&) {
			return nullptr;
		}
	}

	std::uint64_t bytes_of(const engine::log_entry& entry)
	{
		return sizeof(entry) + entry.category.size() + entry.text.size();
	}

	// s_journal_mutex held.
	void drop_oldest_in_journal()
	{
		s_journal_bytes -= bytes_of(s_journal.front());
		s_journal.pop_front();
	}

	void record_in_journal(std::string_view category, engine::log_level level, std::string_view message)
	{
		// Built before the lock: only the seq needs it.
		engine::log_entry entry;
		entry.time = std::chrono::system_clock::now();
		entry.level = level;
		entry.category.assign(category);
		entry.text.assign(message);

		std::lock_guard lock(s_journal_mutex);
		entry.seq = s_journal_next_seq++;
		if (s_journal_capacity == 0) return;
		while (s_journal.size() >= s_journal_capacity) {
			drop_oldest_in_journal();
		}
		s_journal_bytes += bytes_of(entry);
		s_journal.push_back(std::move(entry));
	}

	// The newest messages the journal holds, written into a log file that is attached late: what the process logged before
	// its config named the file (the project it opened...). Bounded; what does not fit is counted in one line.
	constexpr std::size_t REPLAY_MAX_ENTRIES = 2000;
	constexpr std::size_t REPLAY_MAX_BYTES = 256 * 1024;

	void replay_journal_into(spdlog::sinks::sink& sink)
	{
		std::vector<engine::log_entry> newest_first;
		std::uint64_t logged = 0;
		{
			std::lock_guard lock(s_journal_mutex);
			logged = s_journal_next_seq - 1;
			std::size_t bytes = 0;
			for (auto it = s_journal.rbegin(); it != s_journal.rend() && newest_first.size() < REPLAY_MAX_ENTRIES; ++it) {
				bytes += it->text.size() + it->category.size() + 48;
				if (bytes > REPLAY_MAX_BYTES && !newest_first.empty()) {
					break;
				}
				newest_first.push_back(*it);
			}
		}
		if (newest_first.empty()) {
			return;
		}
		const std::uint64_t lost = logged - newest_first.size();
		if (lost > 0) {
			const std::string note = std::to_string(lost) + " earlier log lines are not in this file (it keeps the newest "
				+ std::to_string(newest_first.size()) + " from before the log file was chosen)";
			sink.log(spdlog::details::log_msg(std::chrono::system_clock::now(), spdlog::source_loc{}, "logger", spdlog::level::warn, note));
		}
		for (auto it = newest_first.rbegin(); it != newest_first.rend(); ++it) {
			sink.log(spdlog::details::log_msg(it->time, spdlog::source_loc{}, it->category, to_spdlog_level(it->level), it->text));
		}
		sink.flush();
	}

	bool category_matches(const std::string& wanted, const std::string& category)
	{
		if (wanted.empty() || category == wanted) return true;
		return category.size() > wanted.size() && category.compare(0, wanted.size(), wanted) == 0 && category[wanted.size()] == '/';
	}

	// Under s_logger_mutex.
	std::shared_ptr<spdlog::logger> register_category_logger(const std::string& key, spdlog::level::level_enum level)
	{
		std::vector<spdlog::sink_ptr> sinks = s_sinks;
		if (const auto own = s_category_sinks.find(key); own != s_category_sinks.end()) {
			sinks.insert(sinks.end(), own->second.begin(), own->second.end());
		}
		auto logger = std::make_shared<spdlog::logger>(key, sinks.begin(), sinks.end());
		logger->set_level(level);
		logger->flush_on(spdlog::level::warn);
		spdlog::register_logger(logger);
		s_loggers[key] = logger;
		return logger;
	}

	std::shared_ptr<spdlog::logger> get_or_create_logger(std::string_view category)
	{
		std::string key(category);

		// Find-or-create under one lock: two threads logging a new category at once must not both
		// register it (spdlog::register_logger throws on a duplicate name).
		std::lock_guard lock(s_logger_mutex);
		if (!s_initialized) {
			engine::init_logger();
		}
		if (auto it = s_loggers.find(key); it != s_loggers.end()) {
			return it->second;
		}

		return register_category_logger(key, s_global_level);
	}

} // anonymous namespace

void engine::init_logger()
{
	init_logger(s_console_target);
}

void engine::init_logger(console_target console)
{
	if (s_initialized) return;
	s_console_target = console;

	// Console sink — colored output
	if (console != console_target::none) {
		spdlog::sink_ptr console_sink;
		if (console == console_target::stderr_) {
			console_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
		} else {
			console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
		}
		console_sink->set_pattern("[%H:%M:%S.%e] [%^%l%$] [%n] %v");
		s_sinks.push_back(console_sink);
		show_utf8_in_console();
	}

	// File sink — rotating
	s_file_sink = make_file_sink(s_log_file_path);
	if (s_file_sink) {
		s_sinks.push_back(s_file_sink);
	}

	// Default level
#ifdef _DEBUG
	s_global_level = spdlog::level::trace;
#else
	s_global_level = spdlog::level::info;
#endif
	spdlog::set_level(s_global_level);

	s_initialized = true;
}

void engine::shutdown_logger()
{
	// Before the logger lock: a listener in flight on another thread may be logging, which needs that lock.
	// The same rule as remove_log_sink: once this returns, no listener is running or will run.
	{
		std::shared_ptr<const listener_list> dropped;
		{
			std::lock_guard listeners_lock(s_listeners_mutex);
			dropped = std::move(s_listeners);
			s_listeners.reset();
		}
		if (dropped) {
			for (const auto& item : *dropped) {
				std::lock_guard call_lock(item->call_mutex);
				item->removed.store(true);
			}
		}
	}
	std::lock_guard lock(s_logger_mutex);
	s_loggers.clear();
	s_category_sinks.clear();
	s_sinks.clear();
	s_file_sink = nullptr;
	{
		// The sequence continues: a reader holding a seq from before must not see numbers repeat.
		std::lock_guard journal_lock(s_journal_mutex);
		s_journal.clear();
		s_journal_bytes = 0;
	}
	spdlog::shutdown();
	restore_console_page();
	s_initialized = false;
}

engine::log_operation::log_operation(std::string_view what, std::string_view name, std::string_view owner_kind, std::string_view owner,
	chain within) noexcept
	: m_what(what), m_name(name), m_owner_kind(owner_kind), m_owner(owner), m_previous(t_operation), m_within(within)
{
	t_operation = this;
}

engine::log_operation::~log_operation()
{
	t_operation = m_previous;
}

void engine::log_message(std::string_view category, log_level level, std::string_view message)
{
	std::string within;
	if (t_operation && level >= log_level::warn) {
		within = with_operations(message);
		message = within;
	}
	auto logger = get_or_create_logger(category);
	auto spd_level = to_spdlog_level(level);

	if (logger->should_log(spd_level)) {
		logger->log(spd_level, "{}", message);
	}

	const int journal_floor = s_journal_min_level.load(std::memory_order_relaxed);
	if (journal_floor < 0 ? logger->should_log(spd_level) : static_cast<int>(level) >= journal_floor) {
		record_in_journal(category, level, message);
	}

	if (t_listener_depth > 0) return;
	std::shared_ptr<const listener_list> listeners;
	{
		std::lock_guard listeners_lock(s_listeners_mutex);
		listeners = s_listeners;
	}
	if (!listeners) return;
	listener_scope scope;
	for (const auto& item : *listeners) {
		std::lock_guard call_lock(item->call_mutex);
		if (item->removed.load()) continue;
		t_running_listener_id = item->id;
		item->fn(category, level, message);
		t_running_listener_id = 0;
	}
}

engine::log_level engine::current_log_level()
{
	switch (s_global_level) {
	case spdlog::level::trace: return log_level::trace;
	case spdlog::level::debug: return log_level::debug;
	case spdlog::level::info: return log_level::info;
	case spdlog::level::warn: return log_level::warn;
	default: return log_level::error;
	}
}

void engine::set_log_level(log_level level)
{
	auto spd_level = to_spdlog_level(level);
	s_global_level = spd_level;
	spdlog::set_level(spd_level);
}

void engine::set_category_level(std::string_view category, log_level level)
{
	auto logger = get_or_create_logger(category);
	logger->set_level(to_spdlog_level(level));
}

void engine::set_log_file(std::string_view path)
{
	{
		std::lock_guard lock(s_logger_mutex);
		s_log_file_path = std::string(path);
	}

	if (!s_initialized) return; // will be applied in init_logger()

	spdlog::sink_ptr new_sink;
	if (!path.empty()) {
		new_sink = make_file_sink(path);
		if (!new_sink) return;
	}

	// The replay and the swap are one step under the lock: a line logged meanwhile is either in the snapshot or goes to
	// the new sinks, never both. A line written to the old sinks just before the swap but journaled after the snapshot is not in
	// the file (it stays in the console).
	std::lock_guard lock(s_logger_mutex);
	if (new_sink && !s_file_sink) {
		replay_journal_into(*new_sink);
	}

	// Replace the old file sink (an empty path: drop it)
	if (s_file_sink) {
		auto it = std::find(s_sinks.begin(), s_sinks.end(), s_file_sink);
		if (it != s_sinks.end()) {
			if (new_sink) {
				*it = new_sink;
			} else {
				s_sinks.erase(it);
			}
		}
	} else if (new_sink) {
		s_sinks.push_back(new_sink);
	}
	s_file_sink = new_sink;

	// Rebuild all existing loggers with updated sinks
	std::vector<std::pair<std::string, spdlog::level::level_enum>> made;
	for (const auto& [name, logger] : s_loggers) made.emplace_back(name, logger->level());
	for (const auto& [name, level] : made) {
		spdlog::drop(name);
		register_category_logger(name, level);
	}
}

std::string engine::log_file_path()
{
	std::lock_guard lock(s_logger_mutex);
	return s_log_file_path;
}

void engine::flush_log()
{
	spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) { logger->flush(); });
}

void engine::set_log_flush_interval(std::chrono::seconds interval)
{
	spdlog::flush_every(interval);
}

void engine::set_category_file(std::string_view category, std::string_view path)
{
	auto cat_sink = make_file_sink(path);
	if (!cat_sink) return;

	const auto level = get_or_create_logger(category)->level();

	std::lock_guard lock(s_logger_mutex);
	const std::string key(category);
	s_category_sinks[key].push_back(std::move(cat_sink));
	spdlog::drop(key);
	register_category_logger(key, level);
}

engine::log_sink_handle engine::add_log_sink(log_callback_t callback)
{
	if (!callback) return {};
	auto added = std::make_shared<listener>();
	added->fn = std::move(callback);

	std::lock_guard lock(s_listeners_mutex);
	added->id = s_next_listener_id++;
	auto next = s_listeners ? std::make_shared<listener_list>(*s_listeners) : std::make_shared<listener_list>();
	next->push_back(added);
	s_listeners = std::move(next);
	return log_sink_handle(added->id);
}

std::size_t engine::log_sink_count()
{
	std::lock_guard lock(s_listeners_mutex);
	return s_listeners ? s_listeners->size() : 0;
}

std::size_t engine::console_sink_count(console_target target)
{
	std::lock_guard lock(s_logger_mutex);
	return static_cast<std::size_t>(std::count_if(s_sinks.begin(), s_sinks.end(), [target](const spdlog::sink_ptr& sink) {
		return target == console_target::stderr_
			? std::dynamic_pointer_cast<spdlog::sinks::stderr_color_sink_mt>(sink) != nullptr
			: std::dynamic_pointer_cast<spdlog::sinks::stdout_color_sink_mt>(sink) != nullptr;
	}));
}

void engine::remove_log_sink(std::uint64_t id)
{
	std::shared_ptr<listener> taken;
	{
		std::lock_guard lock(s_listeners_mutex);
		if (!s_listeners) return;
		const auto found = std::find_if(s_listeners->begin(), s_listeners->end(),
			[id](const std::shared_ptr<listener>& item) { return item->id == id; });
		if (found == s_listeners->end()) return;
		taken = *found;
		auto next = std::make_shared<listener_list>(*s_listeners);
		next->erase(next->begin() + (found - s_listeners->begin()));
		s_listeners = std::move(next);
	}
	// From inside another sink's callback, waiting for this sink's call could lock-cycle with it: take effect without
	// waiting (the flag keeps the ones that already hold a copy of the list away).
	if (t_listener_depth > 0 && id != t_running_listener_id) {
		taken->removed.store(true);
		return;
	}
	// Waits for a call in flight on another thread.
	std::lock_guard call_lock(taken->call_mutex);
	taken->removed.store(true);
}

void engine::set_log_journal_min_level(std::optional<log_level> level)
{
	s_journal_min_level.store(level ? static_cast<int>(*level) : -1, std::memory_order_relaxed);
}

std::optional<engine::log_level> engine::log_journal_min_level()
{
	const int floor = s_journal_min_level.load(std::memory_order_relaxed);
	if (floor < 0) return std::nullopt;
	return static_cast<log_level>(floor);
}

void engine::set_log_journal_capacity(std::size_t entries)
{
	std::lock_guard lock(s_journal_mutex);
	s_journal_capacity = entries;
	while (s_journal.size() > entries) {
		drop_oldest_in_journal();
	}
}

engine::log_journal_size engine::log_journal_held()
{
	std::lock_guard lock(s_journal_mutex);
	return { s_journal.size(), s_journal_bytes };
}

std::size_t engine::log_journal_capacity()
{
	std::lock_guard lock(s_journal_mutex);
	return s_journal_capacity;
}

std::uint64_t engine::log_journal_next_seq()
{
	std::lock_guard lock(s_journal_mutex);
	return s_journal_next_seq;
}

engine::log_page engine::read_log_journal(const log_query& query)
{
	log_page page;
	const std::size_t limit = std::max<std::size_t>(query.limit, 1);

	std::lock_guard lock(s_journal_mutex);
	const std::uint64_t oldest = s_journal.empty() ? s_journal_next_seq : s_journal.front().seq;
	page.dropped = query.since_seq != 0 && query.since_seq < oldest;
	page.next_seq = s_journal_next_seq;

	std::size_t index = static_cast<std::size_t>(std::max(query.since_seq, oldest) - oldest);
	for (; index < s_journal.size(); ++index) {
		const log_entry& entry = s_journal[index];
		if (entry.level < query.min_level || !category_matches(query.category, entry.category)) continue;
		if (page.entries.size() == limit) {
			page.next_seq = entry.seq;
			break;
		}
		page.entries.push_back(entry);
	}
	return page;
}
