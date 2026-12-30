#include <snk/game/gs_saves.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_folder_keeper.h>
#include <snk/resource/res_save_service.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace {
	// The values the module sees are those of the engine's own: a change of one is a change of the other.
	static_assert(static_cast<int>(gs::save_state::ok) == static_cast<int>(res::save_status::ok));
	static_assert(static_cast<int>(gs::save_state::refused) == static_cast<int>(res::save_status::refused));
	static_assert(static_cast<int>(gs::save_state::io_error) == static_cast<int>(res::save_status::io_error));
	static_assert(static_cast<int>(gs::save_state::too_large) == static_cast<int>(res::save_status::too_large));
	static_assert(static_cast<int>(gs::save_state::superseded) == static_cast<int>(res::save_status::superseded));
	static_assert(static_cast<int>(gs::save_state::busy) == static_cast<int>(res::save_status::busy));
	static_assert(static_cast<int>(gs::load_state::ok) == static_cast<int>(res::load_status::ok));
	static_assert(static_cast<int>(gs::load_state::ok_from_backup) == static_cast<int>(res::load_status::ok_from_backup));
	static_assert(static_cast<int>(gs::load_state::missing) == static_cast<int>(res::load_status::missing));
	static_assert(static_cast<int>(gs::load_state::corrupt) == static_cast<int>(res::load_status::corrupt));
	static_assert(static_cast<int>(gs::load_state::unsupported_version) == static_cast<int>(res::load_status::unsupported_version));
	static_assert(static_cast<int>(gs::load_state::io_error) == static_cast<int>(res::load_status::io_error));
	static_assert(static_cast<int>(gs::load_state::refused) == static_cast<int>(res::load_status::refused));

	static_assert(std::is_trivially_copyable_v<gs::save_ticket> && std::is_standard_layout_v<gs::save_ticket>);
	static_assert(std::is_trivially_copyable_v<gs::save_outcome> && std::is_standard_layout_v<gs::save_outcome>);
	static_assert(std::is_trivially_copyable_v<gs::load_outcome> && std::is_standard_layout_v<gs::load_outcome>);
	static_assert(sizeof(gs::save_ticket) == 8 && sizeof(gs::save_outcome) == 8 + 8 + gs::k_save_text_bytes);
	static_assert(sizeof(gs::load_outcome) == 8 + 8 + 8 + gs::k_save_text_bytes - 8);

	void copy_text(char (&destination)[gs::k_save_text_bytes], std::string_view text)
	{
		std::memset(destination, 0, sizeof(destination));
		std::size_t length = std::min(text.size(), sizeof(destination) - 1);
		const auto is_continuation = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; };
		if (length < text.size()) {
			while (length > 0 && is_continuation(text[length])) --length;
		}
		std::memcpy(destination, text.data(), length);
	}

	gs::save_state to_state(res::save_status status)
	{
		return status <= res::save_status::busy ? static_cast<gs::save_state>(status) : gs::save_state::io_error;
	}

	gs::load_state to_state(res::load_status status)
	{
		return status <= res::load_status::refused ? static_cast<gs::load_state>(status) : gs::load_state::io_error;
	}

	res::load_result unfinished_load()
	{
		res::load_result result;
		result.status = res::load_status::io_error;
		result.error = "the read did not finish";
		return result;
	}
}

struct gs::saves::impl {
	enum class kind : std::uint8_t { write, load };
	struct entry {
		kind what = kind::write;
		ds::task_handle<res::save_result> write_handle;
		// Only with a res::folder_keeper: the copy that holds the written files, 0 when nothing was written; no value until
		// the write is done.
		std::shared_ptr<std::optional<std::uint64_t>> copy;
		ds::task_handle<res::load_result> load_handle;
		// The answer of a finished load, held until its bytes are taken.
		std::optional<res::load_result> loaded;
	};

	explicit impl(res::save_service& service_) : service(service_) {}

	bool has_room()
	{
		if (tickets.size() < k_max_tickets) {
			warned_full = false;
			return true;
		}
		if (!std::exchange(warned_full, true)) {
			egLOG_WARN("save", "{} tickets are alive: calls are refused and do nothing until some are polled, taken or dropped", k_max_tickets);
		}
		return false;
	}

	save_ticket add(entry&& made)
	{
		const std::uint64_t id = next++;
		tickets.emplace(id, std::move(made));
		return save_ticket{ id };
	}

	save_ticket start_write(ds::task_handle<res::save_result> handle)
	{
		entry made;
		made.what = kind::write;
		if (const auto& keeper = service.keeper()) {
			made.copy = std::make_shared<std::optional<std::uint64_t>>();
			// Not in poll_save: a game may drop the ticket, and its save is kept all the same.
			handle.then_main([keeper, copy = made.copy](const ds::task_result<res::save_result>& result) {
				*copy = result.ok() && result.value->status == res::save_status::ok ? keeper->request() : 0;
			});
		}
		made.write_handle = std::move(handle);
		return add(std::move(made));
	}

