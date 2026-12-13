export module waywallen.vui_ui:library.selection;
import :backend.transport;
import :library.model;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export enum class LibrarySelectionOwner { None,
                                          Batch,
                                          Playlist };
export enum class LibrarySelectionPanel { Actions,
                                          Create,
                                          Add };
export enum class LibraryPickGesture { Primary,
                                       Enter,
                                       Toggle,
                                       Range };
export enum class LibrarySelectionNoticeKind {
    Hidden,
    Unhidden,
    Removed,
    PartlyRemoved,
    Created,
    Added,
    PlaylistApplied,
    HideFailed,
    RemoveFailed,
    CreateFailed,
    AddFailed,
    ApplyFailed,
    PlaylistLoadFailed
};

export struct LibrarySelectionNotice {
    LibrarySelectionNoticeKind kind;
    u32 count;
    String error;
    u32 failed {};
};

export struct LibrarySelectionSnapshot {
    using Ptr = Arc<LibrarySelectionSnapshot>;
    using Ids = Arc<HashSet<String>>;
    Ids ids = Ids::make(HashSet<String>::make());
    LibrarySelectionOwner owner {};
    LibrarySelectionPanel panel {};
    u32 count;
    RemovalCounts removals;
    u64 serial {};
    bool all_hidden {}, ready {}, busy {};

    bool active() const { return owner != LibrarySelectionOwner::None; }
    bool selected(ref<str> id) const { return ids->contains(id); }
};

namespace {
using Owner = LibrarySelectionOwner;
using Panel = LibrarySelectionPanel;
using Gesture = LibraryPickGesture;
using Notice = LibrarySelectionNoticeKind;
using SelectionReply = Result<control::M_Response, ControlError>;
using SelectionInbox = Arc<Mutex<Option<SelectionReply>>>;
using Payload = control::M_Request::C_o_payload;

enum class Work { OpenPlaylist,
                  ReadForAdd,
                  Hide,
                  Unhide,
                  Remove,
                  Create,
                  Add,
                  Apply };

struct Active {
    SelectionInbox inbox;
    AbortOnDropHandle<void> task;
    Work kind;
    i64 playlist;
};

auto receive_selection(coro<SelectionReply> request, SelectionInbox inbox, vui::FrameWaker wake) -> coro<void> {
    auto answer = co_await rstd::move(request);
    *inbox->lock().unwrap() = Some(rstd::move(answer));
    (void)wake.request();
}

bool curated(const control::M_PlaylistSummary &playlist) {
    if (playlist.f_source && (*playlist.f_source)->o_kind)
        return (*playlist.f_source)->o_kind->is_curated();
    return playlist.f_source_kind.as_str() != "smart"_str;
}
}

export class LibrarySelectionFeed {
    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, serial_ {};
    bool closed_ {}, dirty_ { true };
    LibrarySnapshot::Ptr library_ = LibrarySnapshot::Ptr::make();
    Vec<String> selected_, initial_;
    HashSet<String> set_ = HashSet<String>::make();
    HashMap<String, LibrarySnapshot::Row> metadata_ = HashMap<String, LibrarySnapshot::Row>::make();
    String anchor_;
    Owner owner_ {};
    Panel panel_ {};
    i64 playlist_id_ {}, revision_ {};
    Option<Active> active_;
    Vec<LibrarySelectionNotice> notices_;

    void changed() {
        dirty_ = true;
        (void)wake_.request();
    }

