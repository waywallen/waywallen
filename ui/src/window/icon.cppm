export module waywallen.vui_ui:window.icon;

import rstd;
import vui;
import vui.host;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
namespace {
// Rasterized from waywallen-ui.svg so the icon does not depend on a desktop
// entry or an installed icon theme.
constexpr unsigned char icon_png[] = {
#embed "../../assets/waywallen-ui-256.png"
};

auto decode_icon(vui::Index extent) -> Option<Vec<rstd::uint32_t>> {
    auto source = slice<u8>::from_raw_parts(reinterpret_cast<const byte *>(icon_png), usize(sizeof icon_png));
    auto spec = vui::ImageDecodeSpec { .max_width = extent, .max_height = extent };
    auto decoded = vui::ImageReader::decode_frame(rstd::bytes::Bytes::copy_from_slice(source), spec);
    if (!decoded)
        return None();
    const auto &image = decoded->image;
    if (image.width() != extent || image.height() != extent)
        return None();

    const auto rgba = image.pixels();
    const auto count = usize(extent) * usize(extent);
    auto pixels = Vec<rstd::uint32_t>::with_capacity(count);
    for (usize index; index < count; ++index) {
        const auto offset = index * usize(4);
        const auto red = rstd::uint32_t(rgba[offset]);
        const auto green = rstd::uint32_t(rgba[offset + usize(1)]);
        const auto blue = rstd::uint32_t(rgba[offset + usize(2)]);
        const auto alpha = rstd::uint32_t(rgba[offset + usize(3)]);
        auto premultiply = [alpha](rstd::uint32_t channel) {
            return (channel * alpha + 127) / 255;
        };
        pixels.push((alpha << 24) | (premultiply(red) << 16) | (premultiply(green) << 8) | premultiply(blue));
    }
    return Some(rstd::move(pixels));
}

struct IconStorage {
    Vec<Vec<rstd::uint32_t>> pixels;
    Vec<vui::host::WindowIconBitmap> bitmaps;

    IconStorage() {
        constexpr vui::Index sizes[] = { 16, 24, 32, 48, 64, 128, 256 };
        for (auto extent : sizes) {
            auto decoded = decode_icon(extent);
            if (!decoded)
                continue;
            pixels.push(rstd::move(decoded).unwrap());
            auto &buffer = pixels[pixels.len() - usize(1)];
            auto bitmap = [&](vui::Index size, vui::Index scale) {
                return vui::host::WindowIconBitmap {
                    .size = size,
                    .scale = scale,
                    .pixels = slice<rstd::uint32_t>::from_raw_parts(buffer.data(), buffer.len()),
                };
            };
            bitmaps.push(bitmap(extent, 1));
            if (extent >= 32)
                bitmaps.push(bitmap(extent / 2, 2));
        }
    }
};
} // namespace

export auto window_icon() -> vui::host::WindowIcon {
    static IconStorage storage;
    return {
        .name = "org.waywallen.waywallen",
        .bitmaps = slice<vui::host::WindowIconBitmap>::from_raw_parts(storage.bitmaps.data(), storage.bitmaps.len()),
    };
}
} // namespace waywallen::vui_ui
