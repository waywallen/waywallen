export module waywallen.vui_ui:displays.page;
import :displays.canvas_commands;
import :presentation.display_commands;
import :presentation.target_layout;
import :presentation.targets;
import rstd;
import vui;
import vui.compose;

using namespace rstd::prelude;
using rstd::sync::Arc;
using vui::Size;

namespace cx = vui::compose;

namespace waywallen::vui_ui {
export struct DisplaysPageInputs {
    vui::state::Value<TargetSnapshot::Ptr> targets;
    vui::state::Value<Arc<DisplayCommandView>> commands;
    bool refresh_available {};
    bool rename_supported {};
    cx::Action<void()> refresh;
    cx::Action<void(u64, String, bool)> rename;
    cx::Action<void(u64, bool)> pause;
    cx::Action<void(ref<str>)> open_link;
    vui::state::Value<CanvasCommandView::Ptr> canvas_commands;
    cx::Action<u64(CanvasIntent)> canvas_submit;
    cx::Action<void(u64, TargetLayoutEdit)> edit_display_layout;
    cx::Action<void(String, TargetLayoutEdit)> edit_canvas_layout;
    vui::state::Value<Arc<TargetLayoutCommandView>> layout_commands;
};

export [[vui::compose]]
auto displays_page(Size size, bool compact_window, const DisplaysPageInputs &inputs) -> cx::Element;
} // namespace waywallen::vui_ui
