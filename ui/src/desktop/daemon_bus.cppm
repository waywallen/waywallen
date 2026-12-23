export module waywallen.vui_ui:desktop.daemon_bus;
import rstd;
#if defined(__linux__) && !defined(__ANDROID__)
import dbusto;
#endif

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::coro;
using rstd::time::Duration;

export namespace waywallen::vui_ui {

inline constexpr auto daemon_bus_name = "org.waywallen.waywallen.Daemon"_str;
inline constexpr auto daemon_bus_path = "/org/waywallen/waywallen/Daemon"_str;
inline constexpr auto daemon_bus_interface = "org.waywallen.waywallen.Daemon1"_str;

struct DaemonEndpoint {
    u16 port {};
    String owner;
    String version;
    Vec<String> capabilities;

    auto supports(ref<str> capability) const -> bool {
        for (const auto &item : capabilities)
            if (item.as_str() == capability)
                return true;
        return false;
    }
};

enum class DaemonDiscoveryError {
    InvalidInput,
    Unavailable,
    NotReady,
    TimedOut,
    InvalidReply,
    VersionMissing,
    VersionMismatch,
};

struct DaemonDiscoveryFailure {
    DaemonDiscoveryError kind;
    String message;
    String daemon_version;
};

struct DaemonDiscoveryOptions {
    String ui_version = LITO_PKG_VERSION ""_Str;
    Option<u16> explicit_port;
    Duration timeout = Duration::from_secs(u64(5));
};

using DaemonDiscoveryResult = Result<DaemonEndpoint, DaemonDiscoveryFailure>;

} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {

using DiscoveryError = DaemonDiscoveryError;

auto fail(DiscoveryError kind, ref<str> message) -> DaemonDiscoveryFailure {
    return { kind, String::make(message), {} };
}

#if defined(__linux__) && !defined(__ANDROID__)
using rstd::async::AbortOnDropHandle;
using rstd::time::Instant;

constexpr auto bus_name = "org.freedesktop.DBus"_str;
constexpr auto bus_path = "/org/freedesktop/DBus"_str;
constexpr auto properties_iface = "org.freedesktop.DBus.Properties"_str;
constexpr auto control_revision = "control.v1"_str;

// The common bus errors in words a person can act on (and translate, see
// l10n/errors_en.arb); any other error keeps the text the bus sent.
auto bus_error_text(const dbusto::Error &error, bool timeout) -> String {
    if (timeout)
        return "no reply in time"_Str;
    if (error.is_Closed())
        return "the session bus connection was closed"_Str;
    if (error.is_Remote()) {
        const auto name = error.as_Remote().name.as_str();
        if (name == "org.freedesktop.DBus.Error.NameHasNoOwner"_str ||
            name == "org.freedesktop.DBus.Error.ServiceUnknown"_str)
            return "the daemon is not running"_Str;
    }
    return rstd::format("{}", error);
}

auto bus_failure(ref<str> operation, const dbusto::Error &error) -> DaemonDiscoveryFailure {
    bool timeout = error.is_TimedOut();
    if (error.is_Remote()) {
        const auto name = error.as_Remote().name.as_str();
        timeout = name == "org.freedesktop.DBus.Error.NoReply"_str ||
                  name == "org.freedesktop.DBus.Error.Timeout"_str;
    }
    const auto kind = timeout ? DiscoveryError::TimedOut : DiscoveryError::Unavailable;
    return { kind, rstd::format("{}: {}", operation, bus_error_text(error, timeout).as_str()), {} };
}

auto get_daemon_owner(const dbusto::Connection &connection)
    -> coro<Result<String, DaemonDiscoveryFailure>> {
    auto reply =
        co_await connection.call(dbusto::method_call(bus_name,
                                                     bus_path,
                                                     bus_name,
                                                     "GetNameOwner"_str,
                                                     dbusto::pack(String::make(daemon_bus_name))));
    if (reply.is_err())
        co_return Err(bus_failure("Resolve the running Waywallen daemon"_str, reply.unwrap_err()));
    auto owner = dbusto::unpack<String>(reply->body);
    if (reply->sender.as_str() != bus_name || owner.is_err() ||
        !owner->get<0>().as_str().starts_with(":"_str) ||
        !dbusto::valid_bus_name(owner->get<0>().as_str()))
        co_return Err(fail(DiscoveryError::InvalidReply,
                           "Session bus did not return a unique Waywallen owner"_str));
    co_return Ok(rstd::move(owner->get<0>()));
}

template <class T>
auto get_property(const dbusto::Connection &connection, ref<str> owner, ref<str> property)
    -> coro<Result<Option<T>, DaemonDiscoveryFailure>> {
    // A unique destination cannot follow or activate a replacement daemon.
    auto reply = co_await connection.call(dbusto::method_call(
        owner,
        daemon_bus_path,
        properties_iface,
        "Get"_str,
        dbusto::pack(String::make(daemon_bus_interface), String::make(property))));
    if (reply.is_err()) {
        const auto error = rstd::move(reply).unwrap_err();
        if (error.is_Remote()) {
            const auto name = error.as_Remote().name.as_str();
            if (name == "org.freedesktop.DBus.Error.UnknownProperty"_str ||
                name == "org.freedesktop.DBus.Error.InvalidArgs"_str)
                co_return Ok(None<T>());
        }
        co_return Err(bus_failure(property, error));
    }
    auto field = dbusto::unpack<dbusto::Value>(reply->body);
    if (reply->sender.as_str() == owner && field.is_ok()) {
        auto decoded = dbusto::Codec<T>::decode(field->template get<0>());
        if (decoded.is_ok())
            co_return Ok(Some(rstd::move(decoded).unwrap()));
    }
    co_return Err(DaemonDiscoveryFailure { DiscoveryError::InvalidReply,
                                           rstd::format("Invalid Waywallen {} property", property),
                                           {} });
}

auto discover_on_bus(const dbusto::Connection &connection, ref<str> ui_version)
    -> coro<DaemonDiscoveryResult> {
    auto owner = co_await get_daemon_owner(connection);
    if (owner.is_err())
        co_return Err(rstd::move(owner).unwrap_err());
    auto port = co_await get_property<u16>(connection, owner->as_str(), "WsPort"_str);
    if (port.is_err())
        co_return Err(rstd::move(port).unwrap_err());
    if (port->is_none())
        co_return Err(fail(DiscoveryError::InvalidReply, "Daemon has no WsPort property"_str));
    if (**port == u16())
        co_return Err(fail(DiscoveryError::NotReady, "Daemon has no ready WebSocket port"_str));

    auto version = co_await get_property<String>(connection, owner->as_str(), "Version"_str);
    if (version.is_err())
        co_return Err(rstd::move(version).unwrap_err());
    if (version->is_none() || (*version)->is_empty())
        co_return Err(fail(DiscoveryError::VersionMissing, "Daemon has no Version property"_str));
    auto capabilities =
        co_await get_property<Vec<String>>(connection, owner->as_str(), "Capabilities"_str);
    if (capabilities.is_err())
        co_return Err(rstd::move(capabilities).unwrap_err());

    DaemonEndpoint endpoint {
        **port,
        rstd::move(owner).unwrap(),
        rstd::move(**version),
        rstd::move(*capabilities).unwrap_or(Vec<String>::make()),
    };
    const bool compatible = endpoint.capabilities.is_empty()
                                ? endpoint.version.as_str() == ui_version
                                : endpoint.supports(control_revision);
    if (!compatible) {
        auto message = endpoint.capabilities.is_empty()
                           ? rstd::format("Daemon version {} does not match the UI version {}",
                                          endpoint.version.as_str(),
                                          ui_version)
                           : String::make("Daemon does not advertise control.v1"_str);
        co_return Err(DaemonDiscoveryFailure {
            DiscoveryError::VersionMismatch,
            rstd::move(message),
            rstd::move(endpoint.version) });
    }
    co_return Ok(rstd::move(endpoint));
}
#endif

} // namespace

