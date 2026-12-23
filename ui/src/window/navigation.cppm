export module waywallen.vui_ui:window.navigation;
import :settings.preferences;
import :settings.updates;
import :window.now_playing;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export enum class RootPage { Wallpapers,
                             Discover,
                             Displays,
                             Status };

export struct RootNavigationInputs {
    vui::state::Value<RootPage> selection;
    cx::Action<void(RootPage)> select;
    vui::state::Value<AppearancePreferences> preferences;
    vui::state::Value<AppUpdateSnapshot::Ptr> updates;
    mat::ClickAction open_plugins, open_settings, open_about;
    vui::state::Value<bool> can_back;
    mat::ClickAction back;
    NowPlayingInputs now_playing;
};

export [[vui::compose]] auto root_page_title(RootPage page) -> String;

export [[vui::compose]]
auto root_navigation(Size window, RootNavigationInputs inputs, cx::OptionalContent title_bar,
                     cx::ContentFor<RootPage, Size> content, cx::ContentFor<Scalar> overlays) -> cx::Element;
} // namespace waywallen::vui_ui
