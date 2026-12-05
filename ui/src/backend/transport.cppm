export module waywallen.vui_ui:backend.transport;
import rstd;
import waywallen.control;
import ncrequest;
import lihttpto;
import lifetchto;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::Completion;
using rstd::async::CompletionHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::bytes::Bytes;
using rstd::collections::HashMap;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

export namespace waywallen::vui_ui
{
namespace control = p_waywallen::p_control::p_v1;

enum class ControlPhase
{
    Connecting,
    Online,
    Closed
};

struct ControlUpdate {
    ControlPhase          phase { ControlPhase::Connecting };
    String                failure;
    Vec<control::M_Event> events;
};

enum class ControlErrorKind
{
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
    String           message;
    i32              daemon_code {};
    i32              daemon_status {};
};

class ControlSession {
    struct State;
    Arc<State> state_;
    explicit ControlSession(Arc<State> state);

public:
    // Called from a worker; this must only wake event processing, not access the UI graph.
    using Wake = Box<dyn<Fn<void()>>>;
    static auto start(RuntimeHandle runtime, u16 port, Wake wake) -> Result<ControlSession, String>;
    ControlSession(ControlSession&&) noexcept           = default;
    auto operator=(ControlSession&&) -> ControlSession& = delete;
    ~ControlSession();

