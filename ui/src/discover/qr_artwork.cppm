export module waywallen.vui_ui:discover.qr_artwork;
import licrypto;
import rstd;
import vui.svg;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
export auto read_qr_artwork(ref<str> uri) -> Option<vui::svg::Picture> {
    const auto base64 = uri->strip_prefix("data:image/svg+xml;base64,"_str);
    if (!base64 || base64->is_empty() || base64->len() > usize(1024 * 1024))
        return None();
    const auto bytes = licrypto::base64_decode(*base64);
    if (!bytes)
        return None();
    const auto document = vecsvg::read(bytes->as_slice());
    if (!document || document->draws().is_empty())
        return None();
    return vui::svg::prepare(*document).ok();
}
}