    void send(Payload payload, Work kind, i64 playlist = {}) {
        control::M_Request request {};
        request.o_payload = Some(rstd::move(payload));
        auto inbox = SelectionInbox::make(None());
        auto task = runtime_.spawn(receive_selection(session_->request(rstd::move(request)), inbox.clone(), wake_));
        active_ = Some(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), kind, playlist });
        changed();
    }

    void read_playlist(i64 id, Work kind) {
        auto request = Box<control::M_PlaylistGetRequest>::make();
        request->f_id = id;
        request->f_page_size = u32(1);
        send(Payload::make_playlist_get(rstd::move(request)), kind, id);
    }

    void set_items(Vec<String> ids, i64 playlist, i64 revision, Work kind) {
        auto request = Box<control::M_PlaylistSetItemsRequest>::make();
        request->f_id = playlist;
        request->f_entry_ids = rstd::move(ids);
        request->f_expected_revision = revision;
        send(Payload::make_playlist_set_items(rstd::move(request)), kind);
    }

    void clear() {
        owner_ = Owner::None;
        panel_ = Panel::Actions;
        playlist_id_ = revision_ = i64();
        selected_.clear();
        set_.clear();
        metadata_.clear();
        initial_.clear();
        changed();
    }

    void select(LibrarySnapshot::Row row) {
        if (!set_.insert(row->id.clone()))
            return;
        selected_.push(row->id.clone());
        (void)metadata_.insert(row->id.clone(), rstd::move(row));
    }

    void toggle(LibrarySnapshot::Row row) {
        if (!set_.remove(row->id.as_str())) {
            select(rstd::move(row));
            return;
        }
        for (usize i; i < selected_.len(); ++i)
            if (selected_[i] == row->id) {
                (void)selected_.remove(i);
                break;
            }
        (void)metadata_.remove(row->id.as_str());
    }

    auto writable() const -> bool { return session_ && !active_ && owner_ != Owner::None; }

    auto ordered() const -> Vec<String> {
        Vec<String> result;
        auto seen = HashSet<String>::make();
        for (const auto &id : initial_)
            if (set_.contains(id) && seen.insert(id.clone()))
                result.push(id.clone());
        for (const auto &id : selected_)
            if (seen.insert(id.clone()))
                result.push(id.clone());
        return result;
    }

    auto removable(Vec<String> *ids = nullptr) const -> RemovalCounts {
        RemovalCounts counts;
        for (const auto &id : selected_) {
            auto row = metadata_.get(id);
            if (!row || (**row)->removal == WallpaperRemoval::None)
                continue;
            counts.add((**row)->removal);
            if (ids)
                ids->push(id.clone());
        }
        return counts;
    }

    auto all_hidden() const -> bool {
        if (selected_.is_empty())
            return false;
        for (const auto &id : selected_) {
            auto source = metadata_.get(id);
            if (!source || !(**source)->hidden)
                return false;
        }
        return true;
    }

    void notice(Notice kind, u32 count = {}, String error = {}) {
        notices_.push({ kind, count, rstd::move(error) });
    }

    void failure(Work kind, String error) {
        switch (kind) {
        case Work::OpenPlaylist:
            notice(Notice::PlaylistLoadFailed, {}, rstd::move(error));
            clear();
            break;
        case Work::ReadForAdd:
        case Work::Add:
            notice(Notice::AddFailed, {}, rstd::move(error));
            break;
        case Work::Hide:
        case Work::Unhide:
            notice(Notice::HideFailed, {}, rstd::move(error));
            break;
        case Work::Remove:
            notice(Notice::RemoveFailed, {}, rstd::move(error));
            break;
        case Work::Create:
            notice(Notice::CreateFailed, {}, rstd::move(error));
            break;
        case Work::Apply:
            notice(Notice::ApplyFailed, {}, rstd::move(error));
            break;
        }
    }

    void done(Work kind, i64 requested, SelectionReply reply) {
        if (reply.is_err()) {
            failure(kind, rstd::move(reply).unwrap_err().message);
            return;
        }
        const auto &payload = *reply->o_payload;
        switch (kind) {
        case Work::OpenPlaylist:
        case Work::ReadForAdd: {
            const auto &playlist = payload.as_playlist_get()->f_playlist;
            if (!playlist || (*playlist)->f_id != requested || !curated(**playlist)) {
                failure(kind, {});
                return;
            }
            const auto &summary = **playlist;
            if (kind == Work::ReadForAdd) {
                auto entries = summary.f_entry_ids.clone();
                auto seen = HashSet<String>::make();
                for (const auto &id : entries)
                    (void)seen.insert(id.clone());
                for (const auto &id : selected_)
                    if (seen.insert(id.clone()))
                        entries.push(id.clone());
                set_items(rstd::move(entries), requested, summary.f_revision, Work::Add);
            } else {
                playlist_id_ = requested;
                revision_ = summary.f_revision;
                for (const auto &id : summary.f_entry_ids) {
                    if (id.is_empty() || !set_.insert(id.clone()))
                        continue;
                    initial_.push(id.clone());
                    selected_.push(id.clone());
                }
                break;
            }
            return;
        }
        case Work::Hide:
        case Work::Unhide:
            notice(kind == Work::Hide ? Notice::Hidden : Notice::Unhidden,
                   payload.as_wallpaper_hide()->f_updated_count);
            clear();
            break;
        case Work::Remove: {
            const auto &result = *payload.as_wallpaper_remove();
            if (result.f_failed_count != u32())
                notices_.push({ Notice::PartlyRemoved, result.f_removed_count, {}, result.f_failed_count });
            else
                notice(Notice::Removed, result.f_removed_count);
            clear();
            break;
        }
        case Work::Create:
            notice(Notice::Created);
            clear();
            break;
        case Work::Add:
            notice(Notice::Added);
            clear();
            break;
        case Work::Apply:
            notice(Notice::PlaylistApplied);
            clear();
            break;
        }
    }

  public:
    LibrarySelectionFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        if (active_)
            failure(active_->kind, {});
        session_ = session;
        generation_ = generation;
        active_ = None();
        clear();
    }

    void set_library(LibrarySnapshot::Ptr library) {
        library_ = rstd::move(library);
        if (owner_ != Owner::Batch || selected_.is_empty())
            return;
        for (const auto &row : library_->rows)
            if (set_.contains(row->id))
                (void)metadata_.insert(row->id.clone(), row.clone());
        changed();
    }

    void begin_playlist(i64 id) {
        if (!session_ || active_ || id <= i64())
            return;
        clear();
        owner_ = Owner::Playlist;
        anchor_.clear();
        read_playlist(id, Work::OpenPlaylist);
    }

    void press(LibrarySnapshot::Row row, LibraryPickGesture gesture) {
        if (!session_ || active_ || !row || row->id.is_empty())
            return;
        if (gesture == Gesture::Primary && owner_ == Owner::None) {
            anchor_ = row->id.clone();
            return;
        }
        if (gesture == Gesture::Enter && owner_ != Owner::Batch) {
            clear();
            owner_ = Owner::Batch;
        } else if (owner_ == Owner::None)
            owner_ = Owner::Batch;
        if (gesture == Gesture::Range) {
            Option<usize> anchor, target;
            for (usize i; i < library_->rows.len(); ++i) {
                if (library_->rows[i]->id == anchor_)
                    anchor = Some(usize(i));
                if (library_->rows[i]->id == row->id)
                    target = Some(usize(i));
            }
            if (anchor && target) {
                const auto from = rstd::cmp::min(*anchor, *target);
                const auto through = rstd::cmp::max(*anchor, *target);
                for (usize i = from; i <= through; ++i)
                    select(library_->rows[i].clone());
            } else
                select(row.clone());
        } else if (gesture == Gesture::Enter && owner_ == Owner::Batch)
            select(row.clone());
        else
            toggle(row.clone());
        if (gesture != Gesture::Range || anchor_.is_empty())
            anchor_ = row->id.clone();
        if (selected_.is_empty())
            anchor_.clear();
        if (owner_ == Owner::Batch && selected_.is_empty())
            clear();
        else
            changed();
    }

    auto cancel() -> LibrarySelectionOwner {
        const auto before = owner_;
        active_ = None();
        clear();
        return before;
    }

    void show(Panel panel) {
        if (owner_ != Owner::Batch || !writable())
            return;
        panel_ = panel == panel_ ? Panel::Actions : panel;
        changed();
    }

    void hide() {
        if (owner_ != Owner::Batch || !writable() || selected_.is_empty())
            return;
        const bool hide = !all_hidden();
        auto request = Box<control::M_WallpaperHideRequest>::make();
        request->f_wallpaper_ids = selected_.clone();
        request->f_hidden = hide;
        send(Payload::make_wallpaper_hide(rstd::move(request)), hide ? Work::Hide : Work::Unhide);
    }

    void remove(u64 confirmed_serial) {
        if (owner_ != Owner::Batch || !writable() || dirty_ || serial_ != confirmed_serial)
            return;
        auto request = Box<control::M_WallpaperRemoveRequest>::make();
        if (removable(&request->f_wallpaper_ids).total() == u32())
            return;
        send(Payload::make_wallpaper_remove(rstd::move(request)), Work::Remove);
    }

    void create(ref<str> name) {
        if (owner_ != Owner::Batch || !writable() || selected_.is_empty() || name.trim().is_empty())
            return;
        auto request = Box<control::M_PlaylistCreateRequest>::make();
        request->f_name = String::make(name.trim());
        request->f_mode = i32(static_cast<int>(control::E_PlaylistMode::v_SEQUENTIAL));
        request->f_entry_ids = selected_.clone();
        request->f_interval_secs = u32(300);
        request->f_synchronized_selection = true;
        send(Payload::make_playlist_create(rstd::move(request)), Work::Create);
    }

    void add(i64 playlist) {
        if (owner_ != Owner::Batch || !writable() || selected_.is_empty() || playlist <= i64())
            return;
        read_playlist(playlist, Work::ReadForAdd);
    }

    void apply() {
        if (owner_ != Owner::Playlist || !writable() || playlist_id_ <= i64())
            return;
        set_items(ordered(), playlist_id_, revision_, Work::Apply);
    }

    auto drain() -> Option<LibrarySelectionSnapshot::Ptr> {
        if (closed_)
            return None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                const auto kind = active_->kind;
                const auto id = active_->playlist;
                active_ = None();
                done(kind, id, rstd::move(reply).unwrap());
                dirty_ = true;
            }
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        return Some(LibrarySelectionSnapshot::Ptr::make(LibrarySelectionSnapshot {
            .ids = LibrarySelectionSnapshot::Ids::make(set_.clone()),
            .owner = owner_,
            .panel = panel_,
            .count = u32(selected_.len().to_primitive()),
            .removals = removable(),
            .serial = ++serial_,
            .all_hidden = all_hidden(),
            .ready = session_ != nullptr,
            .busy = bool(active_) }));
    }

    auto take_notices() -> Vec<LibrarySelectionNotice> {
        return rstd::exchange(notices_, Vec<LibrarySelectionNotice> {});
    }

    void close() {
        (void)cancel();
        closed_ = true;
        session_ = nullptr;
    }
};
}
