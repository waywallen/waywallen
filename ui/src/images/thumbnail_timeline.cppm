export module waywallen.vui_ui:images.thumbnail_timeline;
import :images.thumbnail_decode;
import :images.thumbnail_request;
import rstd;
import vui;
import wavsen.decode;
import waywallen.image.definition;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::alloc::SharedAllocator;
using rstd::bytes::BytesMut;
using rstd::path::Path;
using rstd::sync::Arc;
using vui::AsyncImageCancellation;
using vui::AsyncImageInput;
using vui::DecodedImage;
using vui::ImageDecodeSpec;
using vui::ImageReadError;
using vui::ImageReadStage;

namespace waywallen::vui_ui {
namespace {
auto video_preview(const LocalThumbnailFile &file, const ImageDecodeSpec &spec, const AsyncImageCancellation &cancel)
    -> Result<DecodedImage, ImageReadError> {
    if (cancel.cancelled())
        return Err(ImageReadError { ImageReadStage::Cancelled });
    if (!file.check)
        return Err(ImageReadError { ImageReadStage::Io });
    // Give wavsen the regular file we validated, even if its original path has since changed.
    const auto path = rstd::format("/proc/self/fd/{}", (*file.check)->as_raw_fd());
    auto frame = wavsen::decode::extract_thumbnail(path.as_str(), { .max_edge = u32(spec.max_width) });
    if (cancel.cancelled())
        return Err(ImageReadError { ImageReadStage::Cancelled });
    if (!frame)
        return Err(ImageReadError { ImageReadStage::Decode });
    const auto width = frame->width.to_primitive(), height = frame->height.to_primitive();
    auto pixels = rstd::bytes::Bytes::from_vec(rstd::move(frame->data));
    auto image = vui::ImageData::rgba8_srgb_owned(width, height, rstd::move(pixels), spec.options.density);
    if (!image)
        return Err(ImageReadError { ImageReadStage::Pixels, {}, Some(image.unwrap_err()) });
    return Ok(DecodedImage { rstd::move(image).unwrap(), width, height });
}

auto definition_version(ref<str> path) -> Option<LocalThumbnailVersion> {
    auto metadata = rstd::fs::metadata(ref<Path>(path));
    return metadata ? version_of(*metadata) : None<LocalThumbnailVersion>();
}

struct DefinitionStamp {
    String path;
    Option<LocalThumbnailVersion> version;

    static void observe(void *context, ref<str> name) {
        static_cast<Vec<DefinitionStamp> *>(context)->push({ String::make(name), definition_version(name) });
    }
};

auto compose_preview(DecodedImage light, const vui::ImageData &dark, const AsyncImageCancellation &cancel)
    -> Result<DecodedImage, ImageReadError> {
    const auto width = light.image.width(), height = light.image.height();
    const auto size = light.image.pixels().len();
    auto buffer = BytesMut::try_with_capacity_in(size, vui::image_allocator(vui::ImageMemoryKind::Pixels));
    if (!buffer)
        return Err(ImageReadError { ImageReadStage::Limit });
    const auto *left = light.image.pixels().as_raw_ptr();
    const auto *right = dark.pixels().as_raw_ptr();
    auto *out = reinterpret_cast<unsigned char *>(buffer->data());
    const auto scale = rstd::cmp::min(double(dark.width()) / width, double(dark.height()) / height);
    const auto dx = (dark.width() - width * scale) / 2;
    const auto dy = (dark.height() - height * scale) / 2;
    for (unsigned y = 0; y < height; ++y) {
        if (cancel.cancelled())
            return Err(ImageReadError { ImageReadStage::Cancelled });
        const auto row = static_cast<unsigned>(dy + (y + 0.5) * scale);
        const double boundary = width * (0.575 - 0.15 * (y + 0.5) / height);
        for (unsigned x = 0; x < width; ++x) {
            const auto column = static_cast<unsigned>(dx + (x + 0.5) * scale);
            const auto *pixel = right + 4 * (row * dark.width() + column);
            const double coverage = x + 0.5 - boundary;
            const unsigned weight = coverage <= 0 ? 0 : coverage >= 1 ? 256
                                                                      : static_cast<unsigned>(coverage * 256);
            for (unsigned channel = 0; channel < 4; ++channel)
                *out++ = static_cast<unsigned char>((*left++ * (256 - weight) + pixel[channel] * weight + 128) / 256);
        }
    }
    [[unsafe]] { buffer->advance_mut_unchecked(size); }
    auto image = vui::ImageData::rgba8_srgb_owned(width, height, buffer->freeze(), light.image.density());
    if (!image)
        return Err(ImageReadError { ImageReadStage::Pixels, {}, Some(image.unwrap_err()) });
    light.image = rstd::move(image).unwrap();
    return Ok(rstd::move(light));
}
} // namespace

export struct LocalThumbnailSource {
    LocalThumbnailFile first;
    Option<LocalThumbnailFile> second;
    Vec<DefinitionStamp> definitions;
    String identity;
    ThumbnailResource resource;

