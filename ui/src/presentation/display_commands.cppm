export module waywallen.vui_ui:presentation.display_commands;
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

export namespace waywallen::vui_ui
{
enum class DisplayCommand
{
    Rename,
    Pause,
    Refresh,
};

struct DisplayCommandView {
    bool           busy {};
    u64            display_id {};
    DisplayCommand command { DisplayCommand::Refresh };
    String         error;
};

class DisplayCommands {
    using Reply = Result<empty, String>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    struct Pending {
        Inbox                   inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle         runtime_;
    vui::FrameWaker       wake_;
    const ControlSession* session_ {};
    u64                   generation_ {};
    String                bus_owner_;
    Option<Pending>       pending_;
    DisplayCommandView    view_;
    bool                  dirty_ {}, closed_ {};

    static auto confirm(coro<Result<control::M_Response, ControlError>> request,
                        DisplayCommand command, u64 display_id) -> coro<Reply> {
        auto reply = co_await rstd::move(request);
        if (reply.is_err()) {
            auto error = rstd::move(reply).unwrap_err().message;
            co_return Err(error.is_empty() ? "The daemon rejected the display command."_Str
                                           : rstd::move(error));
        }
        const auto& payload = *reply->o_payload;
        const auto& display = command == DisplayCommand::Rename
                                  ? payload.as_display_rename()->f_display
                                  : payload.as_display_pause_set()->f_display;
        // Replies confirm the target; only display events update its state.
        if (! display || (*display)->f_display_id != display_id)
            co_return Err("The daemon did not confirm the selected display."_Str);
        co_return Ok(empty {});
    }

    static auto deliver(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply              = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void publish(DisplayCommandView view) {
        view_  = rstd::move(view);
        dirty_ = true;
        (void)wake_.request();
    }

    auto can_start(DisplayCommand command, u64 display_id) -> bool {
        if (closed_ || pending_) return false;
        String error;
        if (! session_)
            error = "Wait for the daemon to reconnect."_Str;
        else if (command == DisplayCommand::Refresh && bus_owner_.is_empty())
            error = "Display refresh requires a connection discovered through the session bus."_Str;
        else if (command != DisplayCommand::Refresh && display_id == u64())
            error = "Select a connected display."_Str;
        if (error.is_empty()) return true;
        publish({ false, display_id, command, rstd::move(error) });
        return false;
    }

    void start(DisplayCommand command, u64 display_id, coro<Reply> request) {
        auto inbox = Inbox::make(None());
        // A retired request cannot publish into the next connection's inbox.
        auto task = runtime_.spawn(deliver(rstd::move(request), inbox.clone(), wake_));
        pending_.insert(Pending { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
        publish({ true, display_id, command });
    }

public:
    DisplayCommands(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession* session, u64 generation, ref<str> bus_owner) {
        if (closed_) return;
        if (! session) bus_owner = {};
        if (session_ == session && generation_ == generation && bus_owner_.as_str() == bus_owner)
            return;
        pending_    = None();
        session_    = session;
        generation_ = generation;
        bus_owner_  = String::make(bus_owner);
        publish({});
    }

    void rename(u64 display_id, String alias, bool clear) {
        constexpr auto command = DisplayCommand::Rename;
        if (! can_start(command, display_id)) return;
        auto body          = Box<control::M_DisplayRenameRequest>::make();
        body->f_display_id = display_id;
        if (!clear) body->f_alias = rstd::move(alias);
        body->f_clear      = clear;
        control::M_Request request;
        request.o_payload =
            Some(control::M_Request::C_o_payload::make_display_rename(rstd::move(body)));
        start(command,
              display_id,
              confirm(session_->request(rstd::move(request)), command, display_id));
    }

    void pause(u64 display_id, bool paused) {
        constexpr auto command = DisplayCommand::Pause;
        if (! can_start(command, display_id)) return;
        auto body          = Box<control::M_DisplayPauseSetRequest>::make();
        body->f_display_id = display_id;
        body->f_paused     = paused;
        control::M_Request request;
        request.o_payload =
            Some(control::M_Request::C_o_payload::make_display_pause_set(rstd::move(body)));
        start(command,
              display_id,
              confirm(session_->request(rstd::move(request)), command, display_id));
    }

    void refresh() {
        constexpr auto command = DisplayCommand::Refresh;
        if (! can_start(command, {})) return;
        start(command, {}, request_display_refresh(bus_owner_.clone()));
    }

    auto drain() -> Option<Arc<DisplayCommandView>> {
        if (closed_) return None();
        if (pending_) {
            auto reply = pending_->inbox->lock().unwrap()->take();
            if (reply) {
                pending_   = None();
                view_.busy = false;
                if (reply->is_err()) view_.error = rstd::move(*reply).unwrap_err();
                dirty_ = true;
            }
        }
        if (! rstd::exchange(dirty_, false)) return None();
        return Some(Arc<DisplayCommandView>::make(DisplayCommandView {
            view_.busy, view_.display_id, view_.command, view_.error.clone() }));
    }

    void close() {
        closed_    = true;
        session_   = nullptr;
        pending_   = None();
        bus_owner_ = {};
    }
};
} // namespace waywallen::vui_ui
