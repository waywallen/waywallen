export module waywallen.vui_ui:playlists.feed;
export import :playlists.mode;
import :backend.transport;
import :library.model;
import :presentation.targets;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Instant;

namespace waywallen::vui_ui {
export enum class PlaylistPane { Closed,
                                 List,
                                 Hidden };
export enum class PlaylistNoticeKind {
    Created,
    Deleted,
    CreateFailed,
    DeleteFailed,
    PlaybackFailed,
    Unhidden,
    UnhideFailed
};
export struct PlaylistNotice {
    PlaylistNoticeKind kind;
    String error;
};

export struct PlaylistRow {
    using Ptr = Arc<PlaylistRow>;
    i64 id;
    String name;
    u32 count;
    bool smart;
};

export struct PlaylistTiming {
    u32 interval_secs, remaining_secs;
    Instant observed_at;

    auto operator==(const PlaylistTiming &) const -> bool = default;
    auto progress(Instant now) const -> float {
        if (interval_secs == u32())
            return 0;
        const auto elapsed = now > observed_at ? (now - observed_at).as_secs_f64() : 0.0;
        const auto left = rstd::cmp::max(0.0, remaining_secs.to_primitive() - elapsed);
        return static_cast<float>(rstd::cmp::max(0.0, 1.0 - left / interval_secs.to_primitive()));
    }
};

export struct PlaylistDisplay {
    u64 display;
    i64 active;
    String name, current_id;
    PlaylistMode mode;
    u32 position, count;
    u32 interval_secs, remaining_secs;
    Instant observed_at;
    bool waiting, waiting_for_video_end;
    String error;

    auto timed() const -> bool {
        return active > i64() && !waiting && !waiting_for_video_end && !current_id.is_empty() &&
               interval_secs > u32();
    }

    auto timing() const -> PlaylistTiming {
        return { timed() ? interval_secs : u32(), remaining_secs, observed_at };
    }

    auto progress(Instant now) const -> float { return timing().progress(now); }
};

export struct PlaylistSnapshot {
    using Ptr = Arc<PlaylistSnapshot>;
    using Rows = Arc<Vec<PlaylistRow::Ptr>>;
    using Displays = Arc<Vec<PlaylistDisplay>>;
    using HiddenRows = Arc<Vec<LibrarySnapshot::Row>>;

    PlaylistPane pane {};
    Rows playlists = Rows::make();
    Displays displays = Displays::make();
    HiddenRows hidden = HiddenRows::make();
    TargetSnapshot::Ptr targets = TargetSnapshot::Ptr::make();
    TargetSelection selection { .all = false };
    bool ready {}, list_loading {}, creating {}, deleting {}, playback_busy {};
    bool hidden_loaded {}, hidden_loading {}, hidden_has_more {};
    String hidden_error, unhide_id;

    auto has_active_playlists() const -> bool {
        for (const auto &status : *displays)
            if (status.active > i64())
                return true;
        return false;
    }

    auto find_display(u64 id) const -> const PlaylistDisplay * {
        for (const auto &status : *displays)
            if (status.display == id)
                return rstd::addressof(status);
        return nullptr;
    }

    auto find_playlist(i64 id) const -> const PlaylistRow * {
        for (const auto &row : *playlists)
            if (row->id == id)
                return rstd::addressof(*row);
        return nullptr;
    }

    auto display_name(const PlaylistDisplay &display) const -> ref<str> {
        if (!display.name.is_empty())
            return display.name.as_str();
        const auto *row = find_playlist(display.active);
        return row ? row->name.as_str() : ""_str;
    }

    auto plays_on(const PresentationTarget &target, i64 playlist) const -> bool {
        for (auto id : target.display_ids)
            if (const auto *status = find_display(id); status && status->active == playlist)
                return true;
        return false;
    }

    auto has_play_target() const -> bool {
        if (selection.all)
            return true;
        for (const auto &target : targets->targets)
            if (selection.contains(target.key.as_str()) && !target.display_ids.is_empty())
                return true;
        return false;
    }

