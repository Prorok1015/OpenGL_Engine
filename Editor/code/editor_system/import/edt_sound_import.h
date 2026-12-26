#pragma once
#include "edt_asset_import.h"
#include <snk/audio/aud_category.h>
#include <boost/json/object.hpp>
#include <string_view>

// The import of a sound file into the project (#1976, EPIC-75 section 11) over edt_asset_import.h: importer "sound", a
// `<name>.sound.desc` beside the file. The file is proved to play by the code that will play it.
namespace edt
{
	class sound_importer final : public asset_importer
	{
	public:
		sound_importer(job_service& jobs, asset_import_options options);

		// asset_import_request::fields of a sound: what differs from the defaults of a sound_desc.
		static boost::json::object fields_of(aud::category category, bool loop);
		// By its name in a sound_desc; sfx for any other text.
		static aud::category category_of(std::string_view name);

		static constexpr std::string_view k_extensions[] = { ".wav", ".ogg" };
	};
}
