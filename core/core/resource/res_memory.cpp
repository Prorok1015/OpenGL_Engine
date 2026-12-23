#include <snk/resource/res_memory.h>
#include <snk/common/eng_memory_report.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <snk/resource/resources/res_resource_picture.h>
#include <snk/resource/resources/res_resource_text.h>

#include <algorithm>
#include <map>
#include <unordered_set>

namespace
{
	std::optional<res::resource_size> size_of_builtin(const res::resource_entry& resource)
	{
		if (const auto* picture = dynamic_cast<const res::picture_resource*>(&resource)) {
			const std::uint64_t pixels = picture->data()
				? static_cast<std::uint64_t>(picture->size().x) * static_cast<std::uint64_t>(picture->size().y) : 0;
			return res::resource_size{ .what = "pictures", .bytes = pixels * static_cast<std::uint64_t>(picture->channels()) };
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

void res::report_memory(resource_system& resources, const resource_sizes& sizes, ds::memory_rows& rows)
{
	// Sorted by name: the cache has no order, and rows that change places cannot be read.
	std::map<std::string_view, total> known;
	std::uint64_t others = 0;
	std::unordered_set<const resource_entry*> counted;
	std::vector<std::shared_ptr<const resource_entry>> parts;
	const auto count = [&](const resource_entry& resource) {
		if (!counted.insert(&resource).second) {
			return;
		}
		if (auto size = sizes.of(resource)) {
			total& row = known[size->what];
			row.bytes += size->bytes;
			++row.count;
			if (size->part) {
				parts.push_back(std::move(size->part));
			}
		} else {
			++others;
		}
	};
	for (const auto& entry : resources.cached_blocks()) {
		if (const auto block = entry.lock(); block && block->is_ready() && block->data) {
			count(*block->data);
		}
	}
	while (!parts.empty()) {
		const auto part = std::move(parts.back());
		parts.pop_back();
		count(*part);
	}
	for (const auto& [what, row] : known) {
		rows.cpu(what, row.bytes, row.count);
	}
	if (others > 0) {
		rows.cpu("other resources", std::nullopt, others);
	}
}
