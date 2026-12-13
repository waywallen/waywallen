export module waywallen.vui_ui:backend.plugin_translation;
import :backend.transport;
import rstd;
import vui;
import waywallen.control;
import waywallen.i18n.po;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using rstd::sync::Mutex;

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
    -> PluginText {
    if (!message)
        return { .literal = String::make(plain) };
    const auto &wire = **message;
    return { .message = Some(PluginMessage { wire.f_plugin_id.clone(), wire.f_msgid.clone(), wire.f_arguments.clone() }) };
}

namespace {
namespace po = waywallen::i18n::po;

using Messages = HashMap<String, String>;
using Locales = HashMap<String, Messages>;
using Translations = HashMap<String, Locales>;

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

export class PluginTranslations {
    Translations translations_ = Translations::make();

  public:
    using Ptr = Arc<PluginTranslations>;

    static auto from_response(const control::M_PluginTranslationListResponse &response) -> Ptr {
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

    auto translate(const PluginText &text, ref<str> locale) const -> String {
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
};

export class PluginTranslationFeed {
    using Snapshot = PluginTranslations::Ptr;
    using Reply = Result<control::M_Response, ControlError>;
    struct Fetch {
        Option<Snapshot> value;
    };
    using Inbox = Arc<Mutex<Option<Fetch>>>;
    struct Active {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    Option<Active> active_;
    Option<Snapshot> published_;
    bool needs_refresh_ {};
    bool closed_ {};

    static auto fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        Option<Snapshot> snapshot;
        if (reply.is_ok() && reply->o_payload && reply->o_payload->is_plugin_translation_list())
            snapshot = Some(PluginTranslations::from_response(*reply->o_payload->as_plugin_translation_list()));
        else if (reply.is_err())
            rstd::io::eprintln("plugin translations: refresh failed: {}", reply.unwrap_err().message.as_str());
        *inbox->lock().unwrap() = Some(Fetch { rstd::move(snapshot) });
        (void)wake.request();
    }

  public:
    PluginTranslationFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        session_ = session;
        generation_ = generation;
        active_ = None();
        published_ = Some(Snapshot::make());
        needs_refresh_ = session != nullptr;
    }

    void event(const control::M_Event &event) {
        if (!closed_ && session_ && event.o_payload && event.o_payload->is_plugin_changed())
            needs_refresh_ = true;
    }

    auto drain() -> Option<Snapshot> {
        if (closed_)
            return None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                active_ = None();
                if (!needs_refresh_ && reply->value)
                    published_ = rstd::move(reply->value);
            }
        }
        if (session_ && needs_refresh_ && !active_) {
            needs_refresh_ = false;
            control::M_Request request;
            request.o_payload = Some(control::M_Request::C_o_payload::make_plugin_translation_list(
                Box<control::M_PluginTranslationListRequest>::make()));
            auto inbox = Inbox::make(Option<Fetch> {});
            auto task = runtime_.spawn(fetch(session_->request(rstd::move(request)), inbox.clone(), wake_));
            active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
        }
        return published_.take();
    }

    void close() {
        closed_ = true;
        active_ = None();
        published_ = None();
        session_ = nullptr;
    }
};
} // namespace waywallen::vui_ui
