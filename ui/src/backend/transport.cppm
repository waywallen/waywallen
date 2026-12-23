export module waywallen.vui_ui:backend.transport;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::time::Duration;

export namespace waywallen::vui_ui {
namespace control = p_waywallen::p_control::p_v1;

enum class ControlPhase {
    Connecting,
    Online,
    Closed
};

struct ControlUpdate {
    ControlPhase phase { ControlPhase::Connecting };
    String failure;
    Vec<control::M_Event> events;
};

enum class ControlErrorKind {
    Closed,
    InvalidRequest,
    QueueFull,
    TimedOut,
    Transport,
    Rejected,
    Protocol
};

struct ControlError {
    ControlErrorKind kind;
    String message;
    i32 daemon_code {};
    i32 daemon_status {};
};

class ControlSession {
    struct State;
    Arc<State> state_;
    explicit ControlSession(Arc<State> state);

  public:
    // Called from a worker; this must only wake event processing, not access the UI graph.
    using Wake = Box<dyn<Fn<void()>>>;
    static auto start(RuntimeHandle runtime, u16 port, Wake wake) -> Result<ControlSession, String>;
    ControlSession(ControlSession &&) noexcept;
    auto operator=(ControlSession &&) -> ControlSession & = delete;
    ~ControlSession();

    auto drain() -> ControlUpdate;
    auto request(control::M_Request request, Duration timeout = Duration::from_secs(u64(10))) const
        -> coro<Result<control::M_Response, ControlError>>;
    auto close() -> coro<void>;
};
} // namespace waywallen::vui_ui
