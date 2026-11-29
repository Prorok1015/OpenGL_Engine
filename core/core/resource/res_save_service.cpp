#include <snk/resource/res_save_service.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/platform/plt_beneath.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/resource/res_save_envelope.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <utility>

struct res::save_service::shared_state
{
	struct slot_state {
		std::uint64_t issued = 0;
		std::uint32_t pending = 0;
		// The tickets of the calls not finished yet: a call runs when it is the lowest of them.
		std::set<std::uint64_t> open;
	};
	std::mutex mutex;
	std::condition_variable turn;
	std::map<std::string, slot_state> slots;
	std::uint64_t queued_bytes = 0;
	std::uint64_t queue_limit = res::save_service::k_max_queued_bytes;
};

namespace {
	namespace fs = std::filesystem;
	using state_t = res::save_service::shared_state;

	constexpr std::string_view k_saves_folder = "saves";
	constexpr std::string_view k_save_extension = ".sav";
	constexpr std::string_view k_reserved_suffixes[] = { ".bak", ".tmp", ".corrupt", ".discarded" };
	constexpr std::size_t k_max_listed_in_a_folder = 4096;

	res::save_result failure(res::save_status status, std::string error)
	{
		res::save_result result;
		result.status = status;
		result.error = std::move(error);
		return result;
	}

	char lower_of(char c)
	{
		return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
	}

	std::string lowered(std::string_view text)
	{
		std::string out(text);
		std::ranges::transform(out, out.begin(), lower_of);
		return out;
	}

	bool ends_with_ignoring_case(std::string_view text, std::string_view suffix)
	{
		return text.size() >= suffix.size() && lowered(text.substr(text.size() - suffix.size())) == suffix;
	}

	bool valid_utf8(std::string_view text)
	{
		std::size_t i = 0;
		while (i < text.size()) {
			const auto lead = static_cast<unsigned char>(text[i]);
			std::size_t extra = 0;
			std::uint32_t code = 0;
			if (lead < 0x80) {
				++i;
				continue;
			} else if (lead >= 0xC2 && lead <= 0xDF) {
				extra = 1;
				code = lead & 0x1F;
			} else if (lead >= 0xE0 && lead <= 0xEF) {
				extra = 2;
				code = lead & 0x0F;
			} else if (lead >= 0xF0 && lead <= 0xF4) {
				extra = 3;
				code = lead & 0x07;
			} else {
				return false;
			}
			if (i + extra >= text.size()) return false;
			for (std::size_t k = 1; k <= extra; ++k) {
				const auto next = static_cast<unsigned char>(text[i + k]);
				if ((next & 0xC0) != 0x80) return false;
				code = (code << 6) | (next & 0x3F);
			}
			if ((extra == 2 && code < 0x800) || (extra == 3 && code < 0x10000) || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
				return false;
			}
			i += extra + 1;
		}
		return true;
	}

	std::uint64_t now_milliseconds()
	{
		return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
	}

	std::string random_hex()
	{
		thread_local std::mt19937_64 random{ std::random_device{}() };
		return std::format("{:016x}", random());
	}

	std::string temp_leaf_of(const fs::path& leaf)
	{
		return std::format(".{}.{}.tmp", fs_paths::utf8_of(leaf), random_hex());
	}

