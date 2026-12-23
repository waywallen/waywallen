export module waywallen.vui_ui:discover.acquisition;
import :backend.plugin_translation;
import :backend.transport;
import :discover.model;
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
export enum class AcquisitionCommand {
    Download,
    Remove,
    RefreshSubscription,
    Subscribe,
    Unsubscribe
};
export enum class AcquisitionPhase { Idle,
                                     Pending,
                                     Downloading,
                                     Ready,
                                     Failed,
                                     Unknown };
export enum class AcquisitionNoticeKind {
    DownloadRejected,
    DownloadFailed,
    Removed,
    RemoveFailed,
    Subscribed,
    Unsubscribed,
    SubscriptionChangedFailed,
    SubscriptionStatusFailed
};

export struct AcquisitionNotice {
    AcquisitionNoticeKind kind;
    String error, source_id, id;
    PluginText localized;
    Option<DiscoverSnapshot::Source> source;
    Option<ControlErrorKind> failure;
};

export struct AcquisitionIntent {
    AcquisitionCommand command;
    DiscoverSnapshot::Row row;
    DiscoverSnapshot::Source source;
};

export struct AcquisitionTransfer {
    u64 received {};
    Option<u64> total;
};

export struct AcquisitionEntry {
    String source_id, id;
    AcquisitionPhase phase {};
    bool busy {};
    Option<bool> installed, subscribed;
    Option<AcquisitionTransfer> transfer;

    auto has_subscription_badge() const -> bool { return !busy && subscribed && *subscribed; }
};

export struct AcquisitionSnapshot {
    using Ptr = Arc<AcquisitionSnapshot>;

    Vec<AcquisitionEntry> entries;
    u64 library_revision {};
    u64 subscription_revision {};

    auto find(ref<str> source, ref<str> item) const -> const AcquisitionEntry * {
        for (const auto &entry : entries.as_slice())
            if (entry.source_id.as_str() == source && entry.id.as_str() == item)
                return rstd::addressof(entry);
        return nullptr;
    }
};

namespace {
using Command = AcquisitionCommand;
using Phase = AcquisitionPhase;
using Notice = AcquisitionNoticeKind;

bool identifies(const DiscoverSnapshot::Row &row, const DiscoverSnapshot::Source &source) {
    return row && source && !row->id.is_empty() && !row->source_id.is_empty() &&
           row->source_id.as_str() == source->id.as_str();
}

auto request_for(Command command, const AcquisitionEntry &entry) -> control::M_Request {
    using Payload = control::M_Request::C_o_payload;
    control::M_Request request {};
    switch (command) {
    case Command::Download: {
        auto download = Box<control::M_RemoteDownloadRequest>::make();
        download->f_source_id = entry.source_id.clone();
        download->f_id = entry.id.clone();
        request.o_payload = Some(Payload::make_remote_download(rstd::move(download)));
        break;
    }
    case Command::Remove: {
        auto remove = Box<control::M_RemoteUninstallRequest>::make();
        remove->f_source_id = entry.source_id.clone();
        remove->f_id = entry.id.clone();
        request.o_payload = Some(Payload::make_remote_uninstall(rstd::move(remove)));
        break;
    }
    case Command::RefreshSubscription: {
        auto status = Box<control::M_SubscriptionStatusRequest>::make();
        status->f_source_id = entry.source_id.clone();
        status->f_item_ids.push(entry.id.clone());
        request.o_payload = Some(Payload::make_subscription_status(rstd::move(status)));
        break;
    }
    case Command::Subscribe:
    case Command::Unsubscribe: {
        auto update = Box<control::M_SubscriptionSetRequest>::make();
        update->f_source_id = entry.source_id.clone();
        update->f_item_id = entry.id.clone();
        update->f_subscribed = command == Command::Subscribe;
        request.o_payload = Some(Payload::make_subscription_set(rstd::move(update)));
        break;
    }
    }
    return request;
}

auto subscribed_state(const control::M_SubscriptionStatusResponse &status, ref<str> item_id)
    -> Option<bool> {
    using State = control::E_SubscriptionState;
    for (const auto &item : status.f_items.as_slice()) {
        if (item->f_id.as_str() != item_id)
            continue;
        const auto state = control::known_E_SubscriptionState(item->f_state);
        if (!state)
            return None();
        switch (*state) {
        case State::v_SUBSCRIPTION_STATE_SUBSCRIBED:
            return Some(true);
        case State::v_SUBSCRIPTION_STATE_UNSUBSCRIBED:
            return Some(false);
        case State::v_SUBSCRIPTION_STATE_UNKNOWN:
            return None();
        }
    }
    return None();
}

bool uncertain(ControlErrorKind error) {
    return error == ControlErrorKind::TimedOut || error == ControlErrorKind::Closed ||
           error == ControlErrorKind::Transport || error == ControlErrorKind::Protocol;
}
} // namespace

