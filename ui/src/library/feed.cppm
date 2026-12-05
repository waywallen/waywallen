export module waywallen.vui_ui:library.feed;
import :backend.transport;
import :library.filter_rules;
import :library.filter_settings;
import :library.model;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::JoinHandle;
using rstd::async::RuntimeHandle;
using rstd::collections::HashMap;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

namespace waywallen::vui_ui
{
namespace
{
constexpr u32 page_size { 48 };

auto list_request(u32 page, ref<str> query, const BrowserFilterSnapshot* filters)
    -> Option<control::M_Request> {
    using Key       = control::E_WallpaperSortKey;
    using Direction = control::E_SortDirection;
    using Payload   = control::M_Request::C_o_payload;

    auto value           = Box<control::M_WallpaperListRequest>::make();
    value->f_page        = page;
    value->f_page_size   = page_size;
    value->f_search_text = String::make(query);
    if (filters && ! filters->populate(*value)) return None();

    if (value->f_sorts.is_empty()) {
        auto sort         = Box<control::M_WallpaperSortRule>::make();
        sort->f_key       = i32(static_cast<int>(Key::v_WALLPAPER_SORT_KEY_NAME));
        sort->f_direction = i32(static_cast<int>(Direction::v_SORT_DIRECTION_ASC));
        value->f_sorts.push(rstd::move(sort));
    }

    control::M_Request request {};
    request.o_payload = Some(Payload::make_wallpaper_list(rstd::move(value)));
    return Some(rstd::move(request));
}

auto unchanged(const WallpaperRecord& row, const control::M_WallpaperEntry& entry) -> bool {
    return row.name.as_str() == entry.f_name.as_str() &&
           row.wp_type.as_str() == entry.f_wp_type.as_str() &&
           row.preview.as_str() == entry.f_preview.as_str() &&
           row.resource.as_str() == entry.f_resource.as_str() && row.width == entry.f_width &&
           row.height == entry.f_height && row.supports_item_remove == entry.f_supports_item_remove &&
           row.supports_item_unsubscribe == entry.f_supports_item_unsubscribe;
}
} // namespace

export class LibraryFeed {
    using Reply    = Result<control::M_Response, ControlError>;
    using Inbox    = Arc<Mutex<Option<Reply>>>;
    using Retired  = Arc<Mutex<bool>>;
    using RowIndex = HashMap<String, usize>;

    struct Active {
        Inbox                   inbox;
        AbortOnDropHandle<void> task;
        u32                     page;
    };

    struct Retiring {
        Retired                 done;
        AbortOnDropHandle<void> task;
    };

    struct EditedSearch {
        String                  query;
        Retired                 ready;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle                      runtime_;
    vui::FrameWaker                    wake_;
    const ControlSession*              session_ {};
    u64                                generation_ {};
    String                             query_;
    Option<BrowserFilterSnapshot::Ptr> filters_;
    u64                                filter_revision_ {};
    Option<EditedSearch>               edited_search_;
    Option<Active>                     active_;
    Option<Retiring>                   retiring_;
    Option<u32>                        queued_;
    Option<u32>                        failed_;
    u32                                next_page_ {};
    LibrarySnapshot                    view_;
    RowIndex                           index_ { RowIndex::make() };
    bool                               dirty_ { true };
    bool                               closed_ {};

    static auto fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply              = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto wait_retired(JoinHandle<void> task, Retired done, vui::FrameWaker wake)
        -> coro<void> {
        (void)co_await rstd::move(task);
        *done->lock().unwrap() = true;
        (void)wake.request();
    }

    static auto settle_search(Retired ready, vui::FrameWaker wake) -> coro<void> {
        co_await rstd::async::sleep(Duration::from_secs(u64(1)));
        *ready->lock().unwrap() = true;
        (void)wake.request();
    }

    void supersede() {
        queued_ = None();
        if (auto active = active_.take()) {
            // Await cancellation before admitting another exchange. The retired inbox is private.
            active->task.abort();
            auto done = Retired::make(false);
            auto task = runtime_.spawn(
                wait_retired(rstd::move(active->task).detach(), done.clone(), wake_));
            retiring_.insert(Retiring { rstd::move(done), AbortOnDropHandle(rstd::move(task)) });
        }
    }

    void schedule(u32 page) {
        queued_       = Some(page);
        failed_       = None();
        view_.loading = true;
        view_.error   = {};
        dirty_        = true;
        (void)wake_.request();
    }

    void reset() {
        supersede();
        failed_    = None();
        next_page_ = {};
        view_      = {};
        index_.clear();
        if (session_) {
            schedule(u32());
        } else {
            dirty_ = true;
            (void)wake_.request();
        }
    }

