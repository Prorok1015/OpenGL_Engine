#include "edt_asset_search.h"
#include "edt_asset_database.h"
#include <string>
#include <string_view>

edt::registration edt::add_asset_search_source(search_index& index, const asset_database& database,
	std::function<bool(const res::tag&)> reveal)
{
	search_source_desc source;
	source.name = "Assets";
	source.revision = [&database] { return database.revision(); };
	source.collect = [&database, reveal = std::move(reveal)](const search_emit& emit) {
		for (const auto& [key, record] : database.records()) {
			const std::string_view whole = record.path.view();
			const std::size_t slash = whole.find_last_of('/');
			search_result result;
			result.id = std::string{ whole };
			result.title = std::string{ slash == std::string_view::npos ? whole : whole.substr(slash + 1) };
			result.path = { "Assets", std::string{ slash == std::string_view::npos ? std::string_view{} : whole.substr(0, slash) } };
			result.kind = search_kind::asset;
			result.keywords = { record.type, std::string{ whole } };
			if (reveal) result.reveal = [reveal, tag = record.path] { return reveal(tag); };
			emit(std::move(result));
		}
	};
	return index.add_source(std::move(source));
}