export class AcquisitionFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;

    struct Active {
        Command command;
        Inbox inbox;
        AbortOnDropHandle<void> task;
        Option<DiscoverSnapshot::Source> source;
    };

    struct Item {
        AcquisitionEntry view;
        Option<Active> active;
        bool published_subscription_badge {};
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, library_revision_ {}, subscription_revision_ {};
    Vec<Item> items_;
    Vec<AcquisitionNotice> notices_;
    bool dirty_ { true }, closed_ {};

    static auto receive(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void changed() {
        dirty_ = true;
        (void)wake_.request();
    }

    void notify(Notice kind, const AcquisitionEntry &entry, String error = {}, PluginText localized = {},
                Option<DiscoverSnapshot::Source> source = {}, Option<ControlErrorKind> failure = {}) {
        notices_.push({ kind, rstd::move(error), entry.source_id.clone(), entry.id.clone(), rstd::move(localized), rstd::move(source), failure });
    }

    auto item_for(ref<str> source, ref<str> id) -> Item & {
        for (auto &item : items_)
            if (item.view.source_id.as_str() == source && item.view.id.as_str() == id)
                return item;
        items_.push(Item { .view = { .source_id = String::make(source), .id = String::make(id) } });
        return items_[items_.len() - usize(1)];
    }

    void start(Item &item, Command command, Option<DiscoverSnapshot::Source> source = {}) {
        auto inbox = Inbox::make(None());
        auto request = session_->request(request_for(command, item.view));
        auto task = runtime_.spawn(receive(rstd::move(request), inbox.clone(), wake_));
        item.active.insert(
            Active { command, rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), rstd::move(source) });
        item.view.busy = true;
        changed();
    }

    void complete(Item &item, Command command, Reply reply, Option<DiscoverSnapshot::Source> source) {
        auto &view = item.view;
        view.busy = false;
        dirty_ = true;
        if (reply.is_err()) {
            auto error = rstd::move(reply).unwrap_err();
            const bool may_have_changed = uncertain(error.kind);
            if (command == Command::Download) {
                view.phase = may_have_changed ? Phase::Unknown : Phase::Idle;
                notify(Notice::DownloadRejected, view, rstd::move(error.message), {}, {}, Some(error.kind));
                return;
            }
            if (command == Command::Remove) {
                if (may_have_changed) {
                    view.installed = None();
                    view.phase = Phase::Unknown;
                }
                notify(Notice::RemoveFailed, view, rstd::move(error.message), {}, {}, Some(error.kind));
                return;
            }
            if (command == Command::RefreshSubscription) {
                view.subscribed = None();
                view.phase = Phase::Unknown;
                notify(Notice::SubscriptionStatusFailed, view, rstd::move(error.message), {}, {}, Some(error.kind));
            } else {
                view.phase = Phase::Failed;
                notify(Notice::SubscriptionChangedFailed, view, rstd::move(error.message), {}, {}, Some(error.kind));
            }
            return;
        }

        auto &payload = *reply->o_payload;
        switch (command) {
        case Command::Download: {
            auto &ack = *payload.as_remote_download();
            if (ack.f_accepted) {
                view.busy = true;
                return;
            }
            view.phase = Phase::Idle;
            notify(Notice::DownloadRejected, view, rstd::move(ack.f_error));
            break;
        }
        case Command::Remove: {
            auto &ack = *payload.as_remote_uninstall();
            if (ack.f_removed) {
                view.installed = Some(false);
                view.phase = Phase::Idle;
                view.transfer = None();
                ++library_revision_;
                notify(Notice::Removed, view);
            } else {
                notify(Notice::RemoveFailed, view, rstd::move(ack.f_error));
            }
            break;
        }
        case Command::RefreshSubscription: {
            auto &status = *payload.as_subscription_status();
            view.subscribed = subscribed_state(status, view.id.as_str());
            view.phase = view.subscribed ? Phase::Idle : Phase::Unknown;
            auto localized = read_plugin_text(status.f_error_text, status.f_error.as_str());
            if (!status.f_error.is_empty() || localized.message)
                notify(Notice::SubscriptionStatusFailed, view, rstd::move(status.f_error), rstd::move(localized));
            break;
        }
        case Command::Subscribe:
        case Command::Unsubscribe: {
            auto &ack = *payload.as_subscription_set();
            if (ack.f_accepted) {
                const bool subscribed = command == Command::Subscribe;
                view.subscribed = Some(bool(subscribed));
                view.phase = Phase::Idle;
                notify(subscribed ? Notice::Subscribed : Notice::Unsubscribed, view, {}, {}, rstd::move(source));
            } else {
                view.phase = Phase::Failed;
                auto localized = read_plugin_text(ack.f_error_text, ack.f_error.as_str());
                notify(Notice::SubscriptionChangedFailed, view, rstd::move(ack.f_error), rstd::move(localized));
            }
            break;
        }
        }
    }

  public:
    AcquisitionFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        session_ = session;
        generation_ = generation;
        for (auto &item : items_) {
            auto &view = item.view;
            if (item.active && item.active->command == Command::Remove)
                view.installed = None();
            if (view.busy) {
                view.phase = Phase::Unknown;
                view.busy = false;
                view.transfer = None();
            }
            view.subscribed = None();
            item.active = None();
        }
        changed();
    }

    void observe(DiscoverSnapshot::Row row, DiscoverSnapshot::Source source) {
        if (!session_ || !identifies(row, source) ||
            source->acquisition != AcquisitionCapability::Subscription)
            return;
        auto &item = item_for(row->source_id.as_str(), row->id.as_str());
        if (!item.view.busy)
            start(item, Command::RefreshSubscription);
    }

    void submit(AcquisitionIntent intent) {
        const auto &[command, row, source] = intent;
        if (!session_ || !identifies(row, source))
            return;
        const bool download = command == Command::Download || command == Command::Remove;
        if (source->acquisition !=
            (download ? AcquisitionCapability::Download : AcquisitionCapability::Subscription))
            return;

        auto &item = item_for(row->source_id.as_str(), row->id.as_str());
        auto &view = item.view;
        if (view.busy)
            return;
        const bool installed = view.installed ? *view.installed : row->downloaded;
        switch (command) {
        case Command::Download:
            if (!source->download_enabled || installed)
                return;
            view.phase = Phase::Pending;
            view.transfer = None();
            break;
        case Command::Remove:
            if (!installed)
                return;
            break;
        case Command::RefreshSubscription:
            break;
        case Command::Subscribe:
        case Command::Unsubscribe:
            if (!view.subscribed || *view.subscribed == (command == Command::Subscribe))
                return;
            break;
        }
        start(item, command, command == Command::Subscribe || command == Command::Unsubscribe ? Some(source.clone()) : None<DiscoverSnapshot::Source>());
    }

    void event(const control::M_Event &event) {
        if (!session_ || !event.o_payload || !event.o_payload->is_remote_download_progress())
            return;
        const auto &progress = *event.o_payload->as_remote_download_progress();
        if (progress.f_source_id.is_empty() || progress.f_id.is_empty())
            return;
        using State = control::E_RemoteDownloadState;
        const auto state = control::known_E_RemoteDownloadState(progress.f_state);
        if (!state || *state == State::v_REMOTE_DOWNLOAD_STATE_UNSPECIFIED)
            return;

        auto &item = item_for(progress.f_source_id.as_str(), progress.f_id.as_str());
        auto &view = item.view;
        // A progress event is authoritative even when delivered before the request reply.
        if (item.active && item.active->command == Command::Download)
            item.active = None();
        view.transfer = None();
        view.busy = bool(item.active);
        switch (*state) {
        case State::v_REMOTE_DOWNLOAD_STATE_PENDING:
        case State::v_REMOTE_DOWNLOAD_STATE_DOWNLOADING:
            view.phase = *state == State::v_REMOTE_DOWNLOAD_STATE_PENDING ? Phase::Pending
                                                                          : Phase::Downloading;
            view.busy = true;
            if (progress.f_transfer) {
                const auto &transfer = **progress.f_transfer;
                view.transfer =
                    Some(AcquisitionTransfer { transfer.f_received_bytes, transfer.f_total_bytes });
            }
            break;
        case State::v_REMOTE_DOWNLOAD_STATE_DONE:
            if (view.phase != Phase::Ready)
                ++library_revision_;
            view.phase = Phase::Ready;
            view.installed = Some(true);
            break;
        case State::v_REMOTE_DOWNLOAD_STATE_ERROR:
            if (view.phase != Phase::Failed && !progress.f_error.is_empty())
                notify(Notice::DownloadFailed, view, progress.f_error.clone());
            view.phase = Phase::Failed;
            break;
        case State::v_REMOTE_DOWNLOAD_STATE_TIMEOUT:
            view.phase = Phase::Failed;
            break;
        case State::v_REMOTE_DOWNLOAD_STATE_UNSPECIFIED:
            break;
        }
        changed();
    }

    auto drain() -> Option<AcquisitionSnapshot::Ptr> {
        if (closed_)
            return None();
        for (auto &item : items_) {
            if (!item.active)
                continue;
            auto reply = item.active->inbox->lock().unwrap()->take();
            if (!reply)
                continue;
            const auto command = item.active->command;
            auto source = rstd::move(item.active->source);
            item.active = None();
            complete(item, command, rstd::move(reply).unwrap(), rstd::move(source));
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        AcquisitionSnapshot snapshot { .library_revision = library_revision_ };
        bool subscription_badges_changed {};
        for (auto &item : items_) {
            const auto &view = item.view;
            const bool badge = view.has_subscription_badge();
            subscription_badges_changed |= rstd::exchange(item.published_subscription_badge, bool(badge)) != badge;
            snapshot.entries.push({ view.source_id.clone(),
                                    view.id.clone(),
                                    view.phase,
                                    view.busy,
                                    view.installed,
                                    view.subscribed,
                                    view.transfer });
        }
        if (subscription_badges_changed)
            ++subscription_revision_;
        snapshot.subscription_revision = subscription_revision_;
        return Some(AcquisitionSnapshot::Ptr::make(rstd::move(snapshot)));
    }

    auto take_notices() -> Vec<AcquisitionNotice> {
        return rstd::exchange(notices_, Vec<AcquisitionNotice> {});
    }

    void close() {
        closed_ = true;
        session_ = nullptr;
        items_.clear();
        notices_.clear();
    }
};
} // namespace waywallen::vui_ui