export auto discover_daemon(DaemonDiscoveryOptions options = {}) -> coro<DaemonDiscoveryResult> {
    if (options.explicit_port.is_some()) {
        if (*options.explicit_port == u16())
            co_return Err(fail(DiscoveryError::InvalidInput, "WebSocket port must be nonzero"_str));
        // The override is not associated with the daemon holding the desktop bus name.
        co_return Ok(DaemonEndpoint { .port = *options.explicit_port });
    }
    if (options.timeout.is_zero())
        co_return Err(fail(DiscoveryError::InvalidInput, "Discovery timeout must be positive"_str));
#if defined(__linux__) && !defined(__ANDROID__)
    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (address.is_err() || address->is_empty())
        co_return Err(fail(DiscoveryError::Unavailable,
                           "No session bus address; use --ws-port to connect explicitly"_str));

    const auto start = Instant::now();
    auto opened = co_await dbusto::connect(
        address->as_str(),
        { .setup_timeout = options.timeout, .call_timeout = options.timeout });
    if (opened.is_err())
        co_return Err(bus_failure("Connect to the session bus"_str, opened.unwrap_err()));

    auto connected = rstd::move(opened).unwrap();
    auto driver = AbortOnDropHandle(rstd::async::spawn(rstd::move(connected.driver).run()));
    auto result = [&]() -> coro<DaemonDiscoveryResult> {
        const auto remaining = options.timeout.checked_sub(start.elapsed()).unwrap_or(Duration {});
        if (!remaining.is_zero()) {
            auto observed = co_await rstd::async::timeout(
                rstd::async::into_future(
                    discover_on_bus(connected.connection, options.ui_version.as_str())),
                remaining);
            if (observed.is_ok())
                co_return rstd::move(observed).unwrap();
        }
        co_return Err(fail(DiscoveryError::TimedOut, "Waywallen daemon discovery timed out"_str));
    };
    auto discovered = co_await result();
    (void)co_await connected.connection.close();
    (void)co_await rstd::move(driver);
    co_return rstd::move(discovered);
#else
    co_return Err(fail(DiscoveryError::Unavailable, "This platform requires --ws-port"_str));
#endif
}

