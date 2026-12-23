export module waywallen.vui_ui:status.page;
import :backend.connection;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :status.feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct StatusPageInputs {
    vui::state::Value<StatusSnapshot::Ptr> state;
    vui::state::Value<DaemonView> daemon;
    vui::state::Value<RendererPluginsSnapshot::Ptr> registry;
    vui::state::Value<PluginTranslations::Ptr> translations;
    mat::ClickAction refresh, log_refresh, open_logs, open_plugins, open_settings, open_about, quit_daemon;
    bool can_quit {};
    cx::Action<void(StatusGlobalAction, bool)> toggle;
    cx::Action<void(StatusKillTarget)> confirm_kill;
    cx::Action<void(ref<str>)> kill;
    mat::ClickAction copied;
    cx::Action<void(ref<str>)> open_component_settings;
    bool can_open_component_settings {}, show_window_actions {};
};

export [[vui::compose]] auto status_page(Size size, bool compact, const StatusPageInputs &inputs) -> cx::Element;

export [[vui::compose]] auto status_log_dialog(Size viewport, const StatusPageInputs &inputs,
                                               cx::Action<void()> close) -> cx::Element;

export [[vui::compose]] auto status_kill_dialog(const StatusKillTarget &target, const StatusPageInputs &inputs,
                                                cx::Action<void()> close) -> cx::Element;
} // namespace waywallen::vui_ui
