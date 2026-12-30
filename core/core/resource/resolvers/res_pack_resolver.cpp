#include <snk/resource/res_pack.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resolvers/res_resolver_interface.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <exception>
#include <format>
#include <optional>
#include <utility>
// Last: it brings windows.h.
#include <snk/common/core_thread_utils.hpp>

namespace
{
	using async_raw_data = core::res::res_resolver_interface::async_raw_data;

	constexpr std::size_t k_reader_threads = 2;

	// The pack and the threads that read it, shared by the resolvers of its protocols. Its destructor waits for the reads
	// still queued, so every block given out settles.
	class pack_reader
	{
	public:
		pack_reader(std::shared_ptr<const res::pack_file> pack, res::file_work work) : m_pack(std::move(pack))
		{
			if (work == res::file_work::own_threads) m_threads.emplace(k_reader_threads);
		}
		~pack_reader()
		{
			if (m_threads) m_threads->join();
		}
		pack_reader(const pack_reader&) = delete;
		pack_reader& operator=(const pack_reader&) = delete;

		const res::pack_file& pack() const { return *m_pack; }

		void read(const res::pack_entry& entry, async_raw_data block)
		{
			if (!m_threads) {
				read_now(*m_pack, entry, *block);
				return;
			}
			// noexcept: as in ds::task_system, for the stack in crash.log (#1867).
			boost::asio::post(*m_threads, [pack = m_pack, &entry, block = std::move(block)]() noexcept {
				thread_local const bool named = [] {
					core::thread::set_current_name("snk-pack");
					return true;
				}();
				static_cast<void>(named);
				read_now(*pack, entry, *block);
			});
		}

	private:
		static void read_now(const res::pack_file& pack, const res::pack_entry& entry, async_raw_data::element_type& block)
		{
			std::vector<std::byte> bytes;
			if (const std::string error = pack.read(entry, bytes); !error.empty()) {
				block.set_error(std::format("'{}' cannot be read from the pack: {}", entry.paths.front(), error));
				return;
			}
			block.set_ready(std::move(bytes));
		}

		std::shared_ptr<const res::pack_file> m_pack;
		// Empty with file_work::calling_thread.
		std::optional<boost::asio::thread_pool> m_threads;
	};

	class pack_resolver final : public core::res::res_resolver_interface
	{
	public:
		pack_resolver(std::string_view protocol, std::shared_ptr<pack_reader> reader)
			: res_resolver_interface(protocol), m_reader(std::move(reader)) {}

		async_raw_data resolve(const res::tag& tag) const override
		{
			auto block = std::make_shared<core::res::res_control_block<std::vector<std::byte>>>();
			if (const res::pack_entry* entry = m_reader->pack().find(tag)) {
				m_reader->read(*entry, block);
			} else {
				block->set_error(m_reader->pack().missing_reason(tag));
			}
			return block;
		}

		bool exists(const res::tag& tag) const override
		{
			return m_reader->pack().find(tag) != nullptr;
		}

	private:
		std::shared_ptr<pack_reader> m_reader;
	};

	class pack_index final : public res::asset_index
	{
	public:
		explicit pack_index(std::shared_ptr<const res::pack_file> pack) : m_pack(std::move(pack)) {}

		std::optional<res::asset_id> id_of(const res::tag& tag) const override
		{
			const res::pack_entry* entry = m_pack->find(tag);
			return entry ? entry->id : std::nullopt;
		}

		std::optional<res::tag> path_of(const res::asset_id& id) const override
		{
			const res::pack_entry* entry = m_pack->find(id);
			return entry ? std::optional{ res::tag{ entry->paths.front() } } : std::nullopt;
		}

	private:
		std::shared_ptr<const res::pack_file> m_pack;
	};
}

void res::mount_pack(resource_system& system, std::shared_ptr<const pack_file> pack, file_work work)
{
	ASSERT_MSG(pack, "mount_pack: no pack");
	const auto reader = std::make_shared<pack_reader>(pack, work);
	system.registrate_resolver<pack_resolver>(tag::default_protocol(), reader);
	system.registrate_resolver<pack_resolver>(tag::engine, reader);
	system.set_asset_index(std::make_shared<pack_index>(pack));
	// The cook checked these hashes, and a resolver without files has no stamps to remember a check by: every load would hash.
	system.set_verify_desc_binary_hash(false);
	egLOG_INFO("resource", "res:// and engine:// are served from a pack of {} files", pack->manifest().entries.size());
}
