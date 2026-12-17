module;
#include <fcntl.h>

export module waywallen.vui_ui:images.thumbnail_decode;
import :images.thumbnail_types;
import lihttpto;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::fs::File;
using rstd::fs::Metadata;
using rstd::path::PathBuf;
using rstd::sync::Arc;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;
using rstd::time::SystemTime;

namespace waywallen::vui_ui {
export class ThumbnailCancellation {
    Arc<Atomic<bool>> state_;
    explicit ThumbnailCancellation(Arc<Atomic<bool>> state) : state_(rstd::move(state)) {}

  public:
    static auto make() -> Option<ThumbnailCancellation> {
        return Arc<Atomic<bool>>::try_make_in(vui::image_allocator(vui::ImageMemoryKind::Control), false).ok().map([](Arc<Atomic<bool>> state) {
            return ThumbnailCancellation(rstd::move(state));
        });
    }
    auto clone() const -> ThumbnailCancellation { return ThumbnailCancellation(state_.clone()); }
    void cancel() const { state_->store(true, Ordering::Release); }
    bool cancelled() const { return state_->load(Ordering::Acquire); }
};

export struct LocalThumbnailVersion {
    u64 device, inode, size;
    SystemTime modified;

    void append_to(String &identity) const {
        const auto time = modified.as_unix_time();
        identity.push_str(rstd::format("|{}:{}:{}:{}.{}", device, inode, size, time.seconds, time.nanoseconds));
    }
    auto operator==(const LocalThumbnailVersion &) const -> bool = default;
};

using Stage = vui::ImageReadStage;

auto error(vui::ImageReadStage stage) -> vui::ImageReadError { return { stage, {}, {} }; }

export auto version_of(const Metadata &metadata) -> Option<LocalThumbnailVersion> {
    auto modified = metadata.modified();
    if (!modified || metadata.ino() == u64())
        return None();
    return Some(
        LocalThumbnailVersion { metadata.dev(), metadata.ino(), metadata.len(), *modified });
}

export class ThumbnailPlayback {
    vui::ImageAnimation animation_;
    vui::ImageFrameRate rate_;

    auto select(vui::DecodedAnimationFrame value, u32 gif_fps) -> Option<DecodedThumbnail> {
        if (value.format == vui::ImageAnimationFormat::Gif) {
            auto hold = rate_.select(value.duration, gif_fps);
            if (!hold)
                return None();
            value.duration = *hold;
        }
        return Some(DecodedThumbnail { rstd::move(value.frame.image), u32(value.frame.intrinsic_width), u32(value.frame.intrinsic_height), true, value.duration });
    }

  public:
    ThumbnailCancellation cancel;

    ThumbnailPlayback(vui::ImageAnimation animation, const ThumbnailCancellation &cancellation)
        : animation_(rstd::move(animation)), cancel(cancellation.clone()) {}

    auto advance_cached(u32 gif_fps) -> Option<DecodedThumbnail> {
        while (!cancel.cancelled()) {
            auto frame = animation_.next_cached();
            if (!frame)
                break;
            if (auto shown = select(frame.take().unwrap(), gif_fps))
                return shown;
        }
        return None();
    }

    auto advance(u32 gif_fps) -> Result<Option<DecodedThumbnail>, vui::ImageReadError> {
        while (!cancel.cancelled()) {
            auto frame = animation_.next();
            if (cancel.cancelled())
                break;
            if (!frame)
                return Err(rstd::move(frame).unwrap_err());
            if (!*frame)
                return Ok(None<DecodedThumbnail>());
            if (auto shown = select(frame->take().unwrap(), gif_fps))
                return Ok(rstd::move(shown));
        }
        return Err(error(Stage::Cancelled));
    }
};

export struct OpenedThumbnail {
    DecodedThumbnail first;
    Option<ThumbnailPlayback> playback;
};

export struct LocalThumbnailFile {
    vui::AsyncImageInput input;
    Option<Arc<File>> check;
    Option<LocalThumbnailVersion> version;

    bool current() const {
        if (!check)
            return true;
        auto metadata = (*check)->metadata();
        return metadata && version_of(*metadata) == version;
    }
};

export auto local_thumbnail_path(ref<str> name) -> Option<PathBuf> {
    auto path = PathBuf::from(name);
    if (path.as_path().is_absolute())
        return Some(rstd::move(path));
    auto url = lihttpto::Url::parse(name);
    if (!url)
        return None();
    return url->to_file_path().ok();
}

// Open nonblocking in case the path resolves to a FIFO; only regular files are inputs.
export auto open_thumbnail_file(ref<rstd::path::Path> path, const ThumbnailCancellation &cancellation, bool keep_descriptor = false)
    -> Result<LocalThumbnailFile, vui::ImageReadError> {
    if (cancellation.cancelled())
        return Err(error(Stage::Cancelled));
    auto file = File::options().read(true).custom_flags(i32(O_NONBLOCK)).open(path);
    if (!file)
        return Err(error(Stage::Io));
    auto metadata = file->metadata();
    if (metadata.is_err())
        return Err(error(Stage::Io));
    if (!metadata->is_file())
        return Err(error(Stage::InvalidInput));
    if (cancellation.cancelled())
        return Err(error(Stage::Cancelled));
    auto version = version_of(*metadata);
    auto check = (version || keep_descriptor) ? file->try_clone().ok().map([](File descriptor) {
        return Arc<File>::make_in(vui::image_allocator(vui::ImageMemoryKind::Control), rstd::move(descriptor));
    })
                                              : None<Arc<File>>();
    if (!check)
        version = None();
    auto owner = rstd::io::SharedReadAt::try_make_in(vui::image_allocator(vui::ImageMemoryKind::Control),
                                                     rstd::move(file).unwrap());
    if (!owner)
        return Err(error(Stage::Limit));
    auto range = rstd::io::ReadRange::make(rstd::move(owner).unwrap(), u64(), metadata->len());
    if (!range)
        return Err(error(Stage::InvalidInput));
    return Ok(LocalThumbnailFile { vui::AsyncImageInput(rstd::move(range).unwrap()), rstd::move(check), version });
}

export auto open_thumbnail_animation(const vui::AsyncImageInput &input, const vui::ImageDecodeSpec &spec,
                                     rstd::alloc::SharedAllocator working, const ThumbnailCancellation &cancel,
                                     vui::ImageAnimationCache cache, u32 gif_fps)
    -> Result<OpenedThumbnail, vui::ImageReadError> {
    if (cancel.cancelled())
        return Err(error(Stage::Cancelled));
    auto gif = input.open_animation(spec, rstd::move(working), vui::ImageAnimationLoop::Repeat, rstd::move(cache));
    if (!gif)
        return Err(rstd::move(gif).unwrap_err());
    ThumbnailPlayback playback(rstd::move(gif).unwrap(), cancel);
    auto first = playback.advance(gif_fps);
    if (!first)
        return Err(rstd::move(first).unwrap_err());
    auto frame = rstd::move(first).unwrap();
    if (!frame)
        return Err(error(Stage::Decode));
    return Ok(OpenedThumbnail { frame.take().unwrap(), Some(rstd::move(playback)) });
}
} // namespace waywallen::vui_ui