    auto plays_on_selection(i64 playlist) const -> bool {
        bool any = false;
        for (const auto &target : targets->targets) {
            if (!selection.all && !selection.contains(target.key.as_str()))
                continue;
            for (auto id : target.display_ids) {
                const auto *status = find_display(id);
                if (!status || status->active != playlist)
                    return false;
                any = true;
            }
        }
        return any;
    }
};

namespace {
using Payload = control::M_Request::C_o_payload;
using Notice = PlaylistNoticeKind;
using Reply = Result<control::M_Response, ControlError>;
using Inbox = Arc<Mutex<Option<Reply>>>;
constexpr u32 hidden_limit(100);

struct Active {
    Inbox inbox;
    AbortOnDropHandle<void> task;
};

auto receive(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
    auto response = co_await rstd::move(request);
    *inbox->lock().unwrap() = Some(rstd::move(response));
    (void)wake.request();
}

auto poll(Option<Active> &active) -> Option<Reply> {
    if (!active)
        return None();
    auto result = active->inbox->lock().unwrap()->take();
    if (result)
        active = None();
    return result;
}

auto request_targets(const PlaylistSnapshot &state) -> Vec<Box<control::M_PresentationTarget>> {
    using Target = control::M_PresentationTarget::C_o_target;
    Vec<Box<control::M_PresentationTarget>> result;
    if (state.selection.all)
        return result;
    for (const auto &row : state.targets->targets) {
        if (!state.selection.contains(row.key.as_str()) || row.display_ids.is_empty())
            continue;
        auto target = Box<control::M_PresentationTarget>::make();
        target->o_target = Some(row.kind == TargetKind::Canvas
                                    ? Target::make_canvas_id(row.canvas_id.clone())
                                    : Target::make_display_id(*row.display_ids.first().unwrap()));
        result.push(rstd::move(target));
    }
    return result;
}
} // namespace

export class PlaylistFeed {
    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    bool dirty_ { true }, closed_ {}, refresh_list_ {}, wants_choices_ {}, refresh_hidden_ {}, wants_more_ {};
    u32 hidden_loading_page_ {}, hidden_next_page_ {};
    PlaylistSnapshot view_;
    Option<Active> list_, status_, mutation_, playback_, hidden_, unhide_;
    bool creating_ {};
    Vec<PlaylistNotice> notices_;

    void changed() {
        dirty_ = true;
        (void)wake_.request();
    }

    auto send(Payload payload) -> Active {
        control::M_Request request {};
        request.o_payload = Some(rstd::move(payload));
        auto inbox = Inbox::make(None());
        auto task =
            runtime_.spawn(receive(session_->request(rstd::move(request)), inbox.clone(), wake_));
        return { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) };
    }

    void request_status() {
        if (session_ && !status_)
            status_ = Some(
                send(Payload::make_playlist_status(Box<control::M_PlaylistStatusRequest>::make())));
    }

    void update_status(const auto &rows) {
        const auto now = Instant::now();
        Vec<PlaylistDisplay> next;
        for (const auto &row : rows) {
            next.push(PlaylistDisplay {
                .display = row->f_display_id,
                .active = row->f_active_id,
                .name = row->f_playlist_name.clone(),
                .current_id = row->f_current_id.clone(),
                .mode = playlist_mode_from_wire(row->f_mode),
                .position = row->f_position,
                .count = row->f_count,
                .interval_secs = row->f_interval_secs,
                .remaining_secs = row->f_remaining_secs,
                .observed_at = now,
                .waiting = row->f_waiting,
                .waiting_for_video_end = row->f_waiting_for_video_end,
                .error = row->f_error.clone(),
            });
            if (row->f_playlist_name.is_empty() && row->f_active_id > i64() && !list_ &&
                !view_.find_playlist(row->f_active_id))
                wants_choices_ = true;
        }
        view_.displays = PlaylistSnapshot::Displays::make(rstd::move(next));
        dirty_ = true;
    }

    void next_request() {
        if (!session_)
            return;
        if (!list_ && (wants_choices_ || (refresh_list_ && view_.pane == PlaylistPane::List))) {
            wants_choices_ = refresh_list_ = false;
            list_ = Some(
                send(Payload::make_playlist_list(Box<control::M_PlaylistListRequest>::make())));
            dirty_ = true;
        }
        if (view_.pane != PlaylistPane::Hidden || hidden_ || (!refresh_hidden_ && !wants_more_))
            return;
        hidden_loading_page_ = refresh_hidden_ ? u32() : hidden_next_page_;
        refresh_hidden_ = wants_more_ = false;
        view_.hidden_error.clear();
        auto request = Box<control::M_WallpaperListRequest>::make();
        request->f_page = hidden_loading_page_;
        request->f_page_size = hidden_limit;
        request->f_hidden_filter =
            i32(static_cast<int>(control::E_WallpaperHiddenFilter::v_WALLPAPER_HIDDEN_FILTER_ONLY));
        hidden_ = Some(send(Payload::make_wallpaper_list(rstd::move(request))));
        dirty_ = true;
    }

