export module waywallen.vui_ui:discover.local_item;
import :backend.transport;
import :discover.model;
import :library.model;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export enum class LocalItemError { None,
                                   Offline,
                                   NotFound,
                                   Ambiguous,
                                   QueryFailed };

namespace {
using LocalResult = Result<LibrarySnapshot::Row, LocalItemError>;

auto lookup_request(ref<str> source_id, ref<str> external_id) -> control::M_Request {
    auto lookup = Box<control::M_RemoteWallpaperLookupRequest>::make();
    lookup->f_source_id = String::make(source_id);
    lookup->f_external_id = String::make(external_id);
    control::M_Request request {};
    request.o_payload =
        Some(control::M_Request::C_o_payload::make_remote_wallpaper_lookup(rstd::move(lookup)));
    return request;
}

auto resolve_local(coro<Result<control::M_Response, ControlError>> request) -> coro<LocalResult> {
    auto response = co_await rstd::move(request);
    if (response.is_err())
        co_return Err(LocalItemError::QueryFailed);
    auto &lookup = *response->o_payload->as_remote_wallpaper_lookup();
    if (lookup.f_ambiguous)
        co_return Err(LocalItemError::Ambiguous);
    if (!lookup.f_wallpaper || (*lookup.f_wallpaper)->f_id.is_empty())
        co_return Err(LocalItemError::NotFound);
    co_return Ok(LibrarySnapshot::Row::make(take_wallpaper_record(**lookup.f_wallpaper)));
}
} // namespace

export class LocalItemLookup {
    using Inbox = Arc<Mutex<Option<LocalResult>>>;
    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };
    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    Option<Pending> pending_;

    static auto run(coro<LocalResult> query, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto answer = co_await rstd::move(query);
        *inbox->lock().unwrap() = Some(rstd::move(answer));
        (void)wake.request();
    }

  public:
    LocalItemLookup(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void open(const ControlSession &session, DiscoverSnapshot::Row row, DiscoverSnapshot::Source source) {
        if (pending_ || row->source_id.as_str() != source->id.as_str() ||
            row->id.is_empty() || source->id.is_empty())
            return;
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(run(resolve_local(session.request(
                                           lookup_request(source->id.as_str(), row->id.as_str()))),
                                       inbox.clone(),
                                       wake_));
        pending_ = Some(Pending { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
    }

    void cancel() { pending_ = None(); }

    auto drain() -> Option<LocalResult> {
        if (!pending_)
            return None();
        auto result = pending_->inbox->lock().unwrap()->take();
        if (result)
            pending_ = None();
        return result;
    }
};
} // namespace waywallen::vui_ui
