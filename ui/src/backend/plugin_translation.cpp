module waywallen.vui_ui;
import :backend.plugin_translation;
import :backend.transport;
import rstd;
import waywallen.control;
import waywallen.i18n.po;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::HashSet;

namespace waywallen::vui_ui {
auto read_plugin_text(const Option<Box<control::M_PluginMessage>> &message, ref<str> plain)
    -> PluginText {
    if (!message)
        return { .literal = String::make(plain) };
    const auto &wire = **message;
    return { .message = Some(PluginMessage { wire.f_plugin_id.clone(), wire.f_msgid.clone(), wire.f_arguments.clone() }) };
}

namespace {
namespace po = waywallen::i18n::po;

auto translation_locale(ref<str> locale) -> Option<String> {
    auto canonical = po::canonicalize_locale(locale);
    if (canonical.is_err())
        return None();
    auto name = rstd::move(canonical).unwrap();
    // The UI and plugin packages use different spellings for Simplified Chinese.
    if (name.as_str() == "zh-Hans"_str || name.as_str() == "zh-Hans-CN"_str ||
        name.as_str() == "zh-CN"_str)
        return Some("zh"_Str);
    return Some(rstd::move(name));
}

auto shorter_locale(ref<str> locale) -> ref<str> {
    auto end = locale->len();
    while (end != usize()) {
        --end;
        if (locale->as_bytes()[end] == u8('-'))
            return locale->get(usize(), end).unwrap();
    }
    return ""_str;
}

auto substitute_arguments(ref<str> pattern, slice<String> arguments) -> String {
    if (arguments.is_empty())
        return String::make(pattern);
    constexpr usize one(1), ten(10);
    const auto bytes = pattern->as_bytes();
    auto rendered = String::make();
    usize begin, cursor;
    while (cursor + one < bytes.len()) {
        if (bytes[cursor] != u8('%') || !rstd::ascii::is_digit(bytes[cursor + one])) {
            ++cursor;
            continue;
        }
        auto end = cursor + one;
        usize index;
        bool valid = true;
        while (end < bytes.len() && rstd::ascii::is_digit(bytes[end])) {
            const auto digit = usize((bytes[end] - u8('0')).to_primitive());
            if (index > arguments.len() / ten ||
                (index == arguments.len() / ten && digit > arguments.len() % ten))
                valid = false;
            if (valid)
                index = index * ten + digit;
            ++end;
        }
        if (valid && index != usize()) {
            rendered.push_str(pattern->get(begin, cursor).unwrap());
            rendered.push_str(arguments[index - one].as_str());
            begin = end;
        }
        cursor = end;
    }
    rendered.push_str(pattern->get(begin, bytes.len()).unwrap());
    return rendered;
}
} // namespace

auto PluginTranslations::from_response(const control::M_PluginTranslationListResponse &response) -> Ptr {
    auto snapshot = PluginTranslations {};
    auto invalid = HashSet<String>::make();
    for (const auto &document : response.f_documents) {
        const auto &plugin_id = document->f_plugin_id;
        if (invalid.contains(plugin_id))
            continue;
        auto locale = translation_locale(document->f_locale.as_str());
        auto existing = snapshot.translations_.get_mut(plugin_id);
        if (plugin_id.is_empty() || !locale || (existing && (*existing)->contains_key(*locale))) {
            invalid.insert(plugin_id.clone());
            continue;
        }

        const auto text = rstd::str_::from_utf8(document->f_po.as_slice());
        if (text.is_err()) {
            invalid.insert(plugin_id.clone());
            continue;
        }
        auto parsed = po::parse(*text);
        if (parsed.is_err()) {
            invalid.insert(plugin_id.clone());
            continue;
        }
        auto runtime = po::runtime_view(document->f_locale.as_str(), *parsed);
        if (runtime.is_err()) {
            invalid.insert(plugin_id.clone());
            continue;
        }

        auto messages = Messages::make();
        for (auto &translation : runtime->translations)
            (void)messages.insert(rstd::move(translation.msgid), rstd::move(translation.msgstr));
        if (existing) {
            (void)(*existing)->insert(rstd::move(locale).unwrap(), rstd::move(messages));
        } else {
            auto locales = Locales::make();
            (void)locales.insert(rstd::move(locale).unwrap(), rstd::move(messages));
            (void)snapshot.translations_.insert(plugin_id.clone(), rstd::move(locales));
        }
    }
    for (const auto &plugin_id : invalid.iter()) {
        rstd::io::eprintln("plugin translations: rejected documents for '{}'", plugin_id->as_str());
        (void)snapshot.translations_.remove(*plugin_id);
    }
    return Ptr::make(rstd::move(snapshot));
}

auto PluginTranslations::translate(const PluginText &text, ref<str> locale) const -> String {
    if (!text.message)
        return text.literal.clone();
    const auto &message = *text.message;
    auto chosen = message.msgid.as_str();
    if (auto locales = translations_.get(message.plugin_id)) {
        if (auto normalized = translation_locale(locale)) {
            auto candidate = normalized->as_str();
            if (candidate != "en"_str && !candidate->starts_with("en-"_str)) {
                for (; !candidate->is_empty(); candidate = shorter_locale(candidate)) {
                    auto messages = (*locales)->get(candidate);
                    if (!messages)
                        continue;
                    auto match = (*messages)->get(message.msgid);
                    if (!match || (*match)->is_empty())
                        continue;
                    chosen = (*match)->as_str();
                    break;
                }
            }
        }
    }
    return substitute_arguments(chosen, message.arguments.as_slice());
}
} // namespace waywallen::vui_ui
