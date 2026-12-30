#include <snk/resource/resources/res_compressed_picture.h>
#include <snk/image/img_ktx2.h>
#include <utility>

res::compressed_picture::compressed_picture(const tag& tag, std::shared_ptr<const img::block_image> image)
	: picture_resource(tag, { static_cast<int>(image->width), static_cast<int>(image->height) }, 0, nullptr)
	, m_image(std::move(image))
{
}

res::compressed_picture::~compressed_picture() = default;
