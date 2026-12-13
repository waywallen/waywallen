export module waywallen.vui_ui:playlists.edit_feed;
export import :playlists.smart_selection;
import :backend.transport;
import :library.model;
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
using rstd::time::Duration;

namespace waywallen::vui_ui
{
export enum class PlaylistEditMode { Sequential, Shuffle, Random };

export struct PlaylistEditDraft {
    i64                            id, revision;
    String                         name;
    PlaylistEditMode               mode { PlaylistEditMode::Sequential };
    u32                            interval_secs;
    bool                           synchronized_selection { true };
    bool                           advance_on_video_end {};
    Vec<String>                    entry_ids;
    Option<PlaylistSmartSelection> smart;
};

export struct PlaylistEditContent {
    using Ptr = Arc<PlaylistEditContent>;
    PlaylistEditDraft         baseline;
    Vec<LibrarySnapshot::Row> rows;
    u32                       item_count;
    bool                      smart {};
};

export struct PlaylistEditNotice {
    bool   saved;
    String error;
};

export struct PlaylistPreview {
    using Rows  = Arc<Vec<LibrarySnapshot::Row>>;
    Rows   rows = Rows::make();
    u32    total;
    u64    revision;
    bool   loaded {}, loading {}, failed {}, has_more {};
    String error;

    auto clone() const -> PlaylistPreview {
        return { rows.clone(), total, revision, loaded, loading, failed, has_more, error.clone() };
    }
};

export struct PlaylistEditSnapshot {
    using Ptr = Arc<PlaylistEditSnapshot>;
    Option<PlaylistEditContent::Ptr> content;
    bool                             opened {}, loading {}, saving {}, failed {}, ready {};
    u64                              draft_generation;
    String                           error;
    PlaylistPreview                  preview;
};

namespace
{
using EditReply = Result<control::M_Response, ControlError>;
using Inbox     = Arc<Mutex<Option<EditReply>>>;
using Payload   = control::M_Request::C_o_payload;

struct Pending {
    Inbox                   inbox;
    AbortOnDropHandle<void> task;
};

auto receive(coro<EditReply> request, Inbox inbox, vui::FrameWaker wake, bool delay) -> coro<void> {
    if (delay) co_await rstd::async::sleep(Duration::from_millis(u64(120)));
    auto answer             = co_await rstd::move(request);
    *inbox->lock().unwrap() = Some(rstd::move(answer));
    (void)wake.request();
}

auto poll(Option<Pending>& pending) -> Option<EditReply> {
    if (! pending) return None();
    auto answer = pending->inbox->lock().unwrap()->take();
    if (answer) pending = None();
    return answer;
}

auto model_mode(i32 wire) -> PlaylistEditMode {
    using Mode      = control::E_PlaylistMode;
    const auto mode = control::known_E_PlaylistMode(wire);
    if (mode && *mode == Mode::v_SHUFFLE) return PlaylistEditMode::Shuffle;
    if (mode && *mode == Mode::v_RANDOM) return PlaylistEditMode::Random;
    return PlaylistEditMode::Sequential;
}

auto wire_mode(PlaylistEditMode mode) -> i32 {
    using Wire       = control::E_PlaylistMode;
    const auto value = mode == PlaylistEditMode::Shuffle  ? Wire::v_SHUFFLE
                       : mode == PlaylistEditMode::Random ? Wire::v_RANDOM
                                                          : Wire::v_SEQUENTIAL;
    return i32(static_cast<int>(value));
}

auto project(control::M_PlaylistSummary& playlist, control::M_PlaylistGetResponse& response)
    -> Result<PlaylistEditContent::Ptr, String> {
    Vec<LibrarySnapshot::Row>      rows;
    Option<PlaylistSmartSelection> selection;
    if (auto& source = playlist.f_source;
        source && (*source)->o_kind && (*source)->o_kind->is_smart()) {
        auto value = PlaylistSmartSelection::take(*(*source)->o_kind->as_smart());
        if (! value) return Err(rstd::move(value).unwrap_err());
        selection = Some(rstd::move(value).unwrap());
    } else {
        if (playlist.f_source_kind.as_str() == "smart"_str) return Err(String {});
        for (auto& entry : response.f_wallpapers) {
            if (entry->f_id.is_empty()) continue;
            rows.push(LibrarySnapshot::Row::make(take_wallpaper_record(*entry)));
        }
    }
    const bool smart = selection.is_some();
    return Ok(PlaylistEditContent::Ptr::make(PlaylistEditContent {
        .baseline   = { .id                     = playlist.f_id,
                        .revision               = playlist.f_revision,
                        .name                   = rstd::move(playlist.f_name),
                        .mode                   = model_mode(playlist.f_mode),
                        .interval_secs          = playlist.f_interval_secs,
                        .synchronized_selection = playlist.f_synchronized_selection,
                        .advance_on_video_end   = playlist.f_advance_on_video_end,
                        .entry_ids              = rstd::move(playlist.f_entry_ids),
                        .smart                  = rstd::move(selection) },
        .rows       = rstd::move(rows),
        .item_count = playlist.f_item_count,
        .smart      = smart }));
}

bool retained_order(slice<String> baseline, slice<String> draft) {
    usize i;
    for (const auto& id : baseline)
        if (i < draft.len() && id == draft[i]) ++i;
    return i == draft.len();
}
} // namespace

export class PlaylistEditFeed {
    RuntimeHandle                  runtime_;
    vui::FrameWaker                wake_;
    const ControlSession*          session_ {};
    u64                            session_generation_ {};
    i64                            id_ {};
    bool                           dirty_ { true }, closed_ {}, smart_ {}, creating_ {};
    PlaylistEditSnapshot           view_;
    Option<Pending>                read_, write_, preview_;
    Option<PlaylistSmartSelection> preview_selection_;
    u32                            preview_page_;
    Vec<PlaylistEditNotice>        notices_;

