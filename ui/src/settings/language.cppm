export module waywallen.vui_ui:settings.language;
import :l10n.window;
import rstd;
import vui.compose;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace cx = vui::compose;

export namespace waywallen::vui_ui {
struct UiLanguageChoice {
    ref<str> id;
    ref<str> native_name;
};

auto ui_languages() -> slice<UiLanguageChoice> {
    static constexpr UiLanguageChoice languages[] {
        { "en"_str, "English"_str },
        { "de"_str, "Deutsch (Deutschland)"_str },
        { "es"_str, "español de España (España)"_str },
        { "fr"_str, "français (France)"_str },
        { "it"_str, "italiano (Italia)"_str },
        { "pl"_str, "polski (Polska)"_str },
        { "pt-BR"_str, "português (Brasil)"_str },
        { "ru"_str, "русский (Россия)"_str },
        { "uk"_str, "українська (Україна)"_str },
        { "zh-Hans"_str, "简体中文 (中国)"_str },
    };
    return slice<UiLanguageChoice>::from_array(languages);
}

auto ui_locale(ref<str> preference, slice<String> preferred) -> cx::LocaleContext {
    const auto supported = l10n::window::supported_locales();
    for (auto locale : supported) {
        if (locale == preference)
            return { String::make(locale), String::make(locale) };
    }
    const auto resolved = vui::l10n::resolve_locale(supported, preferred);
    const auto locale = supported[resolved.index];
    return { String::make(locale),
             String::make(locale),
             resolved.right_to_left ? cx::LayoutDirection::RightToLeft
                                    : cx::LayoutDirection::LeftToRight };
}
} // namespace waywallen::vui_ui
