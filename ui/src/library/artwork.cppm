export module waywallen.vui_ui:library.artwork;
import :images.thumbnails;
import :library.model;
import rstd;
import vui;

using namespace rstd::prelude;

namespace cx = vui::compose;

export namespace waywallen::vui_ui
{
[[vui::compose]]
auto wallpaper_artwork(ThumbnailStore* images, LibrarySnapshot::Row wallpaper, vui::Size size,
                       vui::Scalar scale, vui::ImageFit fit) -> cx::Element {
    const auto request = wallpaper->preview_request.resized(rstd::cmp::max(size.width, size.height) * scale);
    return thumbnail(images, request, {}, fit, Some(size));
}
} // namespace waywallen::vui_ui
