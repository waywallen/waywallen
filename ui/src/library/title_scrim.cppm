export module waywallen.vui_ui:library.title_scrim;
import rstd;
import vui;
import vui.compose;

using namespace rstd::prelude;
using vui::Scalar;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
export struct [[pmacro::derive("rstd::PartialEq")]] WallpaperTitleScrim {
    struct Node {
        float opacity;
        Scalar height {};
        Option<vui::Gradient> gradient;

        auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
            auto &paint = context.paint();
            const auto size = paint.size();
            if (size.width > 0 && size.height > 0) {
                if (!gradient || height != size.height) {
                    const vui::GradientStop stops[] { { 0, { 0, 0, 0, 0 } }, { 1, { 0, 0, 0, opacity } } };
                    auto next = vui::Gradient::linear({ 0, 0 }, { 0, size.height }, slice<vui::GradientStop>::from_array(stops), vui::GradientSpread::Pad, vui::GradientInterpolation::Srgb);
                    if (!next)
                        return Err(rstd::move(next).unwrap_err());
                    gradient = Some(rstd::move(next).unwrap());
                    height = size.height;
                }
                paint.canvas().fill(vui::Shape::rectangle({ 0, 0, size.width, size.height }),
                                    vui::GradientPaint(vui::Gradient(*gradient)));
            }
            return context.draw_content();
        }
    };

    float opacity { .6f };

    auto create() const -> cx::ComposeResult<Node> { return Ok(Node { opacity }); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = Node { opacity };
        return Ok(empty {});
    }
};
} // namespace waywallen::vui_ui
