export module waywallen.vui_ui:plugins.feed;
import :backend.plugin_translation;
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

namespace waywallen::vui_ui {
export enum class PluginUpdateStatus { Unknown,
                                       NoUrl,
                                       Checking,
                                       Current,
                                       Available,
                                       Failed,
                                       Unsupported };
export enum class PluginManageOperation { List,
                                          Inspect,
                                          Install,
                                          Delete,
                                          CheckUpdates,
                                          InstallUpdate,
                                          SetEnabled };

export struct PluginManageNotice {
    PluginManageOperation operation;
    String plugin_id, error;
    bool succeeded {}, needs_restart {};
};

export struct PluginPackage {
    using Ptr = Arc<PluginPackage>;
    String id, order_name, version, latest_version, incompatibility, update_error;
    PluginText name;
    Vec<String> renderers;
    PluginUpdateStatus update { PluginUpdateStatus::Unknown };
    bool system {}, incompatible {}, can_update {}, disabled {};
};

export struct PluginPackagePreview {
    using Ptr = Arc<PluginPackagePreview>;
    String id, name, version, existing_version;
    Vec<String> renderers;
    bool source {}, overwrite {}, existing_system {};
};

export struct PluginManageSnapshot {
    using Ptr = Arc<PluginManageSnapshot>;
    Vec<PluginPackage::Ptr> packages;
    Vec<String> inactive_user, inactive_system;
    Option<PluginPackagePreview::Ptr> preview;
    String updating, deleting, toggling;
    Option<vui::Scalar> update_progress;
    bool connected {}, inspecting {}, installing {}, checking {};

    auto has_inactive() const -> bool { return !inactive_user.is_empty() || !inactive_system.is_empty(); }
    auto can_check() const -> bool { return connected && !checking && updating.is_empty(); }
    auto can_inspect() const -> bool { return connected && !inspecting && !installing && updating.is_empty(); }
};

namespace {
using PluginManagePayload = control::M_Request::C_o_payload;
using PluginManageReply = Result<control::M_Response, ControlError>;

auto plugin_name_before(ref<str> left, ref<str> right) -> bool {
    const auto a = left->as_bytes();
    const auto b = right->as_bytes();
    const auto count = rstd::cmp::min(a.len(), b.len());
    for (usize i; i < count; ++i)
        if (a[i] != b[i])
            return a[i] < b[i];
    return a.len() < b.len();
}

auto project_update_status(const control::M_PluginUpdateInfo &wire) -> PluginUpdateStatus {
    using Wire = control::E_PluginUpdateState;
    switch (static_cast<Wire>(wire.f_state.to_primitive())) {
    case Wire::v_PLUGIN_UPDATE_STATE_NO_URL:
        return PluginUpdateStatus::NoUrl;
    case Wire::v_PLUGIN_UPDATE_STATE_CHECKING:
        return PluginUpdateStatus::Checking;
    case Wire::v_PLUGIN_UPDATE_STATE_UP_TO_DATE:
        return PluginUpdateStatus::Current;
    case Wire::v_PLUGIN_UPDATE_STATE_AVAILABLE:
        return PluginUpdateStatus::Available;
    case Wire::v_PLUGIN_UPDATE_STATE_FAILED:
        return PluginUpdateStatus::Failed;
    case Wire::v_PLUGIN_UPDATE_STATE_UNSUPPORTED:
        return PluginUpdateStatus::Unsupported;
    default:
        return PluginUpdateStatus::Unknown;
    }
}

auto project_package(const control::M_PluginInfo &wire) -> PluginPackage::Ptr {
    auto fallback = wire.f_name.is_empty() ? wire.f_id.as_str() : wire.f_name.as_str();
    PluginPackage row {
        .id = wire.f_id.clone(),
        .order_name = String::make(fallback),
        .version = wire.f_version.clone(),
        .name = read_plugin_text(wire.f_name_text, fallback),
        .system = wire.f_system,
        .disabled = wire.f_disabled,
    };
    for (const auto &renderer : wire.f_renderers)
        if (!renderer->f_name.is_empty())
            row.renderers.push(renderer->f_name.clone());
    if (wire.f_compat && !(*wire.f_compat)->f_compatible) {
        row.incompatible = true;
        row.incompatibility = (*wire.f_compat)->f_reason.clone();
    }
    if (wire.f_update_info) {
        const auto &info = **wire.f_update_info;
        row.update = project_update_status(info);
        row.latest_version = info.f_latest_version.clone();
        row.update_error = info.f_error.clone();
        row.can_update = row.update == PluginUpdateStatus::Available && !info.f_zip_url.is_empty();
    }
    return PluginPackage::Ptr::make(rstd::move(row));
}
} // namespace

export class PluginManageFeed {
    using Op = PluginManageOperation;
    using Inbox = Arc<Mutex<Option<PluginManageReply>>>;

