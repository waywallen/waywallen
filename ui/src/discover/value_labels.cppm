export module waywallen.vui_ui:discover.value_labels;
import :backend.plugin_translation;
import rstd;

using namespace rstd::prelude;
using rstd::collections::HashMap;
using rstd::sync::Arc;

export namespace waywallen::vui_ui {
class SourceValueLabels {
    HashMap<String, PluginText> entries_ = HashMap<String, PluginText>::make();

  public:
    using Ptr = Arc<SourceValueLabels>;

    void observe(ref<str> value, PluginText label) {
        if (value.is_empty() || label.is_empty())
            return;
        if (!entries_.contains_key(value))
            (void)entries_.insert(String::make(value), rstd::move(label));
    }

    auto display(ref<str> value, const PluginTranslations &translations, ref<str> locale) const -> String {
        if (auto label = entries_.get(value)) {
            auto text = translations.translate(**label, locale);
            if (!text.is_empty())
                return text;
        }
        return String::make(value);
    }
};
} // namespace waywallen::vui_ui
