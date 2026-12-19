module;
#include <stddef.h>
#include <stdio.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <sys/resource.h>

export module waywallen.probe:video;
import rstd;
import wavsen.decode;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::fs::File;
using rstd::path::Path;

namespace waywallen::probe
{
export inline constexpr u32 max_thumbnail_edge { 512 };

struct JpegOutput {
    File&                file;
    jpeg_compress_struct info {};
    jpeg_error_mgr       errors {};
    jpeg_destination_mgr dest {};
    jmp_buf              failed;
    JOCTET               buffer[16384];
    size_t               total {};

    ~JpegOutput() { jpeg_destroy_compress(&info); }

    void reset() {
        dest.next_output_byte = buffer;
        dest.free_in_buffer   = sizeof buffer;
    }

    void flush() {
        constexpr size_t maximum = 1024 * 1024;
        const auto       count   = sizeof buffer - dest.free_in_buffer;
        if (count > maximum - total) longjmp(failed, 1);
        slice<u8> chunk;
        [[unsafe]] {
            chunk = slice<u8>::from_raw_parts(reinterpret_cast<const byte*>(buffer), usize(count));
        }
        if (! file.write_all(chunk)) longjmp(failed, 1);
        total += count;
        reset();
    }

    // The file and compressor must outlive libjpeg's error jump.
    bool encode(const wavsen::decode::RgbaImage& frame) {
        if (setjmp(failed)) return false;
        info.client_data  = this;
        info.err          = jpeg_std_error(&errors);
        errors.error_exit = [](j_common_ptr state) {
            longjmp(static_cast<JpegOutput*>(state->client_data)->failed, 1);
        };
        jpeg_create_compress(&info);
        dest.init_destination = [](j_compress_ptr state) {
            static_cast<JpegOutput*>(state->client_data)->reset();
        };
        dest.empty_output_buffer = [](j_compress_ptr state) -> boolean {
            static_cast<JpegOutput*>(state->client_data)->flush();
            return TRUE;
        };
        dest.term_destination = [](j_compress_ptr state) {
            static_cast<JpegOutput*>(state->client_data)->flush();
        };
        info.dest             = &dest;
        info.image_width      = frame.width.to_primitive();
        info.image_height     = frame.height.to_primitive();
        info.input_components = 3;
        info.in_color_space   = JCS_RGB;
        jpeg_set_defaults(&info);
        jpeg_set_quality(&info, 85, TRUE);
        jpeg_start_compress(&info, TRUE);
        JSAMPLE rgb[max_thumbnail_edge.to_primitive() * 3];
        while (info.next_scanline < info.image_height) {
            const auto* rgba = frame.data.data() + info.next_scanline * frame.stride.to_primitive();
            for (unsigned x = 0; x < info.image_width; ++x) {
                rgb[x * 3]     = rgba[x * 4];
                rgb[x * 3 + 1] = rgba[x * 4 + 1];
                rgb[x * 3 + 2] = rgba[x * 4 + 2];
            }
            JSAMPROW row = rgb;
            if (jpeg_write_scanlines(&info, &row, 1) != 1) return false;
        }
        jpeg_finish_compress(&info);
        return true;
    }
};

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
    JpegOutput jpeg { *target };
    if (jpeg.encode(*frame)) return 0;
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