    struct Pending {
        Op operation;
        String input;
        Inbox result;
        AbortOnDropHandle<void> task;
        u64 preview_generation;
    };
    struct ActiveProgress {
        String query_id, plugin_id;
    };
    struct Progress {
        String query_id, message;
        Option<vui::Scalar> value;
        bool ended {}, failed {};
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, preview_generation_ {};
    PluginManageSnapshot view_;
    Vec<Pending> active_;
    Vec<Progress> early_progress_;
    Option<ActiveProgress> check_, update_;
    Vec<PluginManageNotice> notices_;
    String inspected_path_;
    bool dirty_ { true }, requested_ {}, refresh_pending_ {}, closed_ {};

    static auto request_result(coro<PluginManageReply> request, Inbox box, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *box->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    auto pending(Op operation) const -> bool {
        for (const auto &task : active_)
            if (task.operation == operation)
                return true;
        return false;
    }

    void publish() {
        dirty_ = true;
        (void)wake_.request();
    }

    void start(Op operation, PluginManagePayload payload, String input = {}) {
        control::M_Request request;
        request.o_payload = Some(rstd::move(payload));
        auto box = Inbox::make(None());
        auto task = runtime_.spawn(request_result(session_->request(rstd::move(request)), box.clone(), wake_));
        active_.push(Pending {
            operation,
            rstd::move(input),
            rstd::move(box),
            AbortOnDropHandle(rstd::move(task)),
            preview_generation_ });
        publish();
    }

    void notice(Op op, bool succeeded, String id = {}, String error = {}, bool needs_restart = false) {
        notices_.push({ op, rstd::move(id), rstd::move(error), succeeded, needs_restart });
        publish();
    }

    void finish_progress(Op op, String plugin_id, bool failed, String message) {
        if (op == Op::CheckUpdates) {
            view_.checking = false;
            if (failed)
                notice(op, false, {}, rstd::move(message));
        } else {
            view_.updating.clear();
            view_.update_progress = None();
            notice(op, !failed, rstd::move(plugin_id), rstd::move(message));
        }
        refresh();
    }

    void accept_progress(Op op, String id, String query) {
        if (query.is_empty()) {
            finish_progress(op, rstd::move(id), true, "empty progress query id"_Str);
            return;
        }
        for (usize i {}; i < early_progress_.len(); ++i) {
            if (early_progress_[i].query_id.as_str() != query.as_str())
                continue;
            auto progress = early_progress_.remove(i);
            if (progress.ended) {
                finish_progress(op, rstd::move(id), progress.failed, rstd::move(progress.message));
                return;
            }
            if (op == Op::InstallUpdate)
                view_.update_progress = progress.value;
            break;
        }
        auto value = ActiveProgress { rstd::move(query), rstd::move(id) };
        if (op == Op::CheckUpdates)
            check_ = Some(rstd::move(value));
        else
            update_ = Some(rstd::move(value));
    }

    void consume_progress(const control::M_TaskProgress &event) {
        if (event.f_query_id.is_empty())
            return;
        auto value = event.f_progressing
                         ? Some(vui::Scalar(event.f_progress.clamp(f32(0), f32(1)).to_primitive()))
                         : None<vui::Scalar>();
        if (check_ && check_->query_id.as_str() == event.f_query_id.as_str()) {
            if (!event.f_ended)
                return;
            check_ = None();
            finish_progress(Op::CheckUpdates, {}, event.f_error, event.f_message.clone());
        } else if (update_ && update_->query_id.as_str() == event.f_query_id.as_str()) {
            if (!event.f_ended) {
                view_.update_progress = value;
                publish();
                return;
            }
            auto id = update_->plugin_id.clone();
            update_ = None();
            finish_progress(Op::InstallUpdate, rstd::move(id), event.f_error, event.f_message.clone());
        } else if (pending(Op::CheckUpdates) || pending(Op::InstallUpdate)) {
            for (auto &prior : early_progress_) {
                if (prior.query_id.as_str() != event.f_query_id.as_str())
                    continue;
                if (!prior.ended) {
                    prior.value = value;
                    prior.ended = event.f_ended;
                    prior.failed = event.f_error;
                    prior.message = event.f_message.clone();
                }
                return;
            }
            if (early_progress_.len() == usize(64))
                (void)early_progress_.remove(usize(0));
            early_progress_.push(Progress { event.f_query_id.clone(), event.f_message.clone(), value, event.f_ended, event.f_error });
        }
    }

    auto project_list(const control::M_PluginListResponse &reply) -> void {
        view_.inactive_user = reply.f_inactive_user.clone();
        view_.inactive_system = reply.f_inactive_system.clone();
        view_.packages.clear();
        for (const auto &wire : reply.f_plugins) {
            auto row = project_package(*wire);
            usize index {};
            for (; index < view_.packages.len(); ++index) {
                const auto &old = view_.packages[index];
                if (row->system != old->system) {
                    if (!row->system)
                        break;
                } else if (plugin_name_before(row->order_name.as_str(), old->order_name.as_str()))
                    break;
            }
            view_.packages.insert(index, rstd::move(row));
        }
    }

    void complete(Op op, String input, PluginManageReply reply, u64 preview_generation) {
        if (op == Op::Inspect)
            view_.inspecting = false;
        if (op == Op::Install)
            view_.installing = false;
        if (op == Op::Delete)
            view_.deleting.clear();
        if (op == Op::SetEnabled)
            view_.toggling.clear();
        if (op == Op::Inspect && preview_generation != preview_generation_)
            return;
        if (!reply) {
            auto error = rstd::move(reply).unwrap_err().message;
            if (op == Op::CheckUpdates || op == Op::InstallUpdate)
                finish_progress(op, rstd::move(input), true, rstd::move(error));
            else
                notice(op, false, rstd::move(input), rstd::move(error));
            return;
        }
        const auto &payload = *reply->o_payload;
        switch (op) {
        case Op::List:
            project_list(*payload.as_plugin_list());
            return;
        case Op::Inspect: {
            const auto &wire = *payload.as_plugin_inspect();
            inspected_path_ = rstd::move(input);
            view_.preview = Some(PluginPackagePreview::Ptr::make(PluginPackagePreview {
                wire.f_plugin_id.clone(),
                wire.f_name.is_empty() ? wire.f_plugin_id.clone() : wire.f_name.clone(),
                wire.f_version.clone(),
                wire.f_existing_version.clone(),
                wire.f_renderers.clone(),
                wire.f_has_source,
                wire.f_overwrite,
                wire.f_existing_system }));
            return;
        }
        case Op::Install: {
            const auto &wire = *payload.as_plugin_install();
            notice(op, true, wire.f_plugin_id.clone(), {}, wire.f_needs_restart);
            refresh();
            return;
        }
        case Op::Delete: {
            const auto &wire = *payload.as_plugin_delete();
            notice(op, true, wire.f_plugin_id.clone(), {}, wire.f_needs_restart);
            refresh();
            return;
        }
        case Op::SetEnabled:
            refresh();
            return;
        case Op::CheckUpdates:
            accept_progress(op, {}, payload.as_plugin_update_check()->f_query_id.clone());
            return;
        case Op::InstallUpdate:
            accept_progress(op, rstd::move(input), payload.as_plugin_update_install()->f_query_id.clone());
            return;
        }
    }

  public:
    PluginManageFeed(RuntimeHandle runtime, vui::FrameWaker wake) : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session == session_ && generation == generation_))
            return;
        session_ = session;
        generation_ = generation;
        active_.clear();
        early_progress_.clear();
        check_ = None();
        update_ = None();
        inspected_path_.clear();
        refresh_pending_ = false;
        view_ = {};
        view_.connected = session != nullptr;
        publish();
        if (session_ && requested_)
            refresh();
    }