namespace {
auto request_daemon_method(String owner, ref<str> method, ref<str> description)
    -> coro<Result<empty, String>> {
#if defined(__linux__) && !defined(__ANDROID__)
    if (!owner.as_str().starts_with(":"_str) || !dbusto::valid_bus_name(owner.as_str()))
        co_return Err("This action requires the connected daemon's session bus owner."_Str);

    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (address.is_err() || address->is_empty())
        co_return Err("No session bus address for the daemon action."_Str);

    const auto timeout = Duration::from_secs(u64(2));
    auto opened = co_await dbusto::connect(address->as_str(),
                                           { .setup_timeout = timeout, .call_timeout = timeout });
    if (opened.is_err())
        co_return Err(bus_failure("Connect to the session bus"_str, opened.unwrap_err()).message);

    auto connected = rstd::move(opened).unwrap();
    auto driver = AbortOnDropHandle(rstd::async::spawn(rstd::move(connected.driver).run()));
    auto reply = co_await connected.connection.call(dbusto::method_call(
        owner.as_str(),
        daemon_bus_path,
        daemon_bus_interface,
        method));
    (void)co_await connected.connection.close();
    (void)co_await rstd::move(driver);
    if (reply.is_err())
        co_return Err(bus_failure(description, reply.unwrap_err()).message);
    if (reply->sender.as_str() != owner.as_str() || !reply->body.is_empty())
        co_return Err(rstd::format("Invalid {} reply from the connected daemon.", method));
    co_return Ok(empty {});
#else
    (void)owner;
    (void)method;
    (void)description;
    co_return Err("The daemon's session bus is not available on this platform."_Str);
#endif
}
} // namespace

export auto request_display_refresh(String owner) -> coro<Result<empty, String>> {
    return request_daemon_method(rstd::move(owner), "RefreshDisplays"_str, "Refresh displays"_str);
}

export auto request_daemon_quit(String owner) -> coro<Result<empty, String>> {
    return request_daemon_method(rstd::move(owner), "Quit"_str, "Stop the daemon"_str);
}

export auto await_daemon_shutdown(String owner) -> coro<bool> {
#if defined(__linux__) && !defined(__ANDROID__)
    if (!owner.as_str().starts_with(":"_str) || !dbusto::valid_bus_name(owner.as_str()))
        co_return false;

    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (address.is_err() || address->is_empty())
        co_return false;
    const auto timeout = Duration::from_secs(u64(2));
    auto opened = co_await dbusto::connect(address->as_str(),
                                           { .setup_timeout = timeout, .call_timeout = timeout });
    if (opened.is_err())
        co_return false;

    auto connection = rstd::move(opened->connection);
    auto driver = AbortOnDropHandle(rstd::async::spawn(rstd::move(opened->driver).run()));
    const auto match = rstd::format("type='signal',sender='{}',path='{}',interface='{}',member='ShuttingDown'",
                                    owner.as_str(),
                                    daemon_bus_path,
                                    daemon_bus_interface);
    const auto owner_loss = rstd::format("type='signal',sender='{}',path='{}',interface='{}',"
                                         "member='NameOwnerChanged',arg0='{}',arg2=''",
                                         bus_name,
                                         bus_path,
                                         bus_name,
                                         owner.as_str());
    bool shutdown = false;
    if ((co_await connection.add_match(match.as_str())).is_ok()) {
        (void)co_await connection.add_match(owner_loss.as_str());
        for (;;) {
            auto message = co_await connection.next();
            if (message.is_err())
                break;
            if (message->type != dbusto::MessageType::Signal)
                continue;
            if (message->sender.as_str() == owner.as_str() && message->path.as_str() == daemon_bus_path &&
                message->interface.as_str() == daemon_bus_interface && message->member.as_str() == "ShuttingDown"_str &&
                message->body.is_empty()) {
                shutdown = true;
                break;
            }
            if (message->sender.as_str() == bus_name && message->path.as_str() == bus_path &&
                message->interface.as_str() == bus_name && message->member.as_str() == "NameOwnerChanged"_str) {
                auto args = dbusto::unpack<String, String, String>(message->body);
                if (args && args->get<0>().as_str() == owner.as_str() &&
                    args->get<1>().as_str() == owner.as_str() && args->get<2>().is_empty())
                    break;
            }
        }
    }
    (void)co_await connection.close();
    (void)co_await rstd::move(driver);
    co_return shutdown;
#else
    (void)owner;
    co_return false;
#endif
}

} // namespace waywallen::vui_ui
