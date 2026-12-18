export module waywallen.vui_ui:window.brand;
import rstd;
import vui;
import vui.compose;
import vui.render;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace cx = vui::compose;

namespace waywallen::vui_ui {
namespace {
struct LogoPainter {
    using Node = LogoPainter;

    vui::svg::Picture picture;

    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }

    auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
        auto &paint = context.paint();
        const auto size = paint.size();
        return vui::svg::draw(paint.canvas(), picture, { 0, 0, size.width, size.height });
    }
};
auto brand_picture() -> const Option<vui::svg::Picture> & {
    static constexpr unsigned char source[] = {
#embed "../../assets/waywallen-ui.svg"
    };
    static const auto picture = []() -> Option<vui::svg::Picture> {
        auto document = vecsvg::read_icon(
            slice<u8>::from_raw_parts(reinterpret_cast<const byte *>(source), usize(sizeof source)));
        if (!document || document->draws().is_empty())
            return None();
        return vui::svg::prepare(*document).ok();
    }();
    return picture;
}
} // namespace

export auto brand_icon(vui::gpu::Renderer &renderer, vui::Index extent) -> Option<vui::Bitmap> {
    const auto &picture = brand_picture();
    if (!picture)
        return None();
    return vui::svg::rasterize(renderer, *picture, { extent, extent }).ok();
}

export auto brand_logo(vui::Scalar extent) -> cx::Element {
    const auto &picture = brand_picture();
    if (!picture)
        return {};
    return cx::native(vui::LayoutKind::Leaf,
                      { .style = { .hit_test_visible = false },
                        .modifier = cx::Modifier {}.size(extent, extent).then(LogoPainter { *picture }) },
                      {});
}
} // namespace waywallen::vui_ui
