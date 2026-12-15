export module waywallen.vui_ui:library.management;
import :backend.plugin_translation;
import :library.filter_settings;
import :library.management_state;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using rstd::rc::Rc;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using ChooseLibraryFolder = cx::Action<cx::EffectLease(String, cx::Action<void(String)>)>;

export struct LibraryManagementInputs {
    vui::state::Value<LibraryManagementSnapshot::Ptr> snapshot;
    vui::state::Value<BrowserFilterSnapshot::Ptr> browser;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<u64(LibraryManagementIntent)> submit;
    cx::Action<void(i64)> toggle_hidden;
    cx::Action<void(String)> open_folder;
    cx::Action<void(String)> notify;
    Rc<const ChooseLibraryFolder> choose_folder;
};

export [[vui::compose]]
auto library_management_dialog(vui::Size window, const LibraryManagementInputs &inputs, mat::ClickAction close) -> cx::Element;
} // namespace waywallen::vui_ui
