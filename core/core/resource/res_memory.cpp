#include <snk/resource/res_memory.h>
#include <snk/common/eng_memory_report.h>
#include <snk/image/img_ktx2.h>
#include <snk/resource/resources/res_compressed_picture.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <snk/resource/resources/res_resource_picture.h>
#include <snk/resource/resources/res_resource_text.h>

#include <algorithm>
#include <map>
#include <unordered_set>
#include <utility>

namespace
{
	std::optional<res::resource_size> size_of_builtin(const res::resource_entry& resource)
	{
		if (const auto* compressed = dynamic_cast<const res::compressed_picture*>(&resource)) {
			std::uint64_t bytes = 0;
			for (const auto& level : compressed->image()->levels) bytes += level.size();
			return res::resource_size{ .what = "pictures", .bytes = bytes };
		}
		if (const auto* picture = dynamic_cast<const res::picture_resource*>(&resource)) {
			const auto side = [](int value) { return static_cast<std::uint64_t>(std::max(value, 0)); };
			const std::uint64_t bytes = picture->data() ? side(picture->size().x) * side(picture->size().y) * side(picture->channels()) : 0;
			return res::resource_size{ .what = "pictures", .bytes = bytes };
		}
		if (const auto* binary = dynamic_cast<const res::binary_resource*>(&resource)) {
			return res::resource_size{ .what = "binary files", .bytes = binary->bytes().size() };
		}
		if (const auto* text = dynamic_cast<const res::text_resource*>(&resource)) {
			return res::resource_size{ .what = "text files", .bytes = text->str().size() };
		}
		return std::nullopt;
	}

	struct total
	{
		std::uint64_t bytes = 0;
		std::uint64_t count = 0;
	};
}

res::resource_sizes::resource_sizes()
	: m_known{ &size_of_builtin }
{
}

void res::resource_sizes::add(size_fn size)
{
	if (std::ranges::find(m_known, size) == m_known.end()) {
		m_known.push_back(size);
	}
}

std::optional<res::resource_size> res::resource_sizes::of(const resource_entry& resource) const
{
	for (const size_fn known : m_known) {
		if (auto size = known(resource)) {
			return size;
		}
	}
	return std::nullopt;
}

void res::report_memory(const resource_system::live_blocks& blocks, const resource_sizes& sizes, ds::memory_rows& rows)
{
	// Sorted by name: the cache has no order, and rows that change places cannot be read.
	std::map<std::string_view, total> known;
	std::uint64_t others = 0;
	total displaced;
	std::unordered_set<const resource_entry*> counted;
	// Everything counted stays alive until the end: a resource made at the address of one that went would be taken for it. The
	// parts are added while it is walked.
	std::vector<std::shared_ptr<const resource_entry>> held;
	const auto hold = [&held](const std::vector<resource_system::cache_entry>& entries) {
		for (const auto& entry : entries) {
			if (const auto block = entry.lock(); block && block->is_ready() && block->data) {
				held.push_back(block->data);
			}
		}
	};
	std::size_t next = 0;
	const auto count_held = [&](const auto& add) {
		for (; next < held.size(); ++next) {
			if (!counted.insert(held[next].get()).second) {
				continue;
			}
			auto size = sizes.of(*held[next]);
			add(size);
			if (size && size->part) {
				held.push_back(std::move(size->part));
			}
		}
	};
	hold(blocks.cached);
	count_held([&](const std::optional<resource_size>& size) {
		if (!size) {
			++others;
			return;
		}
		total& row = known[size->what];
		row.bytes += size->bytes;
		++row.count;
	});
	hold(blocks.displaced);
	count_held([&](const std::optional<resource_size>& size) {
		displaced.bytes += size ? size->bytes : 0;
		++displaced.count;
	});
	for (const auto& [what, row] : known) {
		rows.cpu(what, row.bytes, row.count);
	}
	if (others > 0) {
		rows.cpu("other resources", std::nullopt, others);
	}
	if (displaced.count > 0) {
		rows.cpu("replaced resources still held", displaced.bytes, displaced.count);
	}
}

void res::report_memory(resource_system& resources, const resource_sizes& sizes, ds::memory_rows& rows)
{
	report_memory(resources.blocks(), sizes, rows);
}
