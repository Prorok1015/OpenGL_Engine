#pragma once
#include <snk/common/snk_api.h>
#include <snk/resource/resources/res_resource_picture.h>
#include <memory>

// <snk/image/img_ktx2.h>
namespace img { struct block_image; }

namespace res
{
	// A picture of a packed game the cook compressed for the GPU (#2103): size() is the picture's, data() is null and channels()
	// is 0, there are no pixels to read. A type of its own, so that picture_resource keeps its layout for game modules.
	class SNK_API compressed_picture final : public picture_resource
	{
	public:
		compressed_picture(const tag& tag, std::shared_ptr<const img::block_image> image);
		~compressed_picture() override;

		// Never null, and never changes.
		const std::shared_ptr<const img::block_image>& image() const { return m_image; }

	private:
		std::shared_ptr<const img::block_image> m_image;
	};
}
