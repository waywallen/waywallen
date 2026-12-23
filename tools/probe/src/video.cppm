module;
#include <sys/resource.h>

export module waywallen.probe:video;
import lijpeg;
import rstd;
import wavsen.decode;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::fs::File;
using rstd::path::Path;

namespace waywallen::probe
{
export inline constexpr u32 max_thumbnail_edge { 512 };

export int thumbnail(u32 max_edge, ref<Path> input, ref<Path> output) {
    // One-shot probes are launched outside the daemon's memory-limited worker pool.
    constexpr rlim_t budget = 2ULL * 1024 * 1024 * 1024;
    struct rlimit    limit {};
    if (::getrlimit(RLIMIT_AS, &limit) != 0) return 1;
    if (limit.rlim_cur > budget) {
        limit.rlim_cur = budget;
        if (::setrlimit(RLIMIT_AS, &limit) != 0) return 1;
    }

    auto source = File::options().read(true).nonblock(true).open(input);
    if (! source) return 1;
    auto meta = source->metadata();
    if (! meta || ! meta->is_file()) return 1;

    // Pin an existing cache reservation before the potentially slow decode.
    auto options = File::options();
    options.write(true).nofollow(true).nonblock(true).mode(u32(0600));
    auto       target = options.open(output);
    const bool create = target.is_err();
    if (create && target.as_ref().unwrap_err().kind().code != rstd::io::ErrorKind::NotFound)
        return 1;

    // Keep the checked regular file stable when FFmpeg opens its input.
    auto path  = rstd::format("/proc/self/fd/{}", source->as_raw_fd());
    auto frame = wavsen::decode::extract_thumbnail(path.as_str(), { .max_edge = max_edge });
    if (! frame || frame->width > max_edge || frame->height > max_edge) return 1;

    if (create) target = options.create_new(true).open(output);
    if (! target) return 1;
    auto info = target->metadata();
    if (! info || ! info->is_file() || info->len() != u64() || info->nlink() != u64(1)) return 1;
    slice<u8> rgba;
    [[unsafe]] {
        rgba = slice<u8>::from_raw_parts(reinterpret_cast<const byte*>(frame->data.data()),
                                         frame->data.len());
    }
    const licolor::PixelView pixels { frame->width,
                                      frame->height,
                                      licolor::PixelFormat::Rgba8,
                                      usize(frame->stride.to_primitive()),
                                      rgba };
    auto                     sink = dyn<rstd::io::Write>::from_ref(*target);
    if (lijpeg::encode(pixels,
                       sink,
                       { .quality          = 85,
                         .max_output_bytes = usize(1024 * 1024),
                         .alpha            = lijpeg::AlphaMode::Ignore }))
        return 0;
    if (create) {
        auto path_info = rstd::fs::symlink_metadata(output);
        if (path_info && path_info->dev() == info->dev() && path_info->ino() == info->ino())
            (void)rstd::fs::remove_file(output);
    } else {
        (void)target->set_len(u64());
    }
    return 1;
}
} // namespace waywallen::probe
