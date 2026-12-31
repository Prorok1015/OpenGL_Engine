#include <snk/game/gs_saves.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_save_service.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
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

	constexpr std::string_view k_dropped_text = "the ticket was dropped when Play started or stopped";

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
		ds::task_handle<res::load_result> load_handle;
		// The answer of a finished load, held until its bytes are taken.
		std::optional<res::load_result> loaded;
	};

	// What drop_all ended and nobody has polled since (#2262): the poll answers once instead of never.
	struct dropped_ticket {
		kind what = kind::write;
		std::optional<save_outcome> written;
	};
	static constexpr std::size_t k_max_dropped = 4 * k_max_tickets;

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

	static save_outcome outcome_of(const ds::task_handle<res::save_result>& handle)
	{
		save_outcome result;
		if (handle.status() == ds::task_status::ready) {
			const res::save_result& made = handle.get();
			result.status = to_state(made.status);
			result.backup_made = made.backup_made ? 1 : 0;
			result.backup_failed = made.backup_error.empty() ? 0 : 1;
			result.bytes = made.bytes;
			copy_text(result.error, made.error.empty() ? std::string_view{ made.backup_error } : std::string_view{ made.error });
		} else {
			result.status = save_state::io_error;
			copy_text(result.error, "the write did not finish");
		}
		return result;
	}

	// A write that had finished keeps its result; the rest get k_dropped_text. The oldest go first over k_max_dropped.
	void drop_all()
	{
		for (const auto& [id, what] : tickets) {
			dropped_ticket gone;
			gone.what = what.what;
			if (what.what == kind::write && what.write_handle.done()) gone.written = outcome_of(what.write_handle);
			dropped.emplace(id, std::move(gone));
		}
		tickets.clear();
		while (dropped.size() > k_max_dropped) dropped.erase(dropped.begin());
	}

	std::optional<dropped_ticket> take_dropped(save_ticket ticket, kind what)
	{
		const auto found = dropped.find(ticket.id);
		if (found == dropped.end() || found->second.what != what) return std::nullopt;
		std::optional<dropped_ticket> gone{ std::move(found->second) };
		dropped.erase(found);
		if (!gone->written) {
			egLOG_WARN("save", "a {} asked for before Play started or stopped was dropped then: its result is not known",
				what == kind::load ? "load" : "save or discard");
		}
		return gone;
	}

	res::save_service& service;
	std::unordered_map<std::uint64_t, entry> tickets;
	// By id, so in the order they were given.
	std::map<std::uint64_t, dropped_ticket> dropped;
	std::uint64_t next = 1;
	bool warned_full = false;
};

gs::saves::saves(res::save_service& service) : m_impl(std::make_unique<impl>(service)) {}

gs::saves::~saves() = default;

gs::save_ticket gs::saves::save(const char* slot, const void* bytes, std::size_t size, std::uint32_t format_version)
{
	if (slot == nullptr || (bytes == nullptr && size > 0) || !m_impl->has_room()) return {};
	impl::entry made;
	made.what = impl::kind::write;
	made.write_handle = m_impl->service.write_enveloped(slot, std::span<const std::byte>(static_cast<const std::byte*>(bytes), size), format_version);
	return m_impl->add(std::move(made));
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
	impl::entry made;
	made.what = impl::kind::write;
	made.write_handle = m_impl->service.discard(slot);
	return m_impl->add(std::move(made));
}

bool gs::saves::poll_save(save_ticket ticket, save_outcome& out)
{
	if (const auto gone = m_impl->take_dropped(ticket, impl::kind::write)) {
		save_outcome result;
		result.status = save_state::io_error;
		copy_text(result.error, k_dropped_text);
		out = gone->written.value_or(result);
		return true;
	}
	const auto found = m_impl->tickets.find(ticket.id);
	if (found == m_impl->tickets.end() || found->second.what != impl::kind::write) return false;
	if (!found->second.write_handle.done()) return false;
	out = impl::outcome_of(found->second.write_handle);
	m_impl->tickets.erase(found);
	return true;
}

bool gs::saves::poll_load(save_ticket ticket, load_outcome& out)
{
	if (m_impl->take_dropped(ticket, impl::kind::load)) {
		load_outcome result;
		result.status = load_state::io_error;
		copy_text(result.error, k_dropped_text);
		out = result;
		return true;
	}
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
	m_impl->dropped.erase(ticket.id);
}

void gs::saves::drop_all()
{
	m_impl->drop_all();
}

std::size_t gs::saves::live() const
{
	return m_impl->tickets.size();
}
