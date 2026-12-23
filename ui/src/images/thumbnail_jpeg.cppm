export module waywallen.vui_ui:images.thumbnail_jpeg;
import :images.thumbnail_request;
import lijpeg;
import rstd;
import vui;

using namespace rstd::prelude;
using rstd::alloc::SharedAllocator;
using rstd::bytes::Bytes;

namespace waywallen::vui_ui {
export auto encode_thumbnail_jpeg(const vui::ImageData &image) -> Option<Bytes> {
    if (image.width() > thumbnail_extent || image.height() > thumbnail_extent)
        return None();
    const auto rgba = image.rgba8_bytes();
    if (!rgba)
        return None();
    const licolor::PixelView pixels { u32(image.width()), u32(image.height()), licolor::PixelFormat::Rgba8, usize(image.width()) * usize(4), rgba->as_slice() };
    auto output = rstd::io::Cursor(Vec<u8, SharedAllocator>(vui::image_allocator(vui::ImageMemoryKind::Encoded)));
    auto sink = dyn<rstd::io::Write>::from_ref(output);
    if (!lijpeg::encode(pixels, sink, { .quality = 85, .max_output_bytes = thumbnail_byte_limit }))
        return None();
    return Some(Bytes::from_vec(output.into_inner()));
}
} // namespace waywallen::vui_ui
