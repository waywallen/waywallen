export module waywallen.vui_ui:library.artwork;
import :images.thumbnails;
import :library.model;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace cx = vui::compose;

export namespace waywallen::vui_ui
{
auto wallpaper_thumbnail(const WallpaperRecord& wallpaper, vui::Scalar pixel_extent) -> ThumbnailRequest {
    const auto fallback =
        wallpaper.wp_type.as_str() == "image"_str ? wallpaper.resource.as_str() : ref<str>();
    return ThumbnailRequest::from_sources(wallpaper.preview.as_str(), fallback, pixel_extent);
}

[[vui::compose]]
auto wallpaper_artwork(ThumbnailStore* images, LibrarySnapshot::Row wallpaper, vui::Size size,
                       vui::Scalar scale, vui::ImageFit fit) -> cx::Element {
    const auto fallback =
        wallpaper->wp_type.as_str() == "image"_str ? wallpaper->resource.as_str() : ref<str>();
    return thumbnail(images,
                     wallpaper->preview.as_str(),
                     fallback,
                     rstd::cmp::max(size.width, size.height) * scale,
                     {},
                     fit,
                     Some(size));
}
} // namespace waywallen::vui_ui