    void start_queued() {
        if (! session_ || retiring_ || active_ || ! queued_) return;
        const auto  page     = queued_.take().unwrap();
        auto        inbox    = Inbox::make(None());
        const auto* criteria = filters_ ? rstd::addressof(**filters_) : nullptr;
        auto        query    = list_request(page, query_.as_str(), criteria);
        if (! query) {
            view_.loading = false;
            view_.error   = "Couldn't apply the saved wallpaper filters."_Str;
            failed_       = Some(u32(page));
            dirty_        = true;
            return;
        }
        auto request = session_->request(rstd::move(query).unwrap());
        auto task    = runtime_.spawn(fetch(rstd::move(request), inbox.clone(), wake_));
        active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), page });
    }

    void accept(u32 page, control::M_WallpaperListResponse& list) {
        auto old_rows  = Vec<LibrarySnapshot::Row> {};
        auto old_index = RowIndex::make();
        if (page == u32()) {
            old_rows  = rstd::exchange(view_.rows, Vec<LibrarySnapshot::Row> {});
            old_index = rstd::exchange(index_, RowIndex::make());
        }
        for (auto& entry : list.f_wallpapers) {
            if (entry->f_id.is_empty() || index_.contains_key(entry->f_id)) continue;

            if (auto slot = old_index.get(entry->f_id);
                slot && unchanged(*old_rows[**slot], *entry)) {
                index_.insert(rstd::move(entry->f_id), view_.rows.len());
                view_.rows.push(old_rows[**slot].clone());
                continue;
            }

            index_.insert(entry->f_id.clone(), view_.rows.len());
            view_.rows.push(LibrarySnapshot::Row::make(take_wallpaper_record(*entry)));
        }

        view_.loaded = true;
        view_.total  = list.f_count;
        next_page_   = page + u32(1);
        // Use the server's page offsets even when duplicate ids were ignored locally.
        view_.has_more = ! list.f_wallpapers.is_empty() && view_.total != u32() &&
                         next_page_ <= (view_.total - u32(1)) / page_size;
    }

    void complete(u32 page, Reply reply) {
        view_.loading = false;
        dirty_        = true;
        if (reply.is_err()) {
            failed_     = Some(page);
            view_.error = rstd::move(reply).unwrap_err().message;
            if (view_.error.is_empty()) view_.error = "Could not load wallpapers"_Str;
            return;
        }
        accept(page, *reply->o_payload->as_wallpaper_list());
    }

public:
    LibraryFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    // The window thread updates the borrowed session before draining the feed.
    void activate(const ControlSession* session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation)) return;
        session_    = session;
        generation_ = generation;
        reset();
    }

    void set_filters(BrowserFilterSnapshot::Ptr filters) {
        if (closed_ || ! filters->loaded || (filters_ && (**filters_).matches_query(*filters)))
            return;
        filters_.insert(rstd::move(filters));
        ++filter_revision_;
        reset();
    }

    void clear_filters() {
        if (! filters_) return;
        filters_ = None();
        ++filter_revision_;
        reset();
    }

    void search(ref<str> query) {
        edited_search_ = None();
        query = query.trim();
        if (closed_ || query_.as_str() == query) return;
        query_ = String::make(query);
        ++filter_revision_;
        reset();
    }

    void search_edited(ref<str> query) {
        if (closed_) return;
        query = query.trim();
        if (query == query_.as_str()) {
            edited_search_ = None();
            return;
        }
        if (edited_search_ && edited_search_->query.as_str() == query) return;
        auto ready = Retired::make(false);
        auto task = runtime_.spawn(settle_search(ready.clone(), wake_));
        edited_search_.insert(
            EditedSearch { String::make(query), rstd::move(ready), AbortOnDropHandle(rstd::move(task)) });
    }

    void more() {
        if (! session_ || view_.loading || failed_ || ! view_.has_more) return;
        schedule(next_page_);
    }

    void refresh() {
        if (! session_ || view_.loading) return;
        schedule(failed_.unwrap_or(u32()));
    }

    auto drain() -> Option<LibrarySnapshot::Ptr> {
        if (closed_) return None();
        if (edited_search_ && *edited_search_->ready->lock().unwrap()) {
            auto query = rstd::move(edited_search_->query);
            search(query.as_str());
        }
        if (retiring_ && *retiring_->done->lock().unwrap()) retiring_ = None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                const auto page = active_->page;
                active_         = None();
                complete(page, rstd::move(reply).unwrap());
            }
        }
        start_queued();
        if (! rstd::exchange(dirty_, false)) return None();
        return Some(LibrarySnapshot::Ptr::make(LibrarySnapshot {
            .rows            = view_.rows.clone(),
            .total           = view_.total,
            .loaded          = view_.loaded,
            .loading         = view_.loading,
            .has_more        = view_.has_more,
            .filtered        = filters_ && ! (**filters_).rules.rules().is_empty(),
            .search_text     = query_.clone(),
            .filter_revision = filter_revision_,
            .error           = view_.error.clone(),
        }));
    }

    auto close() -> coro<void> {
        closed_  = true;
        session_ = nullptr;
        queued_  = None();
        if (auto edited = edited_search_.take()) {
            edited->task.abort();
            (void)co_await rstd::move(edited->task);
        }
        if (auto active = active_.take()) {
            active->task.abort();
            (void)co_await rstd::move(active->task);
        }
        if (auto retiring = retiring_.take()) (void)co_await rstd::move(retiring->task);
    }
};
} // namespace waywallen::vui_ui