    void accept_hidden(control::M_WallpaperListResponse &response) {
        Vec<LibrarySnapshot::Row> next;
        auto known = rstd::collections::HashSet<String>::make();
        if (hidden_loading_page_ != u32())
            for (const auto &row : *view_.hidden) {
                (void)known.insert(row->id.clone());
                next.push(row.clone());
            }
        for (auto &entry : response.f_wallpapers) {
            if (entry->f_id.is_empty() || !known.insert(entry->f_id.clone()))
                continue;
            next.push(LibrarySnapshot::Row::make(take_wallpaper_record(*entry)));
        }
        view_.hidden = PlaylistSnapshot::HiddenRows::make(rstd::move(next));
        view_.hidden_loaded = true;
        hidden_next_page_ = hidden_loading_page_ + u32(1);
        view_.hidden_has_more = !response.f_wallpapers.is_empty() && response.f_count != u32() &&
                                hidden_next_page_ <= (response.f_count - u32(1)) / hidden_limit;
    }

  public:
    PlaylistFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void set_pane(PlaylistPane pane) {
        if (closed_ || pane == view_.pane)
            return;
        view_.pane = pane;
        if (pane != PlaylistPane::Hidden) {
            hidden_ = None();
            wants_more_ = false;
        }
        if (pane == PlaylistPane::List)
            refresh_list_ = true;
        if (pane == PlaylistPane::Hidden)
            refresh_hidden_ = true;
        changed();
    }