	save_ticket start_load(const char* slot, bool backup_only)
	{
		if (slot == nullptr || !has_room()) return {};
		entry made;
		made.what = kind::load;
		made.load_handle = backup_only ? service.read_backup(slot) : service.read(slot);
		return add(std::move(made));
	}

	// The answer of a load that has finished; nothing while it runs.
	const res::load_result* settled(entry& what)
	{
		if (!what.loaded) {
			if (!what.load_handle.done()) return nullptr;
			what.loaded = what.load_handle.status() == ds::task_status::ready ? what.load_handle.get() : unfinished_load();
		}
		return &*what.loaded;
	}

	res::save_service& service;
	std::unordered_map<std::uint64_t, entry> tickets;
	std::uint64_t next = 1;
	bool warned_full = false;
};

gs::saves::saves(res::save_service& service) : m_impl(std::make_unique<impl>(service)) {}

gs::saves::~saves() = default;

gs::save_ticket gs::saves::save(const char* slot, const void* bytes, std::size_t size, std::uint32_t format_version)
{
	if (slot == nullptr || (bytes == nullptr && size > 0) || !m_impl->has_room()) return {};
	return m_impl->start_write(
		m_impl->service.write_enveloped(slot, std::span<const std::byte>(static_cast<const std::byte*>(bytes), size), format_version));
}

gs::save_ticket gs::saves::load(const char* slot)
{
	return m_impl->start_load(slot, false);
}

gs::save_ticket gs::saves::load_backup(const char* slot)
{
	return m_impl->start_load(slot, true);
}

gs::save_ticket gs::saves::discard(const char* slot)
{
	if (slot == nullptr || !m_impl->has_room()) return {};
	return m_impl->start_write(m_impl->service.discard(slot));
}

bool gs::saves::poll_save(save_ticket ticket, save_outcome& out)
{
	const auto found = m_impl->tickets.find(ticket.id);
	if (found == m_impl->tickets.end() || found->second.what != impl::kind::write) return false;
	const auto& handle = found->second.write_handle;
	if (!handle.done()) return false;
	std::string not_kept;
	if (const auto& copy = found->second.copy) {
		if (!*copy) return false;
		if (**copy != 0) {
			const std::optional<std::string> answer = m_impl->service.keeper()->answer(**copy);
			if (!answer) return false;
			not_kept = *answer;
		}
	}
	save_outcome result;
	if (handle.status() == ds::task_status::ready) {
		const res::save_result& made = handle.get();
		result.status = to_state(made.status);
		result.backup_made = made.backup_made ? 1 : 0;
		result.backup_failed = made.backup_error.empty() ? 0 : 1;
		result.bytes = made.bytes;
		copy_text(result.error, made.error.empty() ? std::string_view{ made.backup_error } : std::string_view{ made.error });
		if (!not_kept.empty()) {
			result.status = save_state::io_error;
			copy_text(result.error, not_kept);
		}
	} else {
		result.status = save_state::io_error;
		copy_text(result.error, "the write did not finish");
	}
	out = result;
	m_impl->tickets.erase(found);
	return true;
}

bool gs::saves::poll_load(save_ticket ticket, load_outcome& out)
{
	const auto found = m_impl->tickets.find(ticket.id);
	if (found == m_impl->tickets.end() || found->second.what != impl::kind::load) return false;
	const res::load_result* made = m_impl->settled(found->second);
	if (made == nullptr) return false;
	load_outcome result;
	result.status = to_state(made->status);
	result.used_backup = made->used_backup ? 1 : 0;
	result.backup_readable = made->backup_readable ? 1 : 0;
	result.set_aside = made->set_aside;
	result.format_version = made->format_version;
	result.size = made->bytes.size();
	copy_text(result.error, made->error);
	out = result;
	// Without bytes there is nothing to take: the answer is all there is of the ticket.
	if (made->bytes.empty()) m_impl->tickets.erase(found);
	return true;
}

std::size_t gs::saves::take_loaded(save_ticket ticket, void* destination, std::size_t capacity)
{
	const auto found = m_impl->tickets.find(ticket.id);
	if (found == m_impl->tickets.end() || found->second.what != impl::kind::load || destination == nullptr) return 0;
	const res::load_result* made = m_impl->settled(found->second);
	if (made == nullptr || made->bytes.empty() || capacity < made->bytes.size()) return 0;
	const std::size_t size = made->bytes.size();
	std::memcpy(destination, made->bytes.data(), size);
	m_impl->tickets.erase(found);
	return size;
}

void gs::saves::drop(save_ticket ticket)
{
	m_impl->tickets.erase(ticket.id);
}

void gs::saves::drop_all()
{
	m_impl->tickets.clear();
}

std::size_t gs::saves::live() const
{
	return m_impl->tickets.size();
}
