export module waywallen.vui_ui:presentation.now_playing;
import :backend.transport;
import :images.thumbnail_request;
import :library.model;
import :presentation.targets;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export struct NowPlayingSnapshot {
    using Ptr = Arc<NowPlayingSnapshot>;
    struct Item {
        LibrarySnapshot::Row wallpaper;
        String target_summary;
        bool resolved;
    };
    Vec<Item> items;

    auto find(ref<str> id) const -> const Item * {
        for (const auto &item : items)
            if (item.wallpaper->id.as_str() == id)
                return rstd::addressof(item);
        return nullptr;
    }
};

export class NowPlayingFeed {
    using Row = LibrarySnapshot::Row;
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    TargetSnapshot::Ptr targets_ = TargetSnapshot::Ptr::make();
    LibrarySnapshot::Ptr library_ = LibrarySnapshot::Ptr::make();
    NowPlayingSnapshot::Ptr published_ = NowPlayingSnapshot::Ptr::make();
    Option<Pending> pending_;
    bool dirty_ {}, lookup_ {};

    static auto receive(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void lookup(Vec<String> ids) {
        auto query = Box<control::M_WallpaperLookupRequest>::make();
        query->f_wallpaper_ids = rstd::move(ids);
        control::M_Request request;
        request.o_payload = Some(control::M_Request::C_o_payload::make_wallpaper_lookup(rstd::move(query)));
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(receive(session_->request(rstd::move(request)), inbox.clone(), wake_));
        pending_ = Some(Pending { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
    }

    static auto find(const Vec<Row> &rows, ref<str> id) -> Option<Row> {
        for (const auto &row : rows)
            if (row->id.as_str() == id)
                return Some(row.clone());
        return None();
    }

  public:
    NowPlayingFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (session_ == session && generation_ == generation)
            return;
        if (generation_ != generation || !session) {
            targets_ = TargetSnapshot::Ptr::make();
            library_ = LibrarySnapshot::Ptr::make();
        }
        session_ = session;
        generation_ = generation;
        published_ = NowPlayingSnapshot::Ptr::make();
        pending_ = None();
        dirty_ = lookup_ = true;
    }

    void set_targets(TargetSnapshot::Ptr targets) {
        const auto &rows = targets->presentations;
        bool changed = rows.len() != targets_->presentations.len();
        for (usize i; !changed && i < rows.len(); ++i)
            changed = rows[i].wallpaper_id != targets_->presentations[i].wallpaper_id;
        if (changed) {
            pending_ = None();
            lookup_ = true;
        }
        targets_ = rstd::move(targets);
        dirty_ = true;
    }

    void set_library(LibrarySnapshot::Ptr library) {
        library_ = rstd::move(library);
        dirty_ = !targets_->presentations.is_empty() || dirty_;
    }

    auto drain() -> Option<NowPlayingSnapshot::Ptr> {
        Vec<Row> fetched;
        if (pending_) {
            if (auto reply = pending_->inbox->lock().unwrap()->take()) {
                pending_ = None();
                if (reply->is_ok()) {
                    for (auto &entry : (*reply)->o_payload->as_wallpaper_lookup()->f_wallpapers)
                        fetched.push(Row::make(take_wallpaper_record(*entry)));
                    dirty_ = true;
                }
            }
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        NowPlayingSnapshot next;
        Vec<String> missing;
        if (session_) {
            for (const auto &presentation : targets_->presentations) {
                const auto id = presentation.wallpaper_id.as_str();
                auto row = find(library_->rows, id);
                if (!row)
                    row = find(fetched, id);
                const auto *previous = published_->find(id);
                const bool resolved = row || (previous && previous->resolved);
                if (!row && previous)
                    row = Some(previous->wallpaper.clone());
                if (!row)
                    row = Some(Row::make(WallpaperRecord { .id = String::make(id),
                                                           .preview_request = ThumbnailRequest::from_sources({}, {}, 0) }));
                if (!resolved)
                    missing.push(String::make(id));
                next.items.push({ rstd::move(row).unwrap(), targets_->target_summary(presentation), resolved });
            }
        }
        if (missing.is_empty())
            pending_ = None();
        else if (lookup_)
            lookup(rstd::move(missing));
        lookup_ = false;
        published_ = NowPlayingSnapshot::Ptr::make(rstd::move(next));
        return Some(published_.clone());
    }

    void close() { pending_ = None(); }
};
} // namespace waywallen::vui_ui
