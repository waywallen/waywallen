export module waywallen.vui_ui:library.detail_labels;
import :backend.plugin_translation;
import :discover.value_labels;
import rstd;
import vui;

using namespace rstd::prelude;

export namespace waywallen::vui_ui {
struct WallpaperLabelInputs {
    vui::state::Value<SourceValueLabels::Ptr> source;
    vui::state::Value<PluginTranslations::Ptr> translations;
};

struct WallpaperLabels {
    SourceValueLabels::Ptr source;
    PluginTranslations::Ptr translations;
    String locale;

    auto value(ref<str> raw) const -> String { return source->display(raw, *translations, locale.as_str()); }
};

} // namespace waywallen::vui_ui
