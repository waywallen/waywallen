export module waywallen.vui_ui:images.thumbnail_video;
import :backend.video_probe;
import :images.thumbnail_request;
import licache;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::alloc::SharedAllocator;
using rstd::bytes::Bytes;
using rstd::path::Path;
using rstd::path::PathBuf;

namespace waywallen::vui_ui {
namespace {
auto temporary_video_preview(ref<Path> input, vui::Index edge, const vui::AsyncImageCancellation &cancel) -> Option<Bytes> {
    auto directory = rstd::fs::TempDir::make("waywallen-preview"_str);
    if (!directory)
        return None();
    auto output = PathBuf::from(directory->path()).join("preview.jpg"_str);
    if (!run_video_probe(input, output.as_path(), edge, cancel) || cancel.cancelled())
        return None();
    auto file = rstd::fs::File::options().read(true).nofollow(true).nonblock(true).open(output.as_path());
    if (!file)
        return None();
    auto info = file->metadata();
    if (!info || !info->is_file() || info->len() > u64(thumbnail_byte_limit.to_primitive()))
        return None();
    Vec<u8, SharedAllocator> bytes(vui::image_allocator(vui::ImageMemoryKind::Encoded));
    if (!rstd::io::read_to_end_limited(*file, bytes, thumbnail_byte_limit))
        return None();
    return Some(Bytes::from_vec(rstd::move(bytes)));
}
} // namespace

export auto video_preview(ref<Path> input, const Option<licache::PreparedFile> &prepared,
                          const vui::ImageDecodeSpec &spec, SharedAllocator working, const vui::AsyncImageCancellation &cancel)
    -> Result<vui::DecodedImage, vui::ImageReadError> {
    using Stage = vui::ImageReadStage;
    const auto edge = spec.max_width;
    if (!edge || edge > thumbnail_extent)
        return Err(vui::ImageReadError { Stage::InvalidInput });
    Option<Bytes> bytes;
    if (!prepared)
        bytes = temporary_video_preview(input, edge, cancel);
    else if (run_video_probe(input, prepared->path(), edge, cancel) && !cancel.cancelled())
        bytes = prepared->read_all().ok();
    if (!bytes || cancel.cancelled())
        return Err(vui::ImageReadError { cancel.cancelled() ? Stage::Cancelled : Stage::Decode });
    auto bounded = spec;
    bounded.options.max_source_pixels = vui::Serial(edge) * edge;
    bounded.options.max_encoded_bytes = thumbnail_byte_limit.to_primitive();
    auto frame = vui::ImageReader::decode_frame(bytes.take().unwrap(), bounded, rstd::move(working));
    if (frame && (frame->intrinsic_width > edge || frame->intrinsic_height > edge))
        return Err(vui::ImageReadError { Stage::Limit });
    return frame;
}
} // namespace waywallen::vui_ui
