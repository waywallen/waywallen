export module waywallen.vui_ui:presentation.apply;
import :backend.renderer_plugins;
import :backend.transport;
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
enum class ApplyPhase
{
    Idle,
    Pending,
    Applied,
    Deferred,
    Failed,
    Unknown
};

struct ApplyIntent {
    String                       wallpaper_id;
    bool                         all {};
    bool                         portal {};
    Vec<String>                  target_keys;
    String                       renderer_name;
    String                       wallpaper_type;
    RendererPluginsSnapshot::Ptr renderer_plugins;
};

auto selected_apply_renderer(const RendererPluginsSnapshot& plugins, ref<str> type, ref<str> pick)
    -> ref<str> {
    const auto candidates = plugins.candidates(type);
    if (candidates.len() < usize(2)) return {};
    if (const auto* selected = plugins.find(type, pick)) return selected->name.as_str();
    return candidates[usize()].name.as_str();
}

auto portal_apply_request(ref<str> wallpaper_id) -> control::M_Request {
    auto body            = Box<control::M_WallpaperApplyViaPortalRequest>::make();
    body->f_wallpaper_id = String::make(wallpaper_id);
    control::M_Request request;
    request.o_payload =
        Some(control::M_Request::C_o_payload::make_wallpaper_apply_via_portal(rstd::move(body)));
    return request;
}

struct StoppedPlaylist {
    i64      id;
    String   name;
    Vec<u64> display_ids;
    bool     all_displays {};

    auto clone() const -> StoppedPlaylist {
        return { id, name.clone(), display_ids.clone(), all_displays };
    }

    bool operator==(const StoppedPlaylist& other) const {
        if (id != other.id || name != other.name || all_displays != other.all_displays ||
            display_ids.len() != other.display_ids.len())
            return false;
        for (usize i; i < display_ids.len(); ++i)
            if (display_ids[i] != other.display_ids[i]) return false;
        return true;
    }
};

struct ApplyView {
    String               wallpaper_id;
    ApplyPhase           phase { ApplyPhase::Idle };
    String               error;
    bool                 portal {};
    Vec<StoppedPlaylist> stopped_playlists;
    String               renderer_id;
    String               portal_uri;

    bool operator==(const ApplyView& other) const {
        if (wallpaper_id != other.wallpaper_id || phase != other.phase || error != other.error ||
            portal != other.portal || renderer_id != other.renderer_id ||
            portal_uri != other.portal_uri ||
            stopped_playlists.len() != other.stopped_playlists.len())
            return false;
        for (usize i; i < stopped_playlists.len(); ++i)
            if (stopped_playlists[i] != other.stopped_playlists[i]) return false;
        return true;
    }
};

class ApplyFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;

    RuntimeHandle                   runtime_;
    vui::FrameWaker                 wake_;
    Inbox                           inbox_ { Inbox::make(None()) };
    Option<AbortOnDropHandle<void>> pending_;
    ApplyView                       view_;
    bool                            dirty_ {};

    static auto send(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply              = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void publish(ApplyView view) {
        view_  = rstd::move(view);
        dirty_ = true;
        (void)wake_.request();
    }

public:
    ApplyFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void reject(ref<str> wallpaper_id, String reason, bool portal = false) {
        if (! pending_)
            publish({ .wallpaper_id = String::make(wallpaper_id),
                      .phase        = ApplyPhase::Failed,
                      .error        = rstd::move(reason),
                      .portal       = portal });
    }

    void submit(const ControlSession* session, ref<str> wallpaper_id, control::M_Request request) {
        if (pending_) return;
        const bool portal = request.o_payload && request.o_payload->is_wallpaper_apply_via_portal();
        auto       requested_id = [&]() -> ref<str> {
            if (portal)
                return request.o_payload->as_wallpaper_apply_via_portal()->f_wallpaper_id.as_str();
            if (request.o_payload && request.o_payload->is_wallpaper_apply()) {
                const auto& selector = request.o_payload->as_wallpaper_apply()->o_wallpaper;
                if (selector && selector->is_wallpaper_id())
                    return selector->as_wallpaper_id().as_str();
            }
            return {};
        }();
        if (wallpaper_id->is_empty() || requested_id != wallpaper_id) {
            reject(wallpaper_id,
                   "The apply request does not identify the selected wallpaper."_Str,
                   portal);
            return;
        }
        if (! session) {
            reject(wallpaper_id, "Wait for the daemon to reconnect."_Str, portal);
            return;
        }
        publish({ .wallpaper_id = String::make(wallpaper_id),
                  .phase        = ApplyPhase::Pending,
                  .portal       = portal });
        // The daemon waits for the renderer's first frame, which can exceed the read-query
        // deadline.
        pending_.insert(AbortOnDropHandle(
            runtime_.spawn(send(session->request(rstd::move(request), Duration::from_secs(u64(35))),
                                inbox_.clone(),
                                wake_))));
    }

    auto drain() -> Option<ApplyView> {
        if (auto result = inbox_->lock().unwrap()->take()) {
            pending_   = None();
            auto reply = rstd::move(result).unwrap();
            if (reply.is_err()) {
                auto       error     = rstd::move(reply).unwrap_err();
                const bool uncertain = error.kind == ControlErrorKind::TimedOut ||
                                       error.kind == ControlErrorKind::Closed ||
                                       error.kind == ControlErrorKind::Transport ||
                                       error.kind == ControlErrorKind::Protocol;
                view_.phase          = uncertain ? ApplyPhase::Unknown : ApplyPhase::Failed;
                view_.error          = rstd::move(error.message);
            } else {
                auto& payload = reply->o_payload;
                if (view_.portal && payload && payload->is_wallpaper_apply_via_portal() &&
                    payload->as_wallpaper_apply_via_portal()->f_wallpaper_id ==
                        view_.wallpaper_id) {
                    view_.phase      = ApplyPhase::Applied;
                    view_.portal_uri = rstd::move(payload->as_wallpaper_apply_via_portal()->f_uri);
                } else if (! view_.portal && payload && payload->is_wallpaper_apply() &&
                           payload->as_wallpaper_apply()->f_wallpaper_id == view_.wallpaper_id) {
                    auto& applied = *payload->as_wallpaper_apply();
                    view_.phase   = applied.f_deferred ? ApplyPhase::Deferred : ApplyPhase::Applied;
                    view_.renderer_id = rstd::move(applied.f_renderer_id);
                    for (auto& row : applied.f_stopped_playlists) {
                        view_.stopped_playlists.push(
                            { .id           = row->f_playlist_id,
                              .name         = rstd::move(row->f_playlist_name),
                              .display_ids  = rstd::move(row->f_display_ids),
                              .all_displays = row->f_all_displays });
                    }
                } else {
                    view_.phase = ApplyPhase::Unknown;
                    view_.error = "The daemon did not confirm the selected wallpaper."_Str;
                }
            }
            dirty_ = true;
        }
        if (! rstd::exchange(dirty_, false)) return None();
        ApplyView update { .wallpaper_id = view_.wallpaper_id.clone(),
                           .phase        = view_.phase,
                           .error        = view_.error.clone(),
                           .portal       = view_.portal,
                           .renderer_id  = view_.renderer_id.clone(),
                           .portal_uri   = view_.portal_uri.clone() };
        for (const auto& playlist : view_.stopped_playlists)
            update.stopped_playlists.push(playlist.clone());
        return Some(rstd::move(update));
    }

    auto close() -> coro<void> {
        if (auto task = pending_.take()) {
            task->abort();
            (void)co_await rstd::move(*task);
        }
    }
};
} // namespace waywallen::vui_ui