    void consume(const Vec<control::M_Event> &events) {
        if (!session_ || !requested_)
            return;
        for (const auto &event : events) {
            if (!event.o_payload)
                continue;
            const auto &body = *event.o_payload;
            if (body.is_plugin_changed() || body.is_plugin_update_changed())
                refresh();
            else if (body.is_task_progress())
                consume_progress(*body.as_task_progress());
        }
    }

    void refresh() {
        requested_ = true;
        if (!session_)
            return;
        if (pending(Op::List)) {
            refresh_pending_ = true;
            return;
        }
        refresh_pending_ = false;
        start(Op::List, PluginManagePayload::make_plugin_list(Box<control::M_PluginListRequest>::make()));
    }

    void check_updates() {
        if (!view_.can_check())
            return;
        view_.checking = true;
        start(Op::CheckUpdates, PluginManagePayload::make_plugin_update_check(Box<control::M_PluginUpdateCheckRequest>::make()));
    }

    void install_update(ref<str> id) {
        if (!session_ || !view_.updating.is_empty() || pending(Op::Delete))
            return;
        for (const auto &row : view_.packages) {
            if (row->id.as_str() != id || !row->can_update)
                continue;
            auto request = Box<control::M_PluginUpdateInstallRequest>::make();
            request->f_plugin_id = String::make(id);
            view_.updating = String::make(id);
            start(Op::InstallUpdate, PluginManagePayload::make_plugin_update_install(rstd::move(request)), String::make(id));
            return;
        }
    }