	// What a temp file of the service is called: .<name>.<16 hex digits>.tmp
	bool is_temp_file_name(std::string_view name)
	{
		constexpr std::size_t k_tail = 1 + 16 + 4;
		if (name.size() <= k_tail + 1 || name.front() != '.' || !name.ends_with(".tmp")) return false;
		const std::string_view digits = name.substr(name.size() - 4 - 16, 16);
		return name[name.size() - k_tail] == '.' && std::ranges::all_of(digits, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
	}

	// What one file of a slot turned out to be.
	struct examined {
		enum class state { missing, good, bad, unsupported, unreadable } what = state::missing;
		std::vector<std::byte> payload;
		std::uint32_t format_version = 0;
		std::string why;
	};

	std::string envelope_problem(res::envelope_status status)
	{
		switch (status) {
		case res::envelope_status::ok: return {};
		case res::envelope_status::too_short: return "too short to hold the header of a save";
		case res::envelope_status::bad_magic: return "not a save file (the magic is wrong)";
		case res::envelope_status::unsupported_version: return "written by a newer build";
		case res::envelope_status::bad_size: return "the size in the header is not the size of the file";
		case res::envelope_status::bad_hash: return "the SHA-256 is not that of the content";
		case res::envelope_status::bad_version: return "the version of the envelope is 0";
		}
		return "damaged";
	}

	// What a file parked by move_aside is called: <name>.corrupt.<16 hex>.old or <name>.discarded.<16 hex>.old
	bool is_parked_file_name(std::string_view name)
	{
		constexpr std::size_t k_tail = 1 + 16 + 4;
		if (name.size() <= k_tail || !name.ends_with(".old")) return false;
		const std::string_view digits = name.substr(name.size() - 4 - 16, 16);
		if (name[name.size() - k_tail] != '.' || !std::ranges::all_of(digits, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
			return false;
		}
		return name.substr(0, name.size() - k_tail).ends_with(".corrupt");
	}

	// The first `count` bytes of a file of any size (fewer when it is shorter); empty when it cannot be read.
	std::vector<std::byte> read_first_bytes(const fs::path& root, const fs::path& folder, const fs::path& leaf, std::size_t count)
	{
		std::vector<std::byte> first;
		platform::beneath::read_request request;
		request.root = root;
		request.folder = folder;
		request.leaf = leaf;
		request.max_bytes = std::numeric_limits<std::uint64_t>::max();
		const platform::beneath::read_result found = platform::beneath::read_beneath_stream(request, [&](std::span<const std::byte> piece) {
			const std::size_t wanted = std::min(count - first.size(), piece.size());
			first.insert(first.end(), piece.begin(), piece.begin() + static_cast<std::ptrdiff_t>(wanted));
			return first.size() < count;
		});
		if (found.status != platform::beneath::read_status::ok) first.clear();
		return first;
	}

	enum class aside_result { nothing_there, moved, failed };

	// Sets the file `name` aside as <name><suffix>. The one set aside before is parked, not deleted, until the new one is in
	// place: a failed move gives it back. A file over the size of a save is a file all the same. `after_parking` is called
	// between the two moves (tests).
	aside_result move_aside(platform::beneath::pinned_root& pinned, const fs::path& root, const fs::path& folder, const fs::path& name,
		std::string_view suffix, std::string_view slot, const std::function<void()>& after_parking)
	{
		fs::path moved = name;
		moved += suffix;
		const auto stamp = [&](const fs::path& leaf) {
			platform::beneath::read_request request;
			request.root = root;
			request.folder = folder;
			request.leaf = leaf;
			request.max_bytes = res::save_service::k_max_bytes;
			request.stamp_only = true;
			std::vector<std::byte> none;
			return platform::beneath::read_beneath(request, none).status;
		};
		const auto is_a_file = [](platform::beneath::read_status status) {
			return status == platform::beneath::read_status::ok || status == platform::beneath::read_status::too_large;
		};
		const platform::beneath::read_status here = stamp(name);
		if (here == platform::beneath::read_status::missing) return aside_result::nothing_there;
		if (!is_a_file(here)) {
			egLOG_WARN("save", "'{}': '{}' is not a file to set aside", slot, fs_paths::utf8_of(name));
			return aside_result::failed;
		}
		const platform::beneath::read_status before = stamp(moved);
		const bool had_one_before = before != platform::beneath::read_status::missing;
		if (had_one_before && !is_a_file(before)) {
			egLOG_WARN("save", "'{}': '{}' stays where it is: what is at '{}' is not a file to replace", slot, fs_paths::utf8_of(name), fs_paths::utf8_of(moved));
			return aside_result::failed;
		}
		const auto move = [&](const fs::path& from, const fs::path& to) {
			platform::beneath::rename_request request;
			request.from_folder = folder;
			request.from_leaf = from;
			request.to_folder = folder;
			request.to_leaf = to;
			return platform::beneath::rename_beneath(pinned, request);
		};
		fs::path parked = moved;
		parked += std::format(".{}.old", random_hex());
		if (had_one_before) {
			if (std::string error = move(moved, parked); !error.empty()) {
				egLOG_WARN("save", "'{}': the file set aside before could not be parked, '{}' stays: {}", slot, fs_paths::utf8_of(name), error);
				return aside_result::failed;
			}
		}
		if (after_parking) after_parking();
		if (std::string error = move(name, moved); !error.empty()) {
			egLOG_WARN("save", "'{}': '{}' could not be set aside: {}", slot, fs_paths::utf8_of(name), error);
			if (had_one_before) {
				if (std::string back = move(parked, moved); !back.empty()) {
					egLOG_WARN("save", "'{}': the file set aside before stays as '{}': {}", slot, fs_paths::utf8_of(parked), back);
				}
			}
			return aside_result::failed;
		}
		if (had_one_before) {
			if (std::string error = platform::beneath::remove_beneath(pinned, folder, parked, true); !error.empty()) {
				egLOG_WARN("save", "'{}': the file set aside before stays as '{}': {}", slot, fs_paths::utf8_of(parked), error);
			}
		}
		egLOG_WARN("save", "'{}': '{}' set aside as '{}'", slot, fs_paths::utf8_of(name), fs_paths::utf8_of(moved));
		return aside_result::moved;
	}

	// Takes its share of the queue on construction and gives it back once: when its write is done, or when the task is
	// dropped without running (cancelled), whichever comes first.
	struct ticket_holder {
		std::shared_ptr<state_t> state;
		std::string key;
		std::uint64_t ticket = 0;
		std::uint64_t bytes = 0;
		bool released = false;

		void release()
		{
			{
				std::lock_guard lock{ state->mutex };
				if (std::exchange(released, true)) return;
				state->queued_bytes -= bytes;
				const auto found = state->slots.find(key);
				if (found != state->slots.end()) {
					found->second.open.erase(ticket);
					if (--found->second.pending == 0) state->slots.erase(found);
				}
			}
			state->turn.notify_all();
		}
		~ticket_holder() { release(); }
	};

	// Calls on one slot run in the order they were made: the io lane has two threads and starts its tasks in order, so the
	// one this waits for has started (or is done) and cannot be stuck behind it.
	void wait_for_turn(state_t& state, const std::string& key, std::uint64_t ticket)
	{
		std::unique_lock lock{ state.mutex };
		state.turn.wait(lock, [&] {
			const auto found = state.slots.find(key);
			return found == state.slots.end() || found->second.open.empty() || *found->second.open.begin() >= ticket;
		});
	}
}

res::save_service::save_service(ds::task_system& tasks, resource_system& resources)
	: m_tasks(tasks), m_resources(resources), m_state(std::make_shared<shared_state>())
{
}

res::save_service::~save_service()
{
	m_tasks.wait_idle(m_life);
}

void res::save_service::flush()
{
	m_tasks.wait_idle(m_life);
}

std::string res::save_service::slot_problem(std::string_view slot)
{
	if (!valid_utf8(slot)) return "the name is not valid UTF-8";
	if (std::string problem = portable_path_problem(slot); !problem.empty()) return problem;
	if (slot.size() > k_max_slot_bytes) return std::format("the name is over {} bytes", k_max_slot_bytes);
	for (const char c : slot) {
		const bool allowed = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ' ' || c == '/';
		if (!allowed) {
			return "only a-z, 0-9, space, '_', '-', '.' and '/' are allowed: the names of two slots never differ by case alone";
		}
	}
	std::size_t begin = 0;
	while (begin <= slot.size()) {
		const std::size_t end = slot.find('/', begin);
		const std::string_view part = slot.substr(begin, end == std::string_view::npos ? end : end - begin);
		if (part.size() > k_max_name_bytes) return std::format("a part of the name is over {} bytes", k_max_name_bytes);
		if (part.front() == '.') return "a part starting with a dot is hidden";
		for (const std::string_view suffix : k_reserved_suffixes) {
			if (ends_with_ignoring_case(part, suffix)) return std::format("a part ending in {} is a file of the service itself", suffix);
		}
		if (end == std::string_view::npos) break;
		begin = end + 1;
	}
	return {};
}

void res::save_service::set_stage_hook_for_tests(std::function<void(save_stage)> hook)
{
	std::lock_guard lock{ m_io_mutex };
	m_stage_hook = std::move(hook);
}

void res::save_service::set_task_start_hook_for_tests(std::function<void(std::string_view)> hook)
{
	std::lock_guard lock{ m_io_mutex };
	m_task_start_hook = std::move(hook);
}

void res::save_service::run_task_start_hook(std::string_view what)
{
	std::function<void(std::string_view)> hook;
	{
		std::lock_guard lock{ m_io_mutex };
		hook = m_task_start_hook;
	}
	if (hook) hook(what);
}

void res::save_service::set_queue_limit_for_tests(std::uint64_t bytes)
{
	std::lock_guard lock{ m_state->mutex };
	m_state->queue_limit = bytes;
}

void res::save_service::set_write_hook_for_tests(platform::beneath::write_hook hook)
{
	std::lock_guard lock{ m_io_mutex };
	m_write_hook = std::move(hook);
}

ds::task_handle<res::save_result> res::save_service::write(std::string_view slot, std::vector<std::byte> bytes, save_options options)
{
	return enqueue_write(slot, std::move(bytes), std::nullopt, std::move(options));
}

ds::task_handle<res::save_result> res::save_service::enqueue_write(std::string_view slot_view, std::vector<std::byte> bytes,
	std::optional<std::uint32_t> seal_with, save_options options)
{
	ASSERT_MSG(!ds::detail::on_worker_thread(), "save_service::write: call it from the main thread, not from a task: the calls of a slot run in the order they are made");
	std::string slot{ slot_view };
	const ds::task_desc desc{ .name = std::format("save {}", slot), .category = "save" };

	const auto answer = [&](save_result result) {
		return m_tasks.run(ds::lane::io, desc, m_life, [result = std::move(result)](ds::task_context&) { return result; });
	};
	if (std::string problem = slot_problem(slot); !problem.empty()) {
		return answer(failure(save_status::refused, std::format("'{}' is not a name of a save: {}", slot, problem)));
	}
	// What goes to disk: the game's bytes and, sealed, the header before them.
	const std::uint64_t to_write = bytes.size() + (seal_with ? k_save_header_bytes : 0);
	if (to_write > k_max_bytes) {
		return answer(failure(save_status::too_large, std::format("{} bytes, the limit is {}", to_write, k_max_bytes)));
	}
	const std::vector<fs::path> roots = m_resources.mount_roots(tag::user);
	if (roots.empty()) {
		return answer(failure(save_status::refused, "user:// is not mounted"));
	}

	// One slot of one folder, whatever the case of its name: a file system may not tell x from X.
	const fs::path& root = roots.back();
	std::string key = lowered(fs_paths::utf8_of(root));
	key += '\n';
	key += lowered(slot);
	std::uint64_t ticket = 0;
	std::uint64_t queued_before = 0;
	std::uint64_t queue_limit = 0;
	bool busy = false;
	// From the ticket to the submit: the order of the tickets of a slot is the order of the tasks in the queue, whatever threads call.
	std::unique_lock enqueue{ m_enqueue_mutex };
	{
		std::lock_guard lock{ m_state->mutex };
		queued_before = m_state->queued_bytes;
		queue_limit = m_state->queue_limit;
		busy = queued_before + to_write > m_state->queue_limit;
		if (!busy) {
			m_state->queued_bytes += to_write;
			shared_state::slot_state& state = m_state->slots[key];
			ticket = ++state.issued;
			++state.pending;
			state.open.insert(ticket);
		}
	}
	if (busy) {
		enqueue.unlock();
		return answer(failure(save_status::busy, std::format("{} bytes are waiting to be written, the limit is {}", queued_before, queue_limit)));
	}
	auto holder = std::make_shared<ticket_holder>();
	holder->state = m_state;
	holder->key = key;
	holder->ticket = ticket;
	holder->bytes = to_write;
	auto data = std::make_shared<const std::vector<std::byte>>(std::move(bytes));
	return m_tasks.run(ds::lane::io, desc, m_life,
		[this, root, slot = std::move(slot), key = std::move(key), ticket, data, seal_with, options = std::move(options), holder](ds::task_context&) {
			run_task_start_hook("write");
			wait_for_turn(*holder->state, key, ticket);
			save_result result;
			try {
				std::vector<std::byte> sealed;
				std::span<const std::byte> to_disk = *data;
				if (seal_with) {
					sealed = seal_save(*data, *seal_with);
					to_disk = sealed;
				}
				result = write_now(root, slot, to_disk, options);
			} catch (const std::exception& problem) {
				egLOG_WARN("save", "'{}' not saved: {}", slot, problem.what());
				result = failure(save_status::io_error, std::format("not made ready to be written: {}", problem.what()));
			} catch (...) {
				result = failure(save_status::io_error, "not made ready to be written");
			}
			holder->release();
			return result;
		});
}

ds::task_handle<res::save_result> res::save_service::write_enveloped(std::string_view slot, std::span<const std::byte> game_bytes,
	std::uint32_t format_version)
{
	save_options options;
	options.is_valid = [](std::span<const std::byte> file) { return open_save(file).status == envelope_status::ok; };
	// An older build must not overwrite a save a newer one wrote: its file is left as it is.
	options.keep_untouched = [](std::span<const std::byte> file) { return open_save(file).status == envelope_status::unsupported_version; };
	options.keep_untouched_by_header = [](std::span<const std::byte> first) { return check_save_header(first) == envelope_status::unsupported_version; };
	// The envelope is made on the io lane, after the checks of the write: only the game's bytes are copied here.
	return enqueue_write(slot, std::vector<std::byte>(game_bytes.begin(), game_bytes.end()), format_version, std::move(options));
}

ds::task_handle<res::load_result> res::save_service::read(std::string_view slot)
{
	return enqueue_read(slot, false);
}

ds::task_handle<res::load_result> res::save_service::read_backup(std::string_view slot)
{
	return enqueue_read(slot, true);
}

ds::task_handle<res::load_result> res::save_service::enqueue_read(std::string_view slot_view, bool backup_only)
{
	std::string slot{ slot_view };
	const ds::task_desc desc{ .name = std::format("load {}", slot), .category = "save" };
	const auto answer = [&](load_result result) {
		return m_tasks.run(ds::lane::io, desc, m_life, [result = std::move(result)](ds::task_context&) { return result; });
	};
	const auto refused = [](std::string why) {
		load_result result;
		result.status = load_status::refused;
		result.error = std::move(why);
		return result;
	};
	if (std::string problem = slot_problem(slot); !problem.empty()) {
		return answer(refused(std::format("'{}' is not a name of a save: {}", slot, problem)));
	}
	const std::vector<fs::path> roots = m_resources.mount_roots(tag::user);
	if (roots.empty()) return answer(refused("user:// is not mounted"));
	return m_tasks.run(ds::lane::io, desc, m_life, [this, root = roots.back(), slot = std::move(slot), backup_only](ds::task_context&) {
		return read_now(root, slot, backup_only);
	});
}

ds::task_handle<res::save_result> res::save_service::discard(std::string_view slot_view)
{
	ASSERT_MSG(!ds::detail::on_worker_thread(), "save_service::discard: call it from the main thread, not from a task: the calls of a slot run in the order they are made");
	std::string slot{ slot_view };
	const ds::task_desc desc{ .name = std::format("discard {}", slot), .category = "save" };
	const auto answer = [&](save_result result) {
		return m_tasks.run(ds::lane::io, desc, m_life, [result = std::move(result)](ds::task_context&) { return result; });
	};
	if (std::string problem = slot_problem(slot); !problem.empty()) {
		return answer(failure(save_status::refused, std::format("'{}' is not a name of a save: {}", slot, problem)));
	}
	const std::vector<fs::path> roots = m_resources.mount_roots(tag::user);
	if (roots.empty()) return answer(failure(save_status::refused, "user:// is not mounted"));
	const fs::path& root = roots.back();
	std::string key = lowered(fs_paths::utf8_of(root));
	key += '\n';
	key += lowered(slot);
	std::uint64_t ticket = 0;
	std::lock_guard enqueue{ m_enqueue_mutex };
	{
		std::lock_guard lock{ m_state->mutex };
		shared_state::slot_state& state = m_state->slots[key];
		ticket = ++state.issued;
		++state.pending;
		state.open.insert(ticket);
	}
	auto holder = std::make_shared<ticket_holder>();
	holder->state = m_state;
	holder->key = key;
	holder->ticket = ticket;
	return m_tasks.run(ds::lane::io, desc, m_life, [this, root, slot = std::move(slot), key = std::move(key), ticket, holder](ds::task_context&) {
		run_task_start_hook("discard");
		wait_for_turn(*holder->state, key, ticket);
		save_result result = discard_now(root, slot);
		holder->release();
		return result;
	});
}

res::load_result res::save_service::read_now(const fs::path& root, const std::string& slot, bool backup_only)
{
	std::lock_guard io{ m_io_mutex };
	load_result result;
	try {
		const fs::path relative = fs_paths::path_from_utf8(std::format("{}/{}{}", k_saves_folder, slot, k_save_extension));
		const fs::path folder = relative.parent_path();
		const fs::path leaf = relative.filename();
		fs::path backup_leaf = leaf;
		backup_leaf += ".bak";
		platform::beneath::pinned_root pinned{ root };
		ensure_swept(pinned, root, folder);

		const auto examine = [&](const fs::path& name) {
			examined out;
			std::vector<std::byte> file;
			platform::beneath::read_request request;
			request.root = root;
			request.folder = folder;
			request.leaf = name;
			request.max_bytes = k_max_bytes;
			const platform::beneath::read_result found = platform::beneath::read_beneath(request, file);
			switch (found.status) {
			case platform::beneath::read_status::missing:
				break;
			case platform::beneath::read_status::too_large:
				// Not read whole, but its header says whether a newer build wrote it.
				if (check_save_header(read_first_bytes(root, folder, name, k_save_header_prefix_bytes)) == envelope_status::unsupported_version) {
					out.what = examined::state::unsupported;
					out.why = envelope_problem(envelope_status::unsupported_version);
				} else {
					out.what = examined::state::bad;
					out.why = std::format("over {} bytes", k_max_bytes);
				}
				break;
			case platform::beneath::read_status::not_regular:
			case platform::beneath::read_status::failed:
				out.what = examined::state::unreadable;
				out.why = found.error.empty() ? std::string{ "not a regular file" } : found.error;
				break;
			case platform::beneath::read_status::ok: {
				const opened_save opened = open_save(file);
				if (opened.status == envelope_status::ok) {
					out.what = examined::state::good;
					out.format_version = opened.format_version;
					out.payload.assign(opened.bytes.begin(), opened.bytes.end());
				} else if (opened.status == envelope_status::unsupported_version) {
					out.what = examined::state::unsupported;
					out.why = envelope_problem(opened.status);
				} else {
					out.what = examined::state::bad;
					out.why = envelope_problem(opened.status);
				}
				break;
			}
			}
			return out;
		};
		const std::function<void()> parked = [this] {
			if (m_stage_hook) m_stage_hook(save_stage::set_aside_parked);
		};
		const auto set_aside = [&](const fs::path& name) {
			if (move_aside(pinned, root, folder, name, ".corrupt", slot, parked) == aside_result::moved) ++result.set_aside;
		};

		examined target;
		if (!backup_only) {
			target = examine(leaf);
			if (target.what == examined::state::good) {
				result.status = load_status::ok;
				result.bytes = std::move(target.payload);
				result.format_version = target.format_version;
				return result;
			}
			// A save of a newer build is not replaced by what an older one can read: its backup is not used, but the game is
			// told whether it could be asked for (read_backup).
			if (target.what == examined::state::unsupported) {
				result.status = load_status::unsupported_version;
				result.error = std::format("the slot's file is {}", target.why);
				result.backup_readable = examine(backup_leaf).what == examined::state::good;
				return result;
			}
		}
		examined backup = examine(backup_leaf);
		if (backup.what == examined::state::good) {
			if (target.what == examined::state::bad) set_aside(leaf);
			result.status = load_status::ok_from_backup;
			result.used_backup = true;
			result.bytes = std::move(backup.payload);
			result.format_version = backup.format_version;
			if (backup_only) {
				result.error = "the backup was asked for";
			} else {
				result.error = target.what == examined::state::missing ? std::string{ "the slot's file is missing" }
					: std::format("the slot's file is {}", target.why);
			}
			egLOG_WARN("save", "'{}': read from its backup, {}", slot, result.error);
			return result;
		}

		if (target.what == examined::state::bad) set_aside(leaf);
		if (backup.what == examined::state::bad) set_aside(backup_leaf);
		const bool any_bad = target.what == examined::state::bad || backup.what == examined::state::bad;
		const bool any_unreadable = target.what == examined::state::unreadable || backup.what == examined::state::unreadable;
		if (backup.what == examined::state::unsupported) {
			result.status = load_status::unsupported_version;
			result.error = std::format("the backup is {}", backup.why);
		} else if (any_bad) {
			result.status = load_status::corrupt;
			if (backup_only) {
				result.error = std::format("no whole backup: it is {}", backup.why);
			} else {
				result.error = std::format("no whole file: the slot's file is {}, its backup is {}",
					target.what == examined::state::missing ? std::string{ "missing" } : target.why,
					backup.what == examined::state::missing ? std::string{ "missing" } : backup.why);
			}
		} else if (any_unreadable) {
			result.status = load_status::io_error;
			result.error = target.what == examined::state::unreadable ? target.why : backup.why;
		} else {
			result.status = load_status::missing;
		}
		return result;
	} catch (const std::exception& problem) {
		egLOG_WARN("save", "'{}' not read: {}", slot, problem.what());
		result.status = load_status::io_error;
		result.error = problem.what();
		return result;
	}
}

res::save_result res::save_service::discard_now(const fs::path& root, const std::string& slot)
{
	std::lock_guard io{ m_io_mutex };
	try {
		const fs::path relative = fs_paths::path_from_utf8(std::format("{}/{}{}", k_saves_folder, slot, k_save_extension));
		const fs::path folder = relative.parent_path();
		const fs::path leaf = relative.filename();
		fs::path backup_leaf = leaf;
		backup_leaf += ".bak";
		platform::beneath::pinned_root pinned{ root };
		ensure_swept(pinned, root, folder);
		const std::function<void()> parked = [this] {
			if (m_stage_hook) m_stage_hook(save_stage::set_aside_parked);
		};
		save_result result;
		bool failed = false;
		std::string stamp_problem;
		const std::string stamp = next_discard_stamp(pinned, folder, leaf, backup_leaf, stamp_problem);
		if (!stamp_problem.empty()) {
			egLOG_WARN("save", "'{}' not discarded: {}", slot, stamp_problem);
			return failure(save_status::io_error, std::move(stamp_problem));
		}
		const std::string discarded_suffix = ".discarded." + stamp;
		for (const fs::path& name : { leaf, backup_leaf }) {
			switch (move_aside(pinned, root, folder, name, discarded_suffix, slot, parked)) {
			case aside_result::moved: ++result.bytes; break;
			case aside_result::failed: failed = true; break;
			case aside_result::nothing_there: break;
			}
		}
		if (failed) {
			return failure(save_status::io_error, "a file of the slot could not be set aside (see the log); the others were");
		}
		trim_discarded(pinned, folder, leaf, backup_leaf, stamp);
		return result;
	} catch (const std::exception& problem) {
		egLOG_WARN("save", "'{}' not discarded: {}", slot, problem.what());
		return failure(save_status::io_error, std::format("interrupted: {}", problem.what()));
	}
}

void res::save_service::ensure_swept(platform::beneath::pinned_root& pinned, const fs::path& root, const fs::path& folder)
{
	if (m_swept.insert(lowered(fs_paths::utf8_of(root)) + '\n' + lowered(fs_paths::utf8_of(folder))).second) {
		sweep_stale_temp_files(pinned, folder);
	}
}

void res::save_service::sweep_stale_temp_files(platform::beneath::pinned_root& pinned, const fs::path& folder)
{
	const platform::beneath::list_result listed = platform::beneath::list_beneath(pinned, folder, k_max_listed_in_a_folder);
	if (!listed.error.empty()) {
		egLOG_WARN("save", "cannot look for the files a crash left in '{}': {}", fs_paths::utf8_of(folder), listed.error);
		return;
	}
	for (const platform::beneath::listed_entry& entry : listed.entries) {
		const std::string name = fs_paths::utf8_of(entry.name);
		if (entry.kind != platform::beneath::entry_kind::file || !(is_temp_file_name(name) || is_parked_file_name(name))) continue;
		if (std::string error = platform::beneath::remove_beneath(pinned, folder, entry.name, true); !error.empty()) {
			egLOG_WARN("save", "the file '{}' a crash left was not removed: {}", name, error);
		}
	}
}

std::map<std::string, std::vector<fs::path>> res::save_service::discarded_copies(platform::beneath::pinned_root& pinned, const fs::path& folder,
	const fs::path& leaf, const fs::path& backup_leaf, std::string& error)
{
	std::map<std::string, std::vector<fs::path>> generations;
	const platform::beneath::list_result listed = platform::beneath::list_beneath(pinned, folder, k_max_listed_in_a_folder);
	if (!listed.error.empty()) {
		error = std::format("cannot look for the discarded copies in '{}': {}", fs_paths::utf8_of(folder), listed.error);
		return generations;
	}
	if (listed.truncated) {
		error = std::format("'{}' holds over {} files: the discarded copies cannot all be seen", fs_paths::utf8_of(folder), k_max_listed_in_a_folder);
		return generations;
	}
	const std::string slot_prefix = fs_paths::utf8_of(leaf) + ".discarded.";
	const std::string backup_prefix = fs_paths::utf8_of(backup_leaf) + ".discarded.";
	const auto is_stamp = [](std::string_view tail) {
		return tail.size() == k_discard_stamp_digits && std::ranges::all_of(tail, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	};
	for (const platform::beneath::listed_entry& entry : listed.entries) {
		const std::string name = fs_paths::utf8_of(entry.name);
		if (entry.kind != platform::beneath::entry_kind::file) continue;
		for (const std::string& prefix : { slot_prefix, backup_prefix }) {
			if (name.starts_with(prefix) && is_stamp(std::string_view{ name }.substr(prefix.size()))) generations[name.substr(prefix.size())].push_back(entry.name);
		}
	}
	return generations;
}

std::string res::save_service::next_discard_stamp(platform::beneath::pinned_root& pinned, const fs::path& folder, const fs::path& leaf,
	const fs::path& backup_leaf, std::string& error)
{
	constexpr std::uint64_t k_last_stamp = (1ull << (4 * k_discard_stamp_digits)) - 1;
	std::uint64_t stamp = now_milliseconds();
	const auto generations = discarded_copies(pinned, folder, leaf, backup_leaf, error);
	if (!error.empty()) return {};
	if (!generations.empty()) {
		const std::uint64_t newest = std::stoull(generations.rbegin()->first, nullptr, 16);
		if (newest >= k_last_stamp) {
			error = "the discarded copies of the slot have the last stamp there is";
			return {};
		}
		stamp = std::max(stamp, newest + 1);
	}
	if (stamp > k_last_stamp) {
		error = "the clock is past the last stamp there is";
		return {};
	}
	return std::format("{:0{}x}", stamp, k_discard_stamp_digits);
}

void res::save_service::trim_discarded(platform::beneath::pinned_root& pinned, const fs::path& folder, const fs::path& leaf, const fs::path& backup_leaf,
	const std::string& just_made)
{
	std::string error;
	auto generations = discarded_copies(pinned, folder, leaf, backup_leaf, error);
	if (!error.empty()) {
		egLOG_WARN("save", "the old discarded copies stay: {}", error);
		return;
	}
	while (generations.size() > k_kept_discarded && generations.begin()->first != just_made) {
		for (const fs::path& old : generations.begin()->second) {
			if (std::string error = platform::beneath::remove_beneath(pinned, folder, old, true); !error.empty()) {
				egLOG_WARN("save", "the old discarded copy '{}' was not removed: {}", fs_paths::utf8_of(old), error);
			}
		}
		generations.erase(generations.begin());
	}
}

res::save_result res::save_service::write_now(const fs::path& root, const std::string& slot,
	std::span<const std::byte> bytes, const save_options& options)
{
	std::lock_guard io{ m_io_mutex };

	const auto stage = [this](save_stage at) {
		if (m_stage_hook) m_stage_hook(at);
	};
	try {
		const fs::path relative = fs_paths::path_from_utf8(std::format("{}/{}{}", k_saves_folder, slot, k_save_extension));
		const fs::path folder = relative.parent_path();
		const fs::path leaf = relative.filename();
		platform::beneath::pinned_root pinned{ root };
		const auto write_one = [&](const fs::path& name, std::span<const std::byte> data) {
			platform::beneath::write_request request;
			request.folder = folder;
			request.leaf = name;
			request.tmp_leaf = fs_paths::path_from_utf8(temp_leaf_of(name));
			request.data = data;
			request.durable = true;
			request.replace = true;
			request.hook = &m_write_hook;
			request.tmp_path = pinned.path() / folder / request.tmp_leaf;
			return platform::beneath::write_beneath(pinned, request);
		};
		if (std::string error = platform::beneath::make_folders_beneath(pinned, folder); !error.empty()) {
			egLOG_WARN("save", "'{}' not saved: {}", slot, error);
			return failure(save_status::io_error, std::move(error));
		}
		ensure_swept(pinned, root, folder);

		stage(save_stage::before_read);
		std::vector<std::byte> current;
		platform::beneath::read_request request;
		request.root = root;
		request.folder = folder;
		request.leaf = leaf;
		request.max_bytes = k_max_bytes;
		const platform::beneath::read_result found = platform::beneath::read_beneath(request, current);
		bool keep_as_backup = false;
		switch (found.status) {
		case platform::beneath::read_status::ok:
			if (options.keep_untouched) {
				bool untouched = false;
				try {
					untouched = options.keep_untouched(current);
				} catch (...) {
					untouched = false;
				}
				if (untouched) {
					egLOG_WARN("save", "'{}' not saved: the file at the slot must stay as it is (a save of a newer build?)", slot);
					return failure(save_status::refused, "the file at the slot must stay as it is (a save of a newer build?)");
				}
			}
			keep_as_backup = !current.empty();
			if (keep_as_backup && options.is_valid) {
				try {
					keep_as_backup = options.is_valid(current);
				} catch (...) {
					keep_as_backup = false;
				}
			}
			if (!keep_as_backup) {
				egLOG_WARN("save", "'{}': the file now at the slot is not a valid save, it is not kept as the backup", slot);
			}
			break;
		case platform::beneath::read_status::missing:
			break;
		case platform::beneath::read_status::not_regular:
			return failure(save_status::refused, found.error.empty() ? std::string{ "what is at the slot is not a regular file" } : found.error);
		case platform::beneath::read_status::too_large:
			// Not read whole, but a save of a newer build is told by its first bytes all the same.
			if (options.keep_untouched_by_header) {
				bool untouched = false;
				try {
					untouched = options.keep_untouched_by_header(read_first_bytes(root, folder, leaf, k_save_header_prefix_bytes));
				} catch (...) {
					untouched = false;
				}
				if (untouched) {
					egLOG_WARN("save", "'{}' not saved: the file at the slot must stay as it is (a save of a newer build?)", slot);
					return failure(save_status::refused, "the file at the slot must stay as it is (a save of a newer build?)");
				}
			}
			[[fallthrough]];
		case platform::beneath::read_status::failed:
			// A file nobody can read is no save to keep, and it must not make the slot unwritable for good.
			egLOG_WARN("save", "'{}': the file now at the slot cannot be read ({}), it is not kept as the backup and is replaced", slot,
				found.status == platform::beneath::read_status::too_large ? std::string{ "too large" } : found.error);
			break;
		}

		stage(save_stage::before_replace);
		if (std::string error = write_one(leaf, bytes); !error.empty()) {
			egLOG_WARN("save", "'{}' not saved: {}", slot, error);
			return failure(save_status::io_error, std::move(error));
		}
		stage(save_stage::after_replace);

		save_result result;
		result.bytes = bytes.size();
		if (keep_as_backup) {
			fs::path backup_leaf = leaf;
			backup_leaf += ".bak";
			if (std::string error = write_one(backup_leaf, current); !error.empty()) {
				egLOG_WARN("save", "'{}' saved, its backup could not be made: {}", slot, error);
				result.backup_error = std::move(error);
			} else {
				result.backup_made = true;
			}
		}
		return result;
	} catch (const std::exception& problem) {
		egLOG_WARN("save", "'{}' not saved: {}", slot, problem.what());
		return failure(save_status::io_error, std::format("interrupted: {}", problem.what()));
	} catch (...) {
		return failure(save_status::io_error, "interrupted");
	}
}
