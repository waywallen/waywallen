export module waywallen.vui_ui:backend.connection;
import :backend.transport;
import :desktop.daemon_bus;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

export namespace waywallen::vui_ui
{
enum class DaemonPhase
{
    Discovering,
    Connecting,
    Starting,
    Ready,
    Offline,
    Incompatible
};

struct DaemonView {
    DaemonPhase phase { DaemonPhase::Discovering };
    String      message;
    String      daemon_version;
    bool        scanning {};
    u32         active_tasks {};
    bool        paused {}, muted {}, stopped {};
    bool        session_bus {};

    bool operator==(const DaemonView& other) const {
        return phase == other.phase && message.as_str() == other.message.as_str() &&
               daemon_version.as_str() == other.daemon_version.as_str() &&
               scanning == other.scanning && active_tasks == other.active_tasks &&
               paused == other.paused && muted == other.muted && stopped == other.stopped &&
               session_bus == other.session_bus;
    }
};

struct DaemonUpdate {
    Option<DaemonView>    status;
    Vec<control::M_Event> events;
};

// Owned and drained by the window thread. The worker only publishes owned data and wakes it.
class DaemonConnection {
    using DiscoveryInbox = Arc<Mutex<Option<DaemonDiscoveryResult>>>;
    RuntimeHandle                         runtime_;
    Option<u16>                           port_;
    vui::FrameWaker                       wake_;
    DiscoveryInbox                        discovered_;
    Option<AbortOnDropHandle<void>>       discovery_;
    Option<ControlSession>                session_;
    Option<rstd::async::JoinHandle<void>> retiring_;
    String                                bus_owner_;
    String                                daemon_version_;
    using QuitInbox = Arc<Mutex<Option<Result<empty, String>>>>;
    QuitInbox                             quit_result_ = QuitInbox::make(None());
    Option<AbortOnDropHandle<void>>        quit_task_;
    using ShutdownInbox = Arc<Mutex<bool>>;
    struct ShutdownWatch {
        String                  owner;
        ShutdownInbox           noticed;
        AbortOnDropHandle<void> task;
    };
    Option<ShutdownWatch>                 shutdown_watch_;
    u64                                   retry_seconds_ { 1 };
    u64                                   generation_ {};
    bool                                  ready_ {};

    static auto discover(DiscoveryInbox inbox, Option<u16> port, vui::FrameWaker wake,
                         Duration delay) -> coro<void> {
        if (! delay.is_zero()) co_await rstd::async::sleep(delay);
        auto result             = co_await discover_daemon({ .explicit_port = port });
        *inbox->lock().unwrap() = Some(rstd::move(result));
        (void)wake.request();
    }

    static auto retire(ControlSession session) -> coro<void> { co_await session.close(); }

    static auto stop_daemon(String owner, QuitInbox result, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await request_daemon_quit(rstd::move(owner));
        *result->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto observe_shutdown(String owner, ShutdownInbox noticed, vui::FrameWaker wake) -> coro<void> {
        if (co_await await_daemon_shutdown(rstd::move(owner))) {
            *noticed->lock().unwrap() = true;
            (void)wake.request();
        }
    }

    void watch_shutdown(ref<str> owner) {
        if (owner.is_empty()) {
            shutdown_watch_ = None();
            return;
        }
        if (shutdown_watch_ && shutdown_watch_->owner.as_str() == owner &&
            (! shutdown_watch_->task.is_finished() || *shutdown_watch_->noticed->lock().unwrap())) return;

        auto noticed = ShutdownInbox::make(false);
        auto task = AbortOnDropHandle(runtime_.spawn(observe_shutdown(String::make(owner), noticed.clone(), wake_)));
        shutdown_watch_.insert(ShutdownWatch { String::make(owner), rstd::move(noticed), rstd::move(task) });
    }

    void schedule(Duration delay) {
        discovery_ = Some(
            AbortOnDropHandle(runtime_.spawn(discover(discovered_.clone(), port_, wake_, delay))));
    }

    void retry() {
        schedule(Duration::from_secs(retry_seconds_));
        retry_seconds_ = rstd::cmp::min(retry_seconds_ * u64(2), u64(15));
    }

public:
    DaemonConnection(RuntimeHandle runtime, Option<u16> port, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)),
          port_(port),
          wake_(wake),
          discovered_(DiscoveryInbox::make(None())) {
        schedule(Duration {});
    }

    auto ready_session() const -> const ControlSession* {
        return ready_ && session_ ? rstd::addressof(*session_) : nullptr;
    }

