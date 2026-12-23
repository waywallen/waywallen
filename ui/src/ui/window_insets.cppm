export module waywallen.vui_ui:ui.window_insets;
import rstd;
import vui;
import vui.material3;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export auto window_insets_local() -> const cx::CompositionLocal<vui::Insets> & {
    static const auto local = cx::CompositionLocal<vui::Insets> { vui::Insets {} };
    return local;
}

export [[vui::compose]]
auto window_page_dialog(mat::PageDialogArgs args) -> cx::Element {
    if (args.options.presentation == mat::PageDialogPresentation::FillContent)
        args.options.window_insets = args.options.window_insets + cx::read(window_insets_local());
    return mat::page_dialog(rstd::move(args));
}
} // namespace waywallen::vui_ui
