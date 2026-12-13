export module waywallen.vui_ui:library.scan;
import :backend.transport;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;

export namespace waywallen::vui_ui {
class LibraryScan {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    Inbox inbox_ = Inbox::make(None());
    Option<AbortOnDropHandle<void>> task_;
    u64 generation_ {};

    static auto receive(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto response = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(response));
        (void)wake.request();
    }

  public:
    LibraryScan(RuntimeHandle runtime, vui::FrameWaker wake) : runtime_(rstd::move(runtime)), wake_(wake) {}

    auto submit(const ControlSession *session, u64 generation) -> bool {
        if (!session || task_)
            return false;
        control::M_Request request;
        request.o_payload = Some(control::M_Request::C_o_payload::make_wallpaper_scan(
            Box<control::M_WallpaperScanRequest>::make()));
        generation_ = generation;
        task_ = Some(AbortOnDropHandle(runtime_.spawn(receive(session->request(rstd::move(request)),
                                                              inbox_.clone(),
                                                              wake_))));
        return true;
    }

    auto drain(const ControlSession *session, u64 generation) -> bool {
        if (!task_)
            return false;
        if (!session || generation != generation_) {
            task_ = None();
            inbox_ = Inbox::make(None());
            return false;
        }
        auto reply = inbox_->lock().unwrap()->take();
        if (!reply)
            return true;
        task_ = None();
        if (reply->is_err())
            rstd::io::eprintln("Could not request wallpaper scan: {}", reply->unwrap_err().message);
        return false;
    }

    auto close() -> coro<void> {
        if (auto task = task_.take()) {
            task->abort();
            (void)co_await rstd::move(task).unwrap();
        }
    }
};
}
