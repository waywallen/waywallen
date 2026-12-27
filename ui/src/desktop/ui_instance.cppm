export module waywallen.vui_ui:desktop.ui_instance;
import :window.start_page;
import rstd;
import vui;
#if defined(__linux__) && !defined(__ANDROID__)
import dbusto;
#endif

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
namespace {
struct RaiseInbox {
    struct Pending {
        Option<vui::FrameWaker> wake;
        Option<String> token;
        Option<StartPage> page;
        bool enabled {};
    };
    Mutex<Pending> pending { Pending {} };

    void enable(bool enabled) const {
        auto state = pending.lock().unwrap();
        state->enabled = enabled;
        if (!enabled) {
            state->token = None();
            state->page = None();
        }
    }

    void set_waker(vui::FrameWaker wake) const {
        bool has_token;
        {
            auto state = pending.lock().unwrap();
            state->wake.insert(vui::FrameWaker(wake));
            has_token = bool(state->token);
        }
        if (has_token)
            (void)wake.request();
    }

    auto push(String token, Option<StartPage> page) const -> bool {
        Option<vui::FrameWaker> wake;
        {
            auto state = pending.lock().unwrap();
            if (!state->enabled)
                return false;
            if (!state->token && state->wake)
                wake.insert(vui::FrameWaker(*state->wake));
            if (!state->token || !token.is_empty())
                state->token.insert(rstd::move(token));
            if (page)
                state->page = page;
        }
        if (wake)
            (void)wake->request();
        return true;
    }

    auto take() const -> Option<String> { return pending.lock().unwrap()->token.take(); }
    auto take_page() const -> Option<StartPage> { return pending.lock().unwrap()->page.take(); }
};

#if defined(__linux__) && !defined(__ANDROID__)
constexpr auto service_name = "org.waywallen.waywallen.UI"_str;
constexpr auto object_path = "/org/waywallen/waywallen/UI"_str;
constexpr auto interface_id = "org.waywallen.waywallen.UI1"_str;
constexpr auto raise_method = "Raise"_str;
constexpr auto show_page_method = "ShowPage"_str;

struct RaiseInterface {
    Arc<RaiseInbox> inbox;

    static auto dbus_spec() -> dbusto::InterfaceSpec {
        static constexpr dbusto::MethodSpec methods[] { { raise_method, "s"_str, ""_str },
                                                        { show_page_method, "ss"_str, ""_str } };
        return { interface_id, slice<dbusto::MethodSpec>::from_array(methods), {}, {} };
    }

    auto dbus_dispatch(const dbusto::Message &call) -> coro<dbusto::Result<dbusto::Body>> {
        String token;
        Option<StartPage> page;
        if (call.member.as_str() == show_page_method) {
            auto args = dbusto::unpack<String, String>(call.body);
            if (!args)
                co_return Err(rstd::move(args).unwrap_err());
            page = parse_start_page(args->get<0>().as_str());
            if (!page) {
                const auto reason = rstd::format("Unknown page; expected one of: {}", start_page_list);
                co_return Err(dbusto::remote_error("org.freedesktop.DBus.Error.InvalidArgs"_str, reason.as_str()));
            }
            token = rstd::move(args->get<1>());
        } else {
            auto args = dbusto::unpack<String>(call.body);
            if (!args)
                co_return Err(rstd::move(args).unwrap_err());
            token = rstd::move(args->get<0>());
        }
        if (!inbox->push(rstd::move(token), page))
            co_return Err(dbusto::remote_error("org.freedesktop.DBus.Error.Failed"_str,
                                               "Single-instance mode is being disabled"_str));
        co_return Ok(dbusto::Body::make());
    }

    auto dbus_get(ref<str>) -> coro<dbusto::Result<dbusto::Value>> {
        co_return Err(dbusto::remote_error("org.freedesktop.DBus.Error.UnknownProperty"_str,
                                           "The UI interface has no properties"_str));
    }

    auto dbus_set(ref<str>, const dbusto::Value &) -> coro<dbusto::Result<empty>> {
        co_return Err(dbusto::remote_error("org.freedesktop.DBus.Error.UnknownProperty"_str,
                                           "The UI interface has no properties"_str));
    }
};

auto dispatch_calls(dbusto::Connection connection, dbusto::Object object) -> coro<void> {
    while (auto message = co_await connection.next()) {
        if (message->type == dbusto::MessageType::MethodCall)
            (void)co_await object.handle(connection.clone(), rstd::move(*message));
    }
}

struct Registration {
    dbusto::Connection connection;
    AbortOnDropHandle<dbusto::Result<empty>> driver;
    AbortOnDropHandle<void> dispatch;

