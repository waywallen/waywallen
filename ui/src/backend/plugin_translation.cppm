export module waywallen.vui_ui:backend.plugin_translation;
import :backend.transport;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using rstd::collections::HashMap;
using rstd::sync::Arc;

namespace waywallen::vui_ui {
export struct PluginMessage {
    String plugin_id;
    String msgid;
    Vec<String> arguments;
};

export struct PluginText {
    String literal;
    Option<PluginMessage> message;

    auto is_empty() const -> bool {
        return message ? message->msgid.is_empty() : literal.is_empty();
    }
};

export auto read_plugin_text(const Option<Box<control::M_PluginMessage>> &message, ref<str> plain)
    -> PluginText;

export class PluginTranslations {
    using Messages = HashMap<String, String>;
    using Locales = HashMap<String, Messages>;
    using Translations = HashMap<String, Locales>;

    Translations translations_ = Translations::make();

  public:
    using Ptr = Arc<PluginTranslations>;

    static auto from_response(const control::M_PluginTranslationListResponse &response) -> Ptr;

    auto translate(const PluginText &text, ref<str> locale) const -> String;
};
} // namespace waywallen::vui_ui