    void changed() {
        dirty_ = true;
        (void)wake_.request();
    }

    auto send(Payload payload, bool delay = false) -> Pending {
        control::M_Request request {};
        request.o_payload = Some(rstd::move(payload));
        auto inbox        = Inbox::make(None());
        auto task         = runtime_.spawn(
            receive(session_->request(rstd::move(request)), inbox.clone(), wake_, delay));
        return { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) };
    }

    void read() {
        if (! view_.opened || ! session_ || id_ <= i64() || read_ || creating_) return;
        auto request  = Box<control::M_PlaylistGetRequest>::make();
        request->f_id = id_;
        if (smart_) request->f_page_size = u32(1);
        view_.failed = false;
        view_.error.clear();
        read_ = Some(send(Payload::make_playlist_get(rstd::move(request))));
        changed();
    }

    void clear_preview() {
        preview_           = None();
        preview_page_      = u32();
        preview_selection_ = None();
        view_.preview      = {};
    }

    void load_preview(u32 page, bool debounce = false) {
        if (! session_ || ! preview_selection_) return;
        auto request = preview_selection_->preview(page);
        if (! request) return;
        preview_ = Some(send(Payload::make_wallpaper_list(rstd::move(request).unwrap()), debounce));
        preview_page_ = page;
        view_.preview.error.clear();
        view_.preview.failed  = false;
        view_.preview.loading = true;
        changed();
    }