    auto drain() -> ControlUpdate;
    auto request(control::M_Request request, Duration timeout = Duration::from_secs(u64(10))) const
        -> coro<Result<control::M_Response, ControlError>>;
    auto close() -> coro<void>;
};
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui
{
namespace
{
namespace lf = lifetchto;
using Socket = ncrequest::WebSocketConnection;
using Reply  = Completion<control::M_Response, ControlError>;
using Sender = CompletionHandle<control::M_Response, ControlError>;

constexpr usize message_limit { 64 * 1024 * 1024 };
constexpr usize event_limit { 64 };
constexpr usize outstanding_limit { 128 };
constexpr usize send_limit { 16 * 1024 * 1024 };

auto closed_error() -> ControlError {
    return { ControlErrorKind::Closed, "Daemon connection closed"_Str };
}

auto connect_error(const ncrequest::WebSocketConnectFailure& failure) -> String {
    if (failure.transport) return rstd::format("{}", *failure.transport);
    if (failure.admission) return rstd::format("{}", *failure.admission);
    if (failure.handshake) return rstd::format("{}", *failure.handshake);
    if (failure.connection) return rstd::format("{}", *failure.connection);
    if (failure.upgrade && failure.upgrade->response)
        return rstd::format("Daemon rejected the WebSocket upgrade: HTTP {}",
                            failure.upgrade->response->status.value());
    return "Could not open the daemon WebSocket"_Str;
}
} // namespace

struct ControlSession::State {
    using Pending = HashMap<u64, Sender>;
    struct Fields {
        explicit Fields(Wake wake): wake(rstd::move(wake)) {}
        Wake                            wake;
        ControlPhase                    phase { ControlPhase::Connecting };
        String                          failure;
        Option<Arc<ncrequest::Session>> opening;
        Option<Arc<Socket>>             socket;
        Pending                         pending { Pending::make() };
        Vec<control::M_Event>           events;
        usize                           event_bytes {};
        u64                             next_id { 1 };
        bool                            retired {}, finished {};
    };

    Mutex<Fields> fields;
    lf::Event     event_space;
    lf::Event     completed;

    explicit State(Wake wake): fields(Fields(rstd::move(wake))) {}

    void stop_delivery(String reason, bool retire = false) const {
        auto pending = [&] {
            auto f = fields.lock().unwrap();
            if (retire) {
                f->retired = true;
                f->events.clear();
                f->event_bytes = usize();
            }
            if (f->phase != ControlPhase::Closed) {
                f->phase   = ControlPhase::Closed;
                f->failure = rstd::move(reason);
                if (! f->retired) (*f->wake)();
            }
            return rstd::exchange(f->pending, Pending::make());
        }();
        for (auto entries = rstd::move(pending).into_iter();;) {
            auto entry = entries.next();
            if (! entry) break;
            (void)entry->template get<1>().fail(closed_error());
        }
        event_space.notify();
    }

    void retire() const {
        stop_delivery({}, true);
        auto f = fields.lock().unwrap();
        if (f->socket) (void)(*f->socket)->request_close();
        if (f->opening) (*f->opening)->request_close();
    }

    auto push(control::M_Event event, usize bytes) const -> coro<bool> {
        for (;;) {
            auto space = event_space.listen();
            {
                auto f = fields.lock().unwrap();
                if (f->retired) co_return false;
                if (f->events.len() < event_limit && bytes <= message_limit - f->event_bytes) {
                    const auto wake = f->events.is_empty();
                    f->events.push(rstd::move(event));
                    f->event_bytes += bytes;
                    if (wake) (*f->wake)();
                    co_return true;
                }
            }
            co_await rstd::move(space);
        }
    }

    auto receive(const Socket& socket) const -> coro<String> {
        for (;;) {
            auto next    = socket.receive();
            auto message = co_await next.message();
            if (message.is_err()) {
                auto error = rstd::move(message).unwrap_err();
                if (error == ncrequest::WebSocketError::Closed) co_return String {};
                co_return rstd::format("{}", error);
            }
            if (message->kind == liwebsocketo::Kind::Pong) continue;
            if (message->kind != liwebsocketo::Kind::Binary)
                co_return "Expected a binary control frame"_Str;
            auto decoded = liproto::decode<control::M_ServerFrame>(message->data.as_slice());
            if (decoded.is_err()) co_return "Could not decode a daemon control frame"_Str;
            if (! decoded->o_kind) continue;
            auto& kind = *decoded->o_kind;
            if (kind.is_response()) {
                auto& response = *kind.as_response();
                auto  pending  = fields.lock().unwrap()->pending.remove(response.f_request_id);
                if (pending) (void)pending->complete(rstd::move(response));
            } else if (kind.is_event() && kind.as_event()->o_payload) {
                if (! (co_await push(rstd::move(*kind.as_event()), message->data.len())))
                    co_return String {};
            }
        }
    }

    auto run_socket(Arc<ncrequest::Session> session, lihttpto::Url url) const -> coro<String> {
        {
            auto f = fields.lock().unwrap();
            if (f->retired) co_return String {};
            f->opening = Some(session.clone());
        }
        ncrequest::WebSocketOptions options;
        options.limits.frame_bytes           = message_limit;
        options.limits.message_bytes         = message_limit;
        options.receive_messages             = event_limit;
        options.receive_bytes                = message_limit;
        options.send_messages                = outstanding_limit;
        options.send_bytes                   = send_limit;
        options.upgrade.duplex.total_timeout = Some(lf::http::TotalTimeout::disabled());
        auto opened =
            co_await Socket::connect(session.clone(), { rstd::move(url), {} }, {}, {}, options);
        if (opened.is_err()) {
            fields.lock().unwrap()->opening = None();
            co_return connect_error(opened.unwrap_err());
        }
        auto       socket = Arc<Socket>::make(rstd::move(opened).unwrap());
        const auto active = [&] {
            auto f     = fields.lock().unwrap();
            f->opening = None();
            if (f->retired) return false;
            f->socket = Some(socket.clone());
            f->phase  = ControlPhase::Online;
            (*f->wake)();
            return true;
        }();
        String failure;
        if (active) failure = co_await receive(*socket);
        stop_delivery(failure.clone());
        fields.lock().unwrap()->socket = None();
        (void)socket->request_close();
        (void)co_await socket->shutdown();
        co_return failure;
    }

    static auto run(Arc<State> self, RuntimeHandle runtime, lihttpto::Url url) -> coro<void> {
        lf::EngineOptions limits;
        limits.limits.bytes = usize(256 * 1024 * 1024);
        auto   made_engine  = lf::Engine::make(rstd::move(runtime), limits);
        String failure;
        if (made_engine.is_err()) {
            failure = rstd::format("{}", made_engine.unwrap_err());
        } else {
            auto                       engine = rstd::move(made_engine).unwrap();
            lf::http::TransportOptions transport;
            transport.proxy = lf::http::ProxyOptions::disabled();
            auto backend = lf::http::NativeBackend::make(engine.resources(), rstd::move(transport));
            if (backend.is_err()) {
                failure = rstd::format("{}", backend.unwrap_err());
            } else {
                auto session = ncrequest::Session::from_http_backend(
                    engine.handle(), lf::http::BackendBinding::Owned(backend->backend()));
                if (session.is_err()) {
                    failure = rstd::format("{}", session.unwrap_err());
                } else {
                    auto owner = rstd::move(session).unwrap();
                    failure    = co_await self->run_socket(owner.clone(), rstd::move(url));
                    (void)co_await owner->close();
                }
            }
            (void)co_await engine.close();
        }
        self->stop_delivery(rstd::move(failure));
        self->fields.lock().unwrap()->finished = true;
        self->completed.notify();
    }

    static auto exchange(Arc<State> self, control::M_Request request)
        -> coro<Result<control::M_Response, ControlError>> {
        if (! request.o_payload)
            co_return Err(
                ControlError { ControlErrorKind::InvalidRequest, "Empty control request"_Str });
        const auto expected = request.o_payload->tag();
        auto       pair     = Reply::make();
        if (pair.is_err())
            co_return Err(
                ControlError { ControlErrorKind::Transport, "Could not allocate reply state"_Str });
        auto [reply, sender] = rstd::move(pair).unwrap();
        Option<Arc<Socket>> socket;
        {
            auto f = self->fields.lock().unwrap();
            if (f->phase != ControlPhase::Online || ! f->socket) co_return Err(closed_error());
            if (f->pending.len() >= outstanding_limit)
                co_return Err(
                    ControlError { ControlErrorKind::QueueFull, "Too many pending requests"_Str });
            request.f_request_id = f->next_id++;
            f->pending.insert(request.f_request_id, rstd::move(sender));
            socket = Some((*f->socket).clone());
        }
        struct PendingGuard {
            const State& owner;
            u64    request_id;
            ~PendingGuard() { (void)owner.fields.lock().unwrap()->pending.remove(request_id); }
        } guard { *self, request.f_request_id };

        auto bytes = liproto::encode_to_vec(request, send_limit);
        if (bytes.is_err())
            co_return Err(ControlError { ControlErrorKind::InvalidRequest,
                                         "Could not encode the control request"_Str });
        auto queued = (*socket)->send(
            { liwebsocketo::Kind::Binary, Bytes::copy_from_slice(bytes->as_slice()) });
        if (queued.is_err())
            co_return Err(ControlError { ControlErrorKind::Transport,
                                         rstd::format("{}", queued.unwrap_err().error) });
        {
            auto write  = rstd::move(queued).unwrap();
            auto result = co_await write.written();
            if (result.is_err())
                co_return Err(ControlError { ControlErrorKind::Transport,
                                             rstd::format("{}", result.unwrap_err()) });
        }
        socket        = None();
        auto received = co_await rstd::move(reply);
        if (received.is_err()) {
            auto error = rstd::move(received).unwrap_err();
            co_return Err(error.is_failed() ? rstd::move(error).unwrap_failed() : closed_error());
        }
        auto response = rstd::move(received).unwrap();
        if (response.f_error_code != i32() || response.f_status != i32(1))
            co_return Err(ControlError { ControlErrorKind::Rejected,
                                         rstd::move(response.f_message),
                                         response.f_error_code,
                                         response.f_status });
        if (! response.o_payload ||
            static_cast<unsigned>(response.o_payload->tag()) != static_cast<unsigned>(expected))
            co_return Err(ControlError { ControlErrorKind::Protocol,
                                         "Unexpected control reply payload"_Str });
        co_return Ok(rstd::move(response));
    }

    static auto request(Arc<State> self, control::M_Request request, Duration timeout)
        -> coro<Result<control::M_Response, ControlError>> {
        if (! self) co_return Err(closed_error());
        if (timeout.is_zero())
            co_return Err(ControlError { ControlErrorKind::InvalidRequest,
                                         "Request timeout must be positive"_Str });
        auto result = co_await rstd::async::timeout(
            rstd::async::into_future(exchange(rstd::move(self), rstd::move(request))), timeout);
        if (result.is_err())
            co_return Err(
                ControlError { ControlErrorKind::TimedOut,
                               "Request timed out; changes may already have been applied"_Str });
        co_return rstd::move(*result);
    }

    static auto wait_closed(Arc<State> self) -> coro<void> {
        if (! self) co_return;
        for (;;) {
            auto done = self->completed.listen();
            if (self->fields.lock().unwrap()->finished) co_return;
            co_await rstd::move(done);
        }
    }
};

ControlSession::ControlSession(Arc<State> state): state_(rstd::move(state)) {}
ControlSession::~ControlSession() {
    if (state_) state_->retire();
}

auto ControlSession::start(RuntimeHandle runtime, u16 port, Wake wake)
    -> Result<ControlSession, String> {
    if (port == u16()) return Err("Invalid daemon port"_Str);
    auto url = lihttpto::Url::parse_http(rstd::format("http://127.0.0.1:{}/ws", port).as_str());
    if (url.is_err()) return Err("Invalid daemon WebSocket address"_Str);
    auto state = Arc<State>::make(rstd::move(wake));
    (void)runtime.spawn(State::run(state.clone(), runtime.clone(), rstd::move(url).unwrap()));
    return Ok(ControlSession(rstd::move(state)));
}

auto ControlSession::drain() -> ControlUpdate {
    auto update = [&] {
        auto f         = state_->fields.lock().unwrap();
        f->event_bytes = usize();
        return ControlUpdate { f->phase,
                               f->failure.clone(),
                               rstd::exchange(f->events, Vec<control::M_Event> {}) };
    }();
    if (! update.events.is_empty()) state_->event_space.notify();
    return update;
}

auto ControlSession::request(control::M_Request request, Duration timeout) const
    -> coro<Result<control::M_Response, ControlError>> {
    return State::request(state_.clone(), rstd::move(request), timeout);
}

auto ControlSession::close() -> coro<void> {
    if (state_) state_->retire();
    return State::wait_closed(state_.clone());
}
} // namespace waywallen::vui_ui