    void remove(ref<str> id) {
        if (!session_ || pending(Op::Delete) || !view_.updating.is_empty())
            return;
        for (const auto &row : view_.packages) {
            if (row->id.as_str() != id || row->system)
                continue;
            auto request = Box<control::M_PluginDeleteRequest>::make();
            request->f_plugin_id = String::make(id);
            view_.deleting = String::make(id);
            start(Op::Delete, PluginManagePayload::make_plugin_delete(rstd::move(request)), String::make(id));
            return;
        }
    }

    void set_enabled(ref<str> id, bool enabled) {
        if (!session_ || !view_.toggling.is_empty())
            return;
        for (const auto &row : view_.packages) {
            if (row->id.as_str() != id || row->disabled != enabled)
                continue;
            auto request = Box<control::M_PluginSetEnabledRequest>::make();
            request->f_plugin_id = String::make(id);
            request->f_enabled = enabled;
            view_.toggling = String::make(id);
            start(Op::SetEnabled, PluginManagePayload::make_plugin_set_enabled(rstd::move(request)), String::make(id));
            return;
        }
    }

    void inspect(ref<str> path) {
        if (!view_.can_inspect() || path.is_empty())
            return;
        auto request = Box<control::M_PluginInspectRequest>::make();
        request->f_zip_path = String::make(path);
        view_.preview = None();
        view_.inspecting = true;
        start(Op::Inspect, PluginManagePayload::make_plugin_inspect(rstd::move(request)), String::make(path));
    }

    void confirm_install() {
        if (!view_.can_inspect() || !view_.preview || inspected_path_.is_empty())
            return;
        auto request = Box<control::M_PluginInstallRequest>::make();
        request->f_zip_path = rstd::exchange(inspected_path_, String {});
        auto id = (*view_.preview)->id.clone();
        view_.preview = None();
        view_.installing = true;
        start(Op::Install, PluginManagePayload::make_plugin_install(rstd::move(request)), rstd::move(id));
    }

    void dismiss_inspect() {
        ++preview_generation_;
        inspected_path_.clear();
        view_.preview = None();
        publish();
    }

    auto take_notices() -> Vec<PluginManageNotice> { return rstd::exchange(notices_, Vec<PluginManageNotice> {}); }

    auto drain() -> Option<PluginManageSnapshot::Ptr> {
        if (closed_)
            return None();
        for (usize i {}; i < active_.len();) {
            auto reply = active_[i].result->lock().unwrap()->take();
            if (!reply) {
                ++i;
                continue;
            }
            auto finished = active_.remove(i);
            complete(finished.operation, rstd::move(finished.input), rstd::move(reply).unwrap(), finished.preview_generation);
            dirty_ = true;
        }
        if (!pending(Op::CheckUpdates) && !pending(Op::InstallUpdate))
            early_progress_.clear();
        if (refresh_pending_ && !pending(Op::List))
            refresh();
        if (!rstd::exchange(dirty_, false))
            return None();
        PluginManageSnapshot result {
            .inactive_user = view_.inactive_user.clone(),
            .inactive_system = view_.inactive_system.clone(),
            .updating = view_.updating.clone(),
            .deleting = view_.deleting.clone(),
            .toggling = view_.toggling.clone(),
            .update_progress = view_.update_progress,
            .connected = view_.connected,
            .inspecting = view_.inspecting,
            .installing = view_.installing,
            .checking = view_.checking,
        };
        if (view_.preview)
            result.preview = Some(view_.preview->clone());
        for (const auto &row : view_.packages)
            result.packages.push(row.clone());
        return Some(PluginManageSnapshot::Ptr::make(rstd::move(result)));
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        while (auto request = active_.pop()) {
            request->task.abort();
            (void)co_await rstd::move(request->task);
        }
    }
};
} // namespace waywallen::vui_ui
