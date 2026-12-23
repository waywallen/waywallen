export module waywallen.vui_ui:images.thumbnail_types;
import rstd;
import vui;

using namespace rstd::prelude;
using rstd::time::Duration;

export namespace waywallen::vui_ui {
enum class PreviewQuality { Economy,
                            Balanced,
                            Full };

using ThumbnailHttpHeader = vui::ImageHttpHeader;
using ThumbnailResourceVersion = vui::ImageHttpVersion;

struct DecodedThumbnail {
    vui::ImageData image;
    u32 intrinsic_width;
    u32 intrinsic_height;
    bool animated {};
    Duration duration;
};
} // namespace waywallen::vui_ui
