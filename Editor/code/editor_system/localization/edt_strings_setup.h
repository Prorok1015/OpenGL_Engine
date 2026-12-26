#pragma once
#include <snk/model_codec/res_tag.h>

#include <functional>
#include <string>
#include <string_view>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace edt
{
	class document_creator;
	struct desc_file_layout;

	struct strings_setup_ports
	{
		res::resource_system& resources;
		const desc::desc_system& descs;
		std::function<desc_file_layout()> layout;
		std::function<const document_creator*()> creator;
		// The file is open with unsaved changes in a document.
		std::function<bool(const res::tag&)> edited_elsewhere = {};
	};

	struct strings_setup_result
	{
		std::string error;
		// A table of the language is there already and was not named by the manifest: ask to connect it.
		res::tag existing_table = {};

		bool ok() const { return error.empty() && !existing_table.is_valid(); }
	};

	// "en", "pt-BR", "zh-Hans": the usual letter case. Empty when `code` is no language code a manifest may name.
	std::string normalized_language_code(std::string_view code);
	// The table file a language added from the window gets.
	res::tag strings_table_tag(std::string_view code);
	bool has_localization(const res::resource_system& resources);

	// The manifest of a project that has none, with the base language and its table. All or nothing.
	strings_setup_result create_localization(const strings_setup_ports& ports, std::string_view code, const std::string& name,
		bool connect_existing);
	// A table and its entry in the manifest. All or nothing; nothing that was there before is written over or removed.
	strings_setup_result add_language(const strings_setup_ports& ports, std::string_view code, const std::string& name,
		bool connect_existing);
}