    auto close() -> coro<void> {
        (void)co_await connection.close();
        (void)co_await rstd::move(dispatch);
        (void)co_await rstd::move(driver);
    }
};

struct Claim {
    Option<Registration> registration;
    bool secondary {};
};

auto claim_bus(Arc<RaiseInbox> inbox, Option<String> startup_token, Option<StartPage> page) -> coro<Claim> {
    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (!address || address->is_empty())
        co_return Claim {};
    const auto timeout = rstd::time::Duration::from_secs(u64(2));
    auto opened = co_await dbusto::connect(address->as_str(), { .setup_timeout = timeout, .call_timeout = timeout });
    if (!opened) {
        rstd::io::eprintln("UI single-instance: session bus unavailable: {}", opened.unwrap_err());
        co_return Claim {};
    }

    auto connection = rstd::move(opened->connection);
    auto driver = AbortOnDropHandle(rstd::async::spawn(rstd::move(opened->driver).run()));
    auto claimed = co_await connection.claim_name(service_name);
    bool secondary = false;
    if (!claimed) {
        rstd::io::eprintln("UI single-instance: D-Bus name claim failed: {}", claimed.unwrap_err());
    } else if (*claimed != dbusto::NameClaim::Exists) {
        auto object = dbusto::Object::make(object_path).unwrap();
        object.add(RaiseInterface { rstd::move(inbox) }).unwrap();
        auto dispatch = AbortOnDropHandle(rstd::async::spawn(dispatch_calls(connection.clone(), rstd::move(object))));
        co_return Claim { Some(Registration { rstd::move(connection), rstd::move(driver), rstd::move(dispatch) }), false };
    } else if (startup_token) {
        secondary = true;
        auto body = page ? dbusto::pack(String::make(start_page_name(*page)), rstd::move(*startup_token))
                         : dbusto::pack(rstd::move(*startup_token));
        const auto method = page ? show_page_method : raise_method;
        auto reply = co_await connection.call(dbusto::method_call(service_name, object_path, interface_id, method, rstd::move(body)));
        if (!reply)
            rstd::io::eprintln("UI single-instance: {} failed: {}", method, reply.unwrap_err());
    } else {
        rstd::io::eprintln("UI single-instance: another window owns the D-Bus name");
    }

    (void)co_await connection.close();
    (void)co_await rstd::move(driver);
    co_return Claim { None(), secondary };
}

auto watch_setting(rstd::async::watch::Receiver<bool> changes, Arc<RaiseInbox> inbox,
                   Option<Registration> registration) -> coro<void> {
    while (co_await changes.changed()) {
        const bool enabled = *changes.borrow();
        if (enabled && !registration) {
            auto claim = co_await claim_bus(inbox.clone(), None(), None());
            registration = rstd::move(claim.registration);
        } else if (!enabled && registration) {
            co_await registration->close();
            registration = None();
        }
    }
    if (registration)
        co_await registration->close();
}
#endif
} // namespace

export class UiInstance {
    RuntimeHandle runtime_;
    Arc<RaiseInbox> inbox_ = Arc<RaiseInbox>::make();
#if defined(__linux__) && !defined(__ANDROID__)
    Option<rstd::async::watch::Sender<bool>> setting_;
    Option<AbortOnDropHandle<void>> worker_;
#endif

  public:
    explicit UiInstance(RuntimeHandle runtime) : runtime_(rstd::move(runtime)) {}

    auto claim(bool enabled, String startup_token, Option<StartPage> page) -> coro<bool> {
#if defined(__linux__) && !defined(__ANDROID__)
        if (setting_)
            co_return true;
        inbox_->enable(enabled);
        Option<Registration> registration;
        if (enabled) {
            auto claim = co_await claim_bus(inbox_.clone(), Some(rstd::move(startup_token)), page);
            if (claim.secondary)
                co_return false;
            registration = rstd::move(claim.registration);
        }
        setting_.insert(rstd::async::watch::Sender<bool>(enabled));
        worker_.insert(AbortOnDropHandle(runtime_.spawn(
            watch_setting(setting_->subscribe(), inbox_.clone(), rstd::move(registration)))));
#else
        (void)enabled;
        (void)startup_token;
        (void)page;
#endif
        co_return true;
    }

    void set_waker(vui::FrameWaker wake) { inbox_->set_waker(rstd::move(wake)); }
    auto take_raise() -> Option<String> { return inbox_->take(); }
    auto take_page() -> Option<StartPage> { return inbox_->take_page(); }

    void set_enabled(bool enabled) {
#if defined(__linux__) && !defined(__ANDROID__)
        if (!setting_)
            return;
        inbox_->enable(enabled);
        (void)setting_->send_replace(enabled);
#else
        (void)enabled;
#endif
    }

    auto close() -> coro<void> {
        inbox_->enable(false);
#if defined(__linux__) && !defined(__ANDROID__)
        setting_ = None();
        if (auto worker = worker_.take())
            (void)co_await rstd::move(*worker);
#endif
        co_return;
    }
};
} // namespace waywallen::vui_ui
