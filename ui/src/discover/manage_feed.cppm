export module waywallen.vui_ui:discover.manage_feed;
import :backend.plugin_translation;
import :backend.transport;
import :discover.model;
import :discover.qr_artwork;
import rstd;
import vui;
import vui.svg;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export using RemoteManageValues = rstd::collections::HashMap<String, String>;

export struct RemoteManageIntent {
    DiscoverSnapshot::Source source;
    String action_id, browser_helper;
    RemoteManageValues values = RemoteManageValues::make();
};

export enum class RemoteManageNoticeKind {
    LoadFailed,
    SaveFailed,
    ActionFailed,
    SignedIn,
    SignInFailed,
    SignInExpired
};
export struct RemoteManageNotice {
    RemoteManageNoticeKind kind;
    PluginText text;
};

export enum class RemoteLoginPhase { Starting,
                                     Waiting,
                                     Verifying,
                                     Failed,
                                     Expired };
export struct RemoteLoginView {
    using Ptr = Arc<RemoteLoginView>;
    RemoteLoginPhase phase;
    PluginText title, instruction, error;
    RemoteActionKind kind { RemoteActionKind::Browser };
    PluginText display_value;
    Option<vui::svg::Picture> artwork;
};

export struct RemoteManageSnapshot {
    using Ptr = Arc<RemoteManageSnapshot>;
    Option<DiscoverSnapshot::Source> source;
    bool opened {}, ready {}, loaded {}, saving {}, invoking {};
    RemoteManageValues values = RemoteManageValues::make();
    Option<RemoteLoginView::Ptr> login;
};

namespace {
using Payload = control::M_Request::C_o_payload;
using Notice = RemoteManageNoticeKind;

void merge_values(auto &target, const auto &patch) {
    for (auto [key, value] : patch.iter())
        (void)target.insert(key->clone(), value->clone());
}

auto display_text(const Option<Box<control::M_PluginMessage>> &message, ref<str> fallback)
    -> PluginText {
    return message && !(*message)->f_plugin_id.is_empty() && !(*message)->f_msgid.is_empty()
               ? read_plugin_text(message, fallback)
               : PluginText { .literal = String::make(fallback) };
}

auto copy_text(const PluginText &text) -> PluginText {
    if (const auto &message = text.message)
        return { .message = Some(PluginMessage { message->plugin_id.clone(),
                                                 message->msgid.clone(),
                                                 message->arguments.clone() }) };
    return { .literal = text.literal.clone() };
}
} // namespace