    void refresh_choices() {
        if (closed_ || !session_ || list_)
            return;
        wants_choices_ = true;
        changed();
    }

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        session_ = session;
        generation_ = generation;
        for (auto *active : { &list_, &status_, &mutation_, &playback_, &hidden_, &unhide_ })
            *active = None();
        view_.ready = session != nullptr;
        view_.playlists = PlaylistSnapshot::Rows::make();
        view_.displays = PlaylistSnapshot::Displays::make();
        view_.hidden = PlaylistSnapshot::HiddenRows::make();
        view_.hidden_loaded = view_.hidden_has_more = false;
        view_.unhide_id.clear();
        view_.hidden_error.clear();
        refresh_list_ = refresh_hidden_ = true;
        wants_choices_ = session != nullptr;
        wants_more_ = false;
        request_status();
        changed();
    }

    void set_targets(TargetSnapshot::Ptr targets) {
        view_.targets = rstd::move(targets);
        view_.selection = view_.selection.reconciled(*view_.targets);
        changed();
    }

    void choose_all() {
        if (!session_ || playback_ || view_.selection.all)
            return;
        view_.selection = TargetSelection {};
        changed();
    }

    void choose_target(ref<str> key) {
        if (!session_ || playback_)
            return;
        auto next = view_.selection.toggled(*view_.targets, key);
        if (next == view_.selection)
            return;
        view_.selection = rstd::move(next);
        changed();
    }

    void toggle(i64 id) {
        if (!session_ || playback_ || id <= i64() || !view_.has_play_target() ||
            view_.pane != PlaylistPane::List)
            return;
        auto targets = request_targets(view_);
        if (!view_.selection.all && targets.is_empty())
            return;
        if (view_.plays_on_selection(id)) {
            auto request = Box<control::M_PlaylistDeactivateRequest>::make();
            request->f_targets = rstd::move(targets);
            request->f_clear_auto_attach = view_.selection.all ? id : i64();
            playback_ = Some(send(Payload::make_playlist_deactivate(rstd::move(request))));
        } else {
            auto request = Box<control::M_PlaylistActivateRequest>::make();
            request->f_id = id;
            request->f_targets = rstd::move(targets);
            request->f_auto_attach = view_.selection.all;
            playback_ = Some(send(Payload::make_playlist_activate(rstd::move(request))));
        }
        changed();
    }

    void step(int delta) {
        if (!session_ || playback_ || (delta != -1 && delta != 1))
            return;
        auto request = Box<control::M_PlaybackStepRequest>::make();
        request->f_delta = i32(delta);
        playback_ = Some(send(Payload::make_playback_step(rstd::move(request))));
        changed();
    }

    void create(ref<str> name, u32 default_interval) {
        if (!session_ || mutation_ || view_.pane != PlaylistPane::List || name.is_empty())
            return;
        auto request = Box<control::M_PlaylistCreateRequest>::make();
        request->f_name = String::make(name);
        request->f_mode = playlist_mode_to_wire(PlaylistMode::Sequential);
        request->f_interval_secs = default_interval;
        request->f_synchronized_selection = true;
        creating_ = true;
        mutation_ = Some(send(Payload::make_playlist_create(rstd::move(request))));
        changed();
    }

    void remove(i64 id) {
        if (!session_ || mutation_ || id <= i64() || view_.pane != PlaylistPane::List)
            return;
        auto request = Box<control::M_PlaylistDeleteRequest>::make();
        request->f_id = id;
        creating_ = false;
        mutation_ = Some(send(Payload::make_playlist_delete(rstd::move(request))));
        changed();
    }

    void refresh_hidden() {
        if (view_.pane != PlaylistPane::Hidden)
            return;
        refresh_hidden_ = true;
        changed();
    }

    void more_hidden() {
        if (!session_ || hidden_ || !view_.hidden_error.is_empty() || !view_.hidden_has_more ||
            view_.pane != PlaylistPane::Hidden)
            return;
        wants_more_ = true;
        changed();
    }

    void unhide(ref<str> id) {
        if (!session_ || unhide_ || id.is_empty() || view_.pane != PlaylistPane::Hidden)
            return;
        auto request = Box<control::M_WallpaperHideRequest>::make();
        request->f_wallpaper_id = String::make(id);
        request->f_hidden = false;
        view_.unhide_id = String::make(id);
        unhide_ = Some(send(Payload::make_wallpaper_hide(rstd::move(request))));
        changed();
    }

    void event(const control::M_Event &event) {
        if (!session_ || !event.o_payload)
            return;
        const auto &payload = *event.o_payload;
        if (payload.is_playlist_changed()) {
            status_ = None();
            update_status(payload.as_playlist_changed()->f_displays);
            refresh_list_ = true;
        }
        if (payload.is_wallpaper_hidden_changed() || payload.is_wallpaper_sync_finished())
            refresh_hidden();
    }

    auto drain() -> Option<PlaylistSnapshot::Ptr> {
        if (closed_)
            return None();
        if (auto result = poll(list_)) {
            if (result->is_ok()) {
                Vec<PlaylistRow::Ptr> next;
                for (auto &row : (*result)->o_payload->as_playlist_list()->f_playlists) {
                    if (row->f_id <= i64())
                        continue;
                    const bool smart = row->f_source ? ((*row->f_source)->o_kind &&
                                                        (*row->f_source)->o_kind->is_smart())
                                                     : row->f_source_kind.as_str() == "smart"_str;
                    next.push(PlaylistRow::Ptr::make(PlaylistRow {
                        row->f_id,
                        rstd::move(row->f_name),
                        row->f_item_count,
                        smart }));
                }
                view_.playlists = PlaylistSnapshot::Rows::make(rstd::move(next));
            }
            dirty_ = true;
        }
        if (auto result = poll(status_); result && result->is_ok())
            update_status((*result)->o_payload->as_playlist_status()->f_displays);
        if (auto result = poll(mutation_)) {
            if (result->is_ok()) {
                notices_.push({ creating_ ? Notice::Created : Notice::Deleted, {} });
                refresh_list_ = true;
            } else
                notices_.push({ creating_ ? Notice::CreateFailed : Notice::DeleteFailed,
                                rstd::move(*result).unwrap_err().message });
            dirty_ = true;
        }
        if (auto result = poll(playback_)) {
            if (result->is_ok()) {
                if (!(*result)->o_payload->is_playback_step())
                    request_status();
            } else
                notices_.push({ Notice::PlaybackFailed, rstd::move(*result).unwrap_err().message });
            dirty_ = true;
        }
        if (auto result = poll(hidden_)) {
            if (result->is_ok())
                accept_hidden(*(*result)->o_payload->as_wallpaper_list());
            else
                view_.hidden_error = rstd::move(*result).unwrap_err().message;
            dirty_ = true;
        }
        if (auto result = poll(unhide_)) {
            if (result->is_ok()) {
                notices_.push({ Notice::Unhidden, {} });
                refresh_hidden_ = true;
            } else
                notices_.push({ Notice::UnhideFailed, rstd::move(*result).unwrap_err().message });
            view_.unhide_id.clear();
            dirty_ = true;
        }
        next_request();
        if (!rstd::exchange(dirty_, false))
            return None();
        return Some(PlaylistSnapshot::Ptr::make(
            PlaylistSnapshot { .pane = view_.pane,
                               .playlists = view_.playlists.clone(),
                               .displays = view_.displays.clone(),
                               .hidden = view_.hidden.clone(),
                               .targets = view_.targets.clone(),
                               .selection = { view_.selection.all, view_.selection.keys.clone() },
                               .ready = view_.ready,
                               .list_loading = bool(list_),
                               .creating = bool(mutation_) && creating_,
                               .deleting = bool(mutation_) && !creating_,
                               .playback_busy = bool(playback_),
                               .hidden_loaded = view_.hidden_loaded,
                               .hidden_loading = bool(hidden_),
                               .hidden_has_more = view_.hidden_has_more,
                               .hidden_error = view_.hidden_error.clone(),
                               .unhide_id = view_.unhide_id.clone() }));
    }

    auto take_notices() -> Vec<PlaylistNotice> {
        return rstd::exchange(notices_, Vec<PlaylistNotice> {});
    }

    void close() {
        closed_ = true;
        session_ = nullptr;
        for (auto *active : { &list_, &status_, &mutation_, &playback_, &hidden_, &unhide_ })
            *active = None();
    }
};
} // namespace waywallen::vui_ui