    auto generation() const -> u64 { return generation_; }
    auto ready_bus_owner() const -> ref<str> { return ready_ ? bus_owner_.as_str() : ref<str>{}; }
    auto take_shutdown_notice() -> bool {
        return shutdown_watch_ && rstd::exchange(*shutdown_watch_->noticed->lock().unwrap(), false);
    }

    void quit() {
        if (ready_bus_owner().is_empty() || quit_task_) return;
        quit_task_.insert(AbortOnDropHandle(runtime_.spawn(stop_daemon(bus_owner_.clone(), quit_result_.clone(), wake_))));
    }

    auto take_quit_error() -> Option<String> {
        auto reply = quit_result_->lock().unwrap()->take();
        if (!reply) return None();
        quit_task_ = None();
        if (reply->is_ok()) return None();
        return Some(rstd::move(*reply).unwrap_err());
    }

    auto drain() -> DaemonUpdate {
        auto status = discovered_->lock().unwrap()->take();
        if (status) {
            discovery_    = None();
            auto resolved = rstd::move(status).unwrap();
            if (resolved.is_err()) {
                auto       error        = rstd::move(resolved).unwrap_err();
                const auto incompatible = error.kind == DaemonDiscoveryError::VersionMissing ||
                                          error.kind == DaemonDiscoveryError::VersionMismatch;
                retry();
                return { .status = Some(DaemonView { .phase = incompatible ? DaemonPhase::Incompatible
                                                                           : DaemonPhase::Offline,
                                                     .message = rstd::move(error.message),
                                                     .daemon_version = rstd::move(error.daemon_version) }) };
            }
            auto session = ControlSession::start(
                runtime_.clone(), resolved->port, ControlSession::Wake::make([wake = wake_] {
                    (void)wake.request();
                }));
            if (session.is_err()) {
                retry();
                return { .status = Some(DaemonView { DaemonPhase::Offline,
                                                     rstd::move(session).unwrap_err() }) };
            }
            session_.insert(rstd::move(session).unwrap());
            bus_owner_ = rstd::move(resolved->owner);
            watch_shutdown(bus_owner_.as_str());
            daemon_version_ = rstd::move(resolved->version);
            ++generation_;
            return { .status = Some(DaemonView { .phase = DaemonPhase::Connecting,
                                                 .daemon_version = daemon_version_.clone() }) };
        }
        if (! session_) return {};
        auto update = session_->drain();
        if (update.phase == ControlPhase::Closed) {
            // ShuttingDown is emitted after the daemon closes its WebSocket server.
            ready_    = false;
            bus_owner_ = {};
            daemon_version_ = {};
            quit_task_ = None();
            quit_result_ = QuitInbox::make(None());
            retiring_ = Some(runtime_.spawn(retire(session_.take().unwrap())));
            retry();
            return { .status =
                         Some(DaemonView { DaemonPhase::Offline, rstd::move(update.failure) }) };
        }
        Option<DaemonView> result;
        for (const auto& event : update.events) {
            if (! event.o_payload || ! event.o_payload->is_status_sync()) continue;
            const auto& sync = *event.o_payload->as_status_sync();
            ready_ =
                sync.f_phase == i32(static_cast<int>(control::E_DaemonPhase::v_DAEMON_PHASE_READY));
            if (ready_) retry_seconds_ = u64(1);
            result = Some(DaemonView { .phase = ready_ ? DaemonPhase::Ready : DaemonPhase::Starting,
                                       .daemon_version = daemon_version_.clone(),
                                       .scanning     = sync.f_scan_in_progress,
                                       .active_tasks = sync.f_active_task_count,
                                       .paused       = sync.f_global_paused,
                                       .muted        = sync.f_global_muted,
                                       .stopped      = sync.f_global_stopped,
                                       .session_bus  = !bus_owner_.is_empty() });
        }
        return { rstd::move(result), rstd::move(update.events) };
    }

    auto close() -> coro<void> {
        if (auto watch = shutdown_watch_.take()) {
            watch->task.abort();
            (void)co_await rstd::move(watch->task);
        }
        if (auto task = quit_task_.take()) {
            task->abort();
            (void)co_await rstd::move(*task);
        }
        if (auto task = discovery_.take()) {
            task->abort();
            (void)co_await rstd::move(*task);
        }
        if (session_) {
            co_await session_->close();
            session_ = None();
        }
        if (auto task = retiring_.take()) (void)co_await rstd::move(*task);
    }
};
} // namespace waywallen::vui_ui