    bool reusable() const { return !identity.is_empty(); }

    auto validate() const -> Result<empty, ImageReadError> {
        if (!first.current() || (second && !second->current()))
            return Err(ImageReadError { ImageReadStage::Cancelled });
        for (const auto &stamp : definitions)
            if (definition_version(stamp.path) != stamp.version)
                return Err(ImageReadError { ImageReadStage::Cancelled });
        return Ok(empty {});
    }

    auto decode(const AsyncImageInput &input, ImageDecodeSpec spec, SharedAllocator working,
                const AsyncImageCancellation &cancel) const -> Result<DecodedImage, ImageReadError> {
        if (resource == ThumbnailResource::Video)
            return video_preview(first, spec, cancel);
        spec.allow_gif_first_frame = true;
        auto light = input.decode(spec, working.clone());
        if (!second || cancel.cancelled())
            return light;
        auto dark = second->input.decode(spec, rstd::move(working));
        if (!light)
            return dark;
        if (!dark)
            return light;
        return compose_preview(rstd::move(light).unwrap(), dark->image, cancel);
    }
};

export auto open_local_thumbnail(ref<str> name, ThumbnailResource resource, const ThumbnailCancellation &cancel)
    -> Option<Arc<LocalThumbnailSource>> {
    auto path = local_thumbnail_path(name);
    if (!path || cancel.cancelled())
        return None();
    Option<LocalThumbnailFile> first, second;
    Vec<DefinitionStamp> definitions;
    String identity;
    if (resource == ThumbnailResource::Timeline) {
        String reason;
        auto definition = ww_image::ImageDefinition::open(path->as_path().to_string_lossy(), reason, nullptr, { &definitions, DefinitionStamp::observe });
        if (!definition || cancel.cancelled())
            return None();
        identity.push_str("|timeline-v1"_str);
        for (const auto &stamp : definitions) {
            identity.push_str(rstd::format("|{}:{}", stamp.path.len(), stamp.path));
            if (stamp.version)
                stamp.version->append_to(identity);
        }
        for (const auto &candidate : definition->preview()) {
            auto file = open_thumbnail_file(ref<Path>(candidate.as_str()), cancel).ok();
            if (!file)
                continue;
            identity.push_str(rstd::format("|image:{}:{}", candidate.len(), candidate));
            if (first)
                second = rstd::move(file);
            else
                first = rstd::move(file);
        }
    } else {
        if (resource == ThumbnailResource::Video)
            identity.push_str("|video-v1"_str);
        first = open_thumbnail_file(path->as_path(), cancel, resource == ThumbnailResource::Video).ok();
    }
    if (!first || cancel.cancelled())
        return None();
    if (first->version && (!second || second->version)) {
        first->version->append_to(identity);
        if (second)
            second->version->append_to(identity);
    } else {
        identity.clear();
    }
    return Some(Arc<LocalThumbnailSource>::make_in(vui::image_allocator(vui::ImageMemoryKind::Control),
                                                   LocalThumbnailSource { first.take().unwrap(), rstd::move(second), rstd::move(definitions), rstd::move(identity), resource }));
}
} // namespace waywallen::vui_ui