export class RemoteManageFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    using Done = Arc<Mutex<bool>>;
    struct Active {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };
    struct Batch {
        String source;
        RemoteManageValues values;
    };
    struct Timer {
        Done done;
        AbortOnDropHandle<void> task;
    };
    using QrState = control::E_QrLoginState;
    struct QrProgress {
        String session;
        QrState state { QrState::v_QR_LOGIN_STATE_UNSPECIFIED };
        PluginText title, instruction, display_value, error;
        Option<vui::svg::Picture> artwork;
    };
    struct LoginAttempt {
        String source, action, session;
        RemoteActionKind kind;
        bool dismissed {};
        Vec<QrProgress> qr;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    bool dirty_ { true }, closed_ {};
    RemoteManageSnapshot view_;
    RemoteManageValues pending_ = RemoteManageValues::make();
    Vec<Batch> writes_;
    Option<Batch> saving_;
    Option<Timer> timer_;
    Option<Active> read_, write_, action_, cancel_;
    Option<LoginAttempt> expected_;
    Vec<RemoteManageNotice> notices_;

    static auto receive(coro<Reply> request, Inbox box, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *box->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto debounce(Done done, vui::FrameWaker wake) -> coro<void> {
        co_await rstd::async::sleep(rstd::time::Duration::from_millis(u64(250)));
        *done->lock().unwrap() = true;
        (void)wake.request();
    }

    auto send(Payload payload, u64 timeout_seconds = u64(10)) -> Active {
        control::M_Request request {};
        request.o_payload = Some(rstd::move(payload));
        auto inbox = Inbox::make(None());
        auto task =
            runtime_.spawn(receive(session_->request(rstd::move(request),
                                                     rstd::time::Duration::from_secs(timeout_seconds)),
                                   inbox.clone(),
                                   wake_));
        return { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) };
    }

    static auto poll(Option<Active> &active) -> Option<Reply> {
        if (!active)
            return None();
        auto reply = active->inbox->lock().unwrap()->take();
        if (reply)
            active = None();
        return reply;
    }

    void changed() {
        dirty_ = true;
        (void)wake_.request();
    }

    void notice(Notice kind, String plain = {}) {
        notices_.push({ kind, { .literal = rstd::move(plain) } });
    }

    void reload() {
        if (!view_.opened || !session_ || read_)
            return;
        read_ = Some(send(Payload::make_settings_get(Box<control::M_SettingsGetRequest>::make())));
    }

    void flush() {
        timer_ = None();
        if (pending_.is_empty() || !view_.source)
            return;
        writes_.push(
            { (*view_.source)->id.clone(), rstd::exchange(pending_, RemoteManageValues::make()) });
        changed();
    }

    void next_write() {
        if (!session_ || write_ || writes_.is_empty())
            return;
        saving_ = Some(writes_.remove(usize()));
        auto patch = Box<control::M_RemoteSettingsPatchRequest>::make();
        patch->f_source_id = saving_->source.clone();
        merge_values(patch->f_values, saving_->values);
        write_ = Some(send(Payload::make_remote_settings_patch(rstd::move(patch))));
    }

    template <class Map>
    void apply_settings(const Map &values) {
        if (!view_.source)
            return;
        view_.values.clear();
        if (auto source = values.get((*view_.source)->id.as_str()))
            merge_values(view_.values, (**source)->f_values);
        view_.loaded = true;
        dirty_ = true;
    }

    void browser_event(const control::M_BrowserLoginProgress &event) {
        if (!expected_ || expected_->kind != RemoteActionKind::Browser ||
            expected_->source.as_str() != event.f_plugin_id.as_str() ||
            expected_->action.as_str() != event.f_action_id.as_str() ||
            event.f_session_id.is_empty())
            return;
        using Wire = control::E_BrowserLoginState;
        const auto phase = control::known_E_BrowserLoginState(event.f_state);
        if (!phase || *phase == Wire::v_BROWSER_LOGIN_STATE_UNSPECIFIED)
            return;
        if (expected_->session.is_empty()) {
            if (*phase != Wire::v_BROWSER_LOGIN_STATE_STARTING)
                return;
            expected_->session = event.f_session_id.clone();
        }
        if (expected_->session != event.f_session_id)
            return;
        auto title = display_text(event.f_title_text, event.f_title.as_str());
        auto hint = display_text(event.f_instruction_text, event.f_instruction.as_str());
        auto error = display_text(event.f_error_text, event.f_error.as_str());
        if (view_.login) {
            if (title.is_empty())
                title = copy_text((*view_.login)->title);
            if (hint.is_empty())
                hint = copy_text((*view_.login)->instruction);
            if (error.is_empty())
                error = copy_text((*view_.login)->error);
        }
        auto show = [&](RemoteLoginPhase state) {
            view_.login = Some(RemoteLoginView::Ptr::make(
                RemoteLoginView { state, rstd::move(title), rstd::move(hint), rstd::move(error) }));
        };
        switch (*phase) {
        case Wire::v_BROWSER_LOGIN_STATE_STARTING:
            show(RemoteLoginPhase::Starting);
            break;
        case Wire::v_BROWSER_LOGIN_STATE_WAITING:
            show(RemoteLoginPhase::Waiting);
            break;
        case Wire::v_BROWSER_LOGIN_STATE_VERIFYING:
            show(RemoteLoginPhase::Verifying);
            break;
        case Wire::v_BROWSER_LOGIN_STATE_FAILED:
        case Wire::v_BROWSER_LOGIN_STATE_EXPIRED: {
            const auto expired = *phase == Wire::v_BROWSER_LOGIN_STATE_EXPIRED;
            notices_.push(
                { expired ? Notice::SignInExpired : Notice::SignInFailed, copy_text(error) });
            show(expired ? RemoteLoginPhase::Expired : RemoteLoginPhase::Failed);
            expected_ = None();
            break;
        }
        case Wire::v_BROWSER_LOGIN_STATE_SUCCEEDED:
            notices_.push(
                { Notice::SignedIn,
                  display_text(event.f_display_value_text, event.f_display_value.as_str()) });
            [[fallthrough]];
        case Wire::v_BROWSER_LOGIN_STATE_CANCELLED:
            view_.login = None();
            expected_ = None();
            break;
        case Wire::v_BROWSER_LOGIN_STATE_UNSPECIFIED:
            break;
        }
        if (!expected_)
            action_ = None();
        changed();
    }

    void present_qr(const QrProgress &progress) {
        if (expected_->dismissed)
            return;
        auto show = [&](RemoteLoginPhase phase) {
            view_.login = Some(RemoteLoginView::Ptr::make(RemoteLoginView {
                .phase = phase,
                .title = copy_text(progress.title),
                .instruction = copy_text(progress.instruction),
                .error = copy_text(progress.error),
                .kind = RemoteActionKind::Qr,
                .display_value = copy_text(progress.display_value),
                .artwork = progress.artwork ? Some(vui::svg::Picture(*progress.artwork))
                                            : None<vui::svg::Picture>() }));
        };
        switch (progress.state) {
        case QrState::v_QR_LOGIN_STATE_STARTING:
            show(RemoteLoginPhase::Starting);
            break;
        case QrState::v_QR_LOGIN_STATE_AWAITING_SCAN:
        case QrState::v_QR_LOGIN_STATE_CHALLENGE_CHANGED:
            show(RemoteLoginPhase::Waiting);
            break;
        case QrState::v_QR_LOGIN_STATE_AWAITING_CONFIRMATION:
            show(RemoteLoginPhase::Verifying);
            break;
        case QrState::v_QR_LOGIN_STATE_SUCCEEDED:
            notices_.push({ Notice::SignedIn, copy_text(progress.display_value) });
            break;
        case QrState::v_QR_LOGIN_STATE_EXPIRED:
            notices_.push({ Notice::SignInExpired, copy_text(progress.error) });
            break;
        case QrState::v_QR_LOGIN_STATE_FAILED:
            notices_.push({ Notice::SignInFailed, copy_text(progress.error) });
            break;
        case QrState::v_QR_LOGIN_STATE_CANCELLED:
        case QrState::v_QR_LOGIN_STATE_UNSPECIFIED:
            break;
        }
        if (progress.state == QrState::v_QR_LOGIN_STATE_SUCCEEDED ||
            progress.state == QrState::v_QR_LOGIN_STATE_EXPIRED ||
            progress.state == QrState::v_QR_LOGIN_STATE_FAILED ||
            progress.state == QrState::v_QR_LOGIN_STATE_CANCELLED) {
            view_.login = None();
            expected_ = None();
        }
        changed();
    }

    void qr_event(const control::M_QrLoginProgress &event) {
        if (!expected_ || expected_->kind != RemoteActionKind::Qr || expected_->dismissed ||
            expected_->source != event.f_plugin_id || expected_->action != event.f_action_id ||
            event.f_session_id.is_empty() ||
            (!expected_->session.is_empty() && expected_->session != event.f_session_id))
            return;
        const auto state = control::known_E_QrLoginState(event.f_state);
        if (!state || *state == QrState::v_QR_LOGIN_STATE_UNSPECIFIED)
            return;
        auto &progress = expected_->qr;
        auto index = usize();
        while (index < progress.len() && progress[index].session != event.f_session_id)
            ++index;
        if (index == progress.len()) {
            // Progress is broadcast, and may arrive before the action reply identifies our session.
            if (progress.len() == usize(4)) {
                (void)progress.remove(usize());
                --index;
            }
            progress.push({ .session = event.f_session_id.clone() });
        }
        auto &latest = progress[index];
        latest.state = *state;
        const auto update_text = [](PluginText &value, const auto &localized, ref<str> literal) {
            auto update = display_text(localized, literal);
            if (!update.is_empty())
                value = rstd::move(update);
        };
        update_text(latest.title, event.f_title_text, event.f_title.as_str());
        update_text(latest.instruction, event.f_instruction_text, event.f_instruction.as_str());
        update_text(latest.display_value, event.f_display_value_text, event.f_display_value.as_str());
        update_text(latest.error, event.f_error_text, event.f_error.as_str());
        if (!event.f_qr_image.is_empty())
            latest.artwork = read_qr_artwork(event.f_qr_image.as_str());
        if (!expected_->session.is_empty())
            present_qr(latest);
    }

  public:
    RemoteManageFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void open(DiscoverSnapshot::Source source) {
        if (closed_ || view_.opened || !source)
            return;
        view_.source = Some(rstd::move(source));
        view_.opened = true;
        view_.loaded = false;
        view_.values.clear();
        reload();
        changed();
    }

    void close_page() {
        if (!view_.opened)
            return;
        if (expected_ && expected_->kind == RemoteActionKind::Qr)
            cancel_login();
        flush();
        view_.opened = false;
        read_ = None();
        changed();
    }

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        if (write_ || !pending_.is_empty() || !writes_.is_empty())
            notice(Notice::SaveFailed);
        session_ = session;
        generation_ = generation;
        for (auto *task : { &read_, &write_, &action_, &cancel_ })
            *task = None();
        timer_ = None();
        saving_ = None();
        expected_ = None();
        writes_.clear();
        pending_.clear();
        view_.login = None();
        view_.ready = session != nullptr;
        if (session_) {
            view_.loaded = false;
            reload();
        }
        changed();
    }

    void edit(ref<str> key, ref<str> value) {
        if (closed_ || !session_ || !view_.opened || !view_.loaded || key.is_empty() ||
            !view_.source)
            return;
        bool declared = false;
        for (const auto &setting : (*view_.source)->settings.as_slice())
            if (setting.key.as_str() == key) {
                declared = true;
                break;
            }
        if (!declared)
            return;
        (void)pending_.insert(String::make(key), String::make(value));
        auto done = Done::make(false);
        auto task = runtime_.spawn(debounce(done.clone(), wake_));
        timer_ = Some(Timer { rstd::move(done), AbortOnDropHandle(rstd::move(task)) });
        changed();
    }

    void invoke(RemoteManageIntent intent) {
        if (closed_ || !session_ || action_ || expected_ || cancel_ || !intent.source)
            return;
        const auto *action = intent.source->action(intent.action_id.as_str());
        if (!action || !action->visible || !action->enabled ||
            action->kind == RemoteActionKind::Unavailable)
            return;
        auto request = Box<control::M_PluginActionRequest>::make();
        request->f_plugin_id = intent.source->id.clone();
        request->f_action_id = rstd::move(intent.action_id);
        if (action->kind == RemoteActionKind::Form) {
            for (const auto &field : action->fields.as_slice()) {
                auto value = intent.values.remove(field.key.as_str());
                if (field.required && (!value || value->is_empty()))
                    return;
                if (value)
                    (void)request->f_values.insert(field.key.clone(), rstd::move(value).unwrap());
            }
        } else if (action->kind == RemoteActionKind::Browser || action->kind == RemoteActionKind::Qr) {
            if (action->kind == RemoteActionKind::Browser)
                request->f_browser_helper_id = rstd::move(intent.browser_helper);
            expected_ = Some(LoginAttempt { .source = request->f_plugin_id.clone(),
                                            .action = request->f_action_id.clone(),
                                            .kind = action->kind });
            if (action->kind == RemoteActionKind::Qr)
                view_.login = Some(RemoteLoginView::Ptr::make(RemoteLoginView {
                    .phase = RemoteLoginPhase::Starting,
                    .kind = RemoteActionKind::Qr }));
        }
        const auto timeout = action->kind == RemoteActionKind::Qr ? u64(55) : u64(10);
        action_ = Some(send(Payload::make_plugin_action(rstd::move(request)), timeout));
        changed();
    }

    void cancel_login() {
        if (expected_ && expected_->kind == RemoteActionKind::Qr && expected_->session.is_empty()) {
            expected_->dismissed = true;
            expected_->qr.clear();
            view_.login = None();
            changed();
            return;
        }
        if (session_ && expected_ && !expected_->session.is_empty() && !cancel_) {
            if (expected_->kind == RemoteActionKind::Qr) {
                auto request = Box<control::M_QrLoginCancelRequest>::make();
                request->f_session_id = expected_->session.clone();
                cancel_ = Some(send(Payload::make_qr_login_cancel(rstd::move(request))));
            } else {
                auto request = Box<control::M_BrowserLoginCancelRequest>::make();
                request->f_session_id = expected_->session.clone();
                cancel_ = Some(send(Payload::make_browser_login_cancel(rstd::move(request))));
            }
        }
        expected_ = None();
        view_.login = None();
        changed();
    }

    void event(const control::M_Event &event) {
        if (!session_ || !event.o_payload)
            return;
        const auto &payload = *event.o_payload;
        if (payload.is_browser_login_progress())
            browser_event(*payload.as_browser_login_progress());
        if (payload.is_qr_login_progress())
            qr_event(*payload.as_qr_login_progress());
        if (view_.opened && payload.is_settings_changed())
            apply_settings(payload.as_settings_changed()->f_plugins);
    }

    auto drain() -> Option<RemoteManageSnapshot::Ptr> {
        if (closed_)
            return None();
        if (timer_ && *timer_->done->lock().unwrap())
            flush();
        if (auto result = poll(read_)) {
            if (result->is_ok())
                apply_settings((*result)->o_payload->as_settings_get()->f_plugins);
            else
                notice(Notice::LoadFailed, rstd::move(*result).unwrap_err().message);
            dirty_ = true;
        }
        if (auto result = poll(write_)) {
            if (result->is_ok()) {
                if (view_.source && saving_->source == (*view_.source)->id)
                    merge_values(view_.values, saving_->values);
            } else
                notice(Notice::SaveFailed, rstd::move(*result).unwrap_err().message);
            saving_ = None();
            if (writes_.is_empty() && pending_.is_empty())
                reload();
            dirty_ = true;
        }
        if (auto result = poll(action_)) {
            const bool dismissed = expected_ && expected_->dismissed;
            if (result->is_err()) {
                if (!dismissed)
                    notice(Notice::ActionFailed, rstd::move(*result).unwrap_err().message);
                expected_ = None();
                view_.login = None();
            } else {
                const auto &reply = *(*result)->o_payload->as_plugin_action();
                if (!reply.f_accepted) {
                    if (!dismissed)
                        notice(Notice::ActionFailed, reply.f_error.clone());
                    expected_ = None();
                    view_.login = None();
                } else if (expected_ && expected_->session.is_empty()) {
                    expected_->session = reply.f_session_id.clone();
                    if (expected_->session.is_empty()) {
                        if (!dismissed)
                            notice(Notice::ActionFailed);
                        expected_ = None();
                        view_.login = None();
                    } else if (expected_->kind == RemoteActionKind::Qr) {
                        if (dismissed) {
                            cancel_login();
                        } else {
                            auto &qr = expected_->qr;
                            qr.retain([&](const QrProgress &progress) {
                                return progress.session == expected_->session;
                            });
                            if (!qr.is_empty())
                                present_qr(qr[usize()]);
                        }
                    }
                }
            }
            dirty_ = true;
        }
        if (poll(cancel_))
            dirty_ = true;
        next_write();
        if (!rstd::exchange(dirty_, false))
            return None();
        auto values = view_.values.clone();
        if (view_.source) {
            if (saving_ && saving_->source == (*view_.source)->id)
                merge_values(values, saving_->values);
            for (const auto &batch : writes_.as_slice())
                if (batch.source == (*view_.source)->id)
                    merge_values(values, batch.values);
            merge_values(values, pending_);
        }
        return Some(RemoteManageSnapshot::Ptr::make(RemoteManageSnapshot {
            .source = view_.source.clone(),
            .opened = view_.opened,
            .ready = view_.ready,
            .loaded = view_.loaded,
            .saving = bool(write_) || !pending_.is_empty() || !writes_.is_empty(),
            .invoking = bool(action_) || bool(expected_) || bool(cancel_),
            .values = rstd::move(values),
            .login = view_.login.clone() }));
    }

    auto take_notices() -> Vec<RemoteManageNotice> {
        return rstd::exchange(notices_, Vec<RemoteManageNotice> {});
    }

    auto close() -> coro<void> {
        close_page();
        closed_ = true;
        const auto grace = rstd::time::Duration::from_millis(u64(500));
        if (expected_ && expected_->kind == RemoteActionKind::Qr) {
            if (expected_->session.is_empty() && action_) {
                auto request = action_.take().unwrap();
                (void)co_await rstd::async::timeout(rstd::move(request.task), grace);
                auto reply = request.inbox->lock().unwrap()->take();
                if (reply && reply->is_ok()) {
                    const auto &result = *(*reply)->o_payload->as_plugin_action();
                    if (result.f_accepted)
                        expected_->session = result.f_session_id.clone();
                }
            }
            cancel_login();
        }
        if (auto request = cancel_.take())
            (void)co_await rstd::async::timeout(rstd::move(request->task), grace);
        session_ = nullptr;
        for (auto *task : { &read_, &write_, &action_, &cancel_ })
            *task = None();
        timer_ = None();
    }
};
} // namespace waywallen::vui_ui
