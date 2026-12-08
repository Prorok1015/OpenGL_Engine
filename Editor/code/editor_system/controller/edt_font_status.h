#pragma once
#include <string>
#include <string_view>

namespace ds
{
	class app_data_storage;
}

namespace edt
{
	enum class font_status_kind : unsigned char
	{
		// The font is loaded (the SDK's default one when the tag is empty).
		ready,
		// A font of the chain loads.
		loading,
		// The engine has no text services here (a build without font support): nothing can be laid out, however long one waits.
		unavailable,
		// No font of the chain loaded: a missing or damaged file (Problems, source fonts.files, says which).
		missing,
	};

	struct font_status
	{
		font_status_kind kind = font_status_kind::loading;
		std::string text;
	};

	// What the Inspector says under the `font` field of a text component (EPIC-68 section 4.10, #1658): whether the text can be laid out with
	// that font now. From scn::measure_text of a one-letter text, so it asks what the layout asks (the chain, the default font for an
	// empty tag) and loads nothing the layout would not. Main thread.
	font_status font_status_of(const ds::app_data_storage& services, std::string_view font_tag);
}