    void accept_preview(EditReply result) {
        auto& view   = view_.preview;
        view.loading = false;
        if (! result) {
            view.failed = true;
            view.error  = rstd::move(result).unwrap_err().message;
            return;
        }
        auto& list = *result->o_payload->as_wallpaper_list();
        auto  rows = preview_page_ == u32() ? Vec<LibrarySnapshot::Row> {} : view.rows->clone();
        for (auto& item : list.f_wallpapers) {
            if (item->f_id.is_empty()) continue;
            rows.push(LibrarySnapshot::Row::make(take_wallpaper_record(*item)));
        }
        view.rows = PlaylistPreview::Rows::make(rstd::move(rows));
        ++view.revision;
        view.loaded = true;
        view.total  = list.f_count;
        view.has_more =
            ! list.f_wallpapers.is_empty() && (preview_page_ + u32(1)) * u32(50) < view.total;
    }

public:
    PlaylistEditFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession* session, u64 generation) {
        if (closed_ || (session_ == session && session_generation_ == generation)) return;
        session_            = session;
        session_generation_ = generation;
        read_               = None();
        write_              = None();
        if (creating_) {
            preview_              = None();
            view_.preview.loading = false;
            load_preview(u32());
        } else {
            view_.content = None();
            clear_preview();
        }
        view_.failed = false;
        view_.error.clear();
        read();
        changed();
    }

    void open(i64 id, bool smart = false) {
        if (closed_ || id <= i64() || (view_.opened && id == id_)) return;
        id_           = id;
        smart_        = smart;
        creating_     = false;
        read_         = None();
        write_        = None();
        view_.content = None();
        view_.opened  = true;
        clear_preview();
        view_.failed = false;
        view_.error.clear();
        read();
        changed();
    }

    void open_smart(ref<str> title) {
        if (closed_ || ! session_) return;
        close_page();
        smart_ = creating_ = view_.opened = true;
        view_.failed                      = false;
        view_.error.clear();
        PlaylistSmartSelection initial;
        view_.content = Some(PlaylistEditContent::Ptr::make(
            PlaylistEditContent { .baseline = { .name          = String::make(title),
                                                .interval_secs = u32(300),
                                                .smart         = Some(initial.clone()) },
                                  .smart    = true }));
        ++view_.draft_generation;
        preview(rstd::move(initial));
    }

    void close_page() {
        if (! view_.opened) return;
        id_    = i64();
        smart_ = creating_ = false;
        view_.opened       = false;
        view_.content      = None();
        read_              = None();
        write_             = None();
        clear_preview();
        changed();
    }

    void event(const control::M_Event& event) {
        if (! event.o_payload || ! view_.opened) return;
        const auto& payload = *event.o_payload;
        if (payload.is_playlist_changed() && ! view_.content && view_.failed) read();
        if (smart_ && (payload.is_wallpaper_sync_finished() ||
                       payload.is_wallpaper_hidden_changed() || payload.is_playlist_changed()))
            load_preview(u32(), true);
    }

    void preview(PlaylistSmartSelection selection) {
        if (! view_.opened || ! smart_ || ! selection.rules.valid() ||
            (preview_selection_ && *preview_selection_ == selection))
            return;
        preview_selection_ = Some(rstd::move(selection));
        load_preview(u32(), true);
    }

    void more() {
        if (! preview_ && view_.preview.loaded && view_.preview.has_more && ! view_.preview.failed)
            load_preview(preview_page_ + u32(1));
    }

    void save(PlaylistEditDraft draft) {
        if (! view_.opened || ! session_ || read_ || write_ || ! view_.content) return;
        const auto& before = **view_.content;
        if (draft.id != id_ || draft.revision != before.baseline.revision ||
            draft.smart.is_some() != before.smart)
            return;
        Option<Box<control::M_PlaylistSource>> source;
        if (draft.smart) {
            auto result = draft.smart->source();
            if (! result) return;
            source = Some(rstd::move(result).unwrap());
        } else if (! retained_order(before.baseline.entry_ids.as_slice(),
                                    draft.entry_ids.as_slice()))
            return;
        if (creating_) {
            auto request                      = Box<control::M_PlaylistCreateRequest>::make();
            request->f_name                   = rstd::move(draft.name);
            request->f_mode                   = wire_mode(draft.mode);
            request->f_interval_secs          = draft.interval_secs;
            request->f_synchronized_selection = draft.synchronized_selection;
            request->f_advance_on_video_end   = draft.advance_on_video_end;
            request->f_source                 = rstd::move(source);
            write_ = Some(send(Payload::make_playlist_create(rstd::move(request))));
            changed();
            return;
        }
        auto request                      = Box<control::M_PlaylistUpdateRequest>::make();
        request->f_id                     = draft.id;
        request->f_expected_revision      = draft.revision;
        request->f_name                   = rstd::move(draft.name);
        request->f_mode                   = wire_mode(draft.mode);
        request->f_interval_secs          = draft.interval_secs;
        request->f_synchronized_selection = draft.synchronized_selection;
        request->f_advance_on_video_end   = Some(bool(draft.advance_on_video_end));
        request->f_entry_ids              = rstd::move(draft.entry_ids);
        request->f_source                 = rstd::move(source);
        write_ = Some(send(Payload::make_playlist_update(rstd::move(request))));
        changed();
    }

    auto drain() -> Option<PlaylistEditSnapshot::Ptr> {
        if (closed_) return None();
        if (auto result = poll(read_)) {
            if (result->is_ok()) {
                auto& response = *(*result)->o_payload->as_playlist_get();
                if (response.f_playlist && (*response.f_playlist)->f_id == id_) {
                    auto value = project(**response.f_playlist, response);
                    if (value) {
                        view_.content = Some(rstd::move(value).unwrap());
                        smart_        = (*view_.content)->smart;
                        ++view_.draft_generation;
                        if (smart_)
                            preview((*view_.content)->baseline.smart->clone());
                        else
                            clear_preview();
                    } else {
                        view_.failed = true;
                        view_.error  = rstd::move(value).unwrap_err();
                    }
                } else
                    view_.failed = true;
            } else {
                view_.failed = true;
                view_.error  = rstd::move(*result).unwrap_err().message;
            }
            dirty_ = true;
        }
        if (auto result = poll(write_)) {
            if (result->is_ok()) {
                if (creating_) {
                    id_       = (*result)->o_payload->as_playlist_create()->f_id;
                    creating_ = false;
                }
                if (id_ > i64()) {
                    notices_.push({ true, {} });
                    read();
                }
            } else
                notices_.push({ false, rstd::move(*result).unwrap_err().message });
            dirty_ = true;
        }
        if (auto result = poll(preview_)) {
            accept_preview(rstd::move(result).unwrap());
            dirty_ = true;
        }
        if (! rstd::exchange(dirty_, false)) return None();
        return Some(PlaylistEditSnapshot::Ptr::make(
            PlaylistEditSnapshot { .content          = view_.content.clone(),
                                   .opened           = view_.opened,
                                   .loading          = bool(read_),
                                   .saving           = bool(write_),
                                   .failed           = view_.failed,
                                   .ready            = session_ != nullptr,
                                   .draft_generation = view_.draft_generation,
                                   .error            = view_.error.clone(),
                                   .preview          = view_.preview.clone() }));
    }

    auto take_notices() -> Vec<PlaylistEditNotice> {
        return rstd::exchange(notices_, Vec<PlaylistEditNotice> {});
    }

    void close() {
        close_page();
        closed_  = true;
        session_ = nullptr;
    }
};
} // namespace waywallen::vui_ui
