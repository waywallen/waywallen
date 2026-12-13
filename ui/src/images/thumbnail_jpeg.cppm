module;
#include <stddef.h>
#include <stdio.h>
#include <setjmp.h>
#include <jpeglib.h>

export module waywallen.vui_ui:images.thumbnail_jpeg;
import :images.thumbnail_request;
import rstd;
import vui;

using namespace rstd::prelude;
using rstd::bytes::Bytes;
using rstd::bytes::BytesMut;

namespace waywallen::vui_ui {
namespace {
struct JpegEncoder {
    jpeg_compress_struct info {};
    jpeg_error_mgr errors {};
    jpeg_destination_mgr output {};
    jmp_buf failed;

    ~JpegEncoder() { jpeg_destroy_compress(&info); }

    // Keep all C++ owners outside the libjpeg error jump.
    auto encode(const unsigned char *rgba, unsigned width, unsigned height, unsigned char *buffer,
                size_t capacity) -> size_t {
        if (setjmp(failed))
            return 0;
        info.client_data = this;
        info.err = jpeg_std_error(&errors);
        errors.error_exit = [](j_common_ptr state) {
            longjmp(static_cast<JpegEncoder *>(state->client_data)->failed, 1);
        };
        jpeg_create_compress(&info);
        output.init_destination = [](j_compress_ptr) {};
        output.term_destination = [](j_compress_ptr) {};
        output.empty_output_buffer = [](j_compress_ptr state) -> boolean {
            longjmp(static_cast<JpegEncoder *>(state->client_data)->failed, 1);
        };
        output.next_output_byte = buffer;
        output.free_in_buffer = capacity;
        info.dest = &output;
        info.image_width = width;
        info.image_height = height;
        info.input_components = 3;
        info.in_color_space = JCS_RGB;
        jpeg_set_defaults(&info);
        jpeg_set_quality(&info, 85, TRUE);
        jpeg_start_compress(&info, TRUE);
        unsigned char rgb[thumbnail_extent * 3];
        while (info.next_scanline < height) {
            for (unsigned x = 0; x < width; ++x, rgba += 4) {
                if (rgba[3] != 255)
                    return 0;
                rgb[x * 3] = rgba[0];
                rgb[x * 3 + 1] = rgba[1];
                rgb[x * 3 + 2] = rgba[2];
            }
            JSAMPROW row = rgb;
            if (jpeg_write_scanlines(&info, &row, 1) != 1)
                return 0;
        }
        jpeg_finish_compress(&info);
        return capacity - output.free_in_buffer;
    }
};
} // namespace

export auto encode_thumbnail_jpeg(const vui::ImageData &image) -> Option<Bytes> {
    if (image.width() > thumbnail_extent || image.height() > thumbnail_extent ||
        image.pixels().len() != usize(image.width() * image.height() * 4))
        return None();
    auto bytes = BytesMut::try_with_capacity_in(thumbnail_byte_limit, vui::image_allocator(vui::ImageMemoryKind::Encoded));
    if (!bytes)
        return None();
    JpegEncoder encoder;
    const auto length = encoder.encode(image.pixels().as_raw_ptr(), image.width(), image.height(), reinterpret_cast<unsigned char *>(bytes->data()), thumbnail_byte_limit.to_primitive());
    if (!length)
        return None();
    [[unsafe]] { bytes->advance_mut_unchecked(usize(length)); }
    return Some(bytes->freeze());
}
} // namespace waywallen::vui_ui
