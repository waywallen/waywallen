export module waywallen.vui_ui:status.feed;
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
export enum class StatusGlobalAction { Mute,
                                       Pause,
                                       Stop };
export enum class StatusRendererState { Unknown,
                                        Starting,
                                        Playing,
                                        Paused,
                                        Muted,
                                        Stopping,
                                        Stopped,
                                        Killed,
                                        Failed };
export enum class StatusConditionKind { Issue,
                                        Loading,
                                        Waiting,
                                        Hang };

export struct StatusKillTarget {
    String id, label;
    StatusKillTarget(String id, String label) : id(rstd::move(id)), label(rstd::move(label)) {}
    StatusKillTarget(const StatusKillTarget &other) : StatusKillTarget(other.id.clone(), other.label.clone()) {}
    StatusKillTarget(StatusKillTarget &&) = default;
    auto operator=(const StatusKillTarget &other) -> StatusKillTarget & {
        if (this != &other)
            *this = other.clone();
        return *this;
    }
    auto operator=(StatusKillTarget &&) -> StatusKillTarget & = default;
    auto clone() const -> StatusKillTarget { return StatusKillTarget(*this); }
    auto operator==(const StatusKillTarget &other) const -> bool {
        return id.as_str() == other.id.as_str() && label.as_str() == other.label.as_str();
    }
};

export struct StatusCondition {
    StatusConditionKind kind;
    String reason;
    u64 display_id;
};
export struct StatusRuntimeTag {
    String key, value;
};

export struct StatusRenderer {
    using Ptr = Arc<StatusRenderer>;
    String id, label;
    StatusRendererState state { StatusRendererState::Unknown };
    bool keep {};
    u32 fps {}, width {}, height {}, drm_major {}, drm_minor {};
    Vec<StatusCondition> conditions;
    Vec<StatusRuntimeTag> tags;

    [[nodiscard]] bool running() const {
        return state == StatusRendererState::Playing || state == StatusRendererState::Paused || state == StatusRendererState::Muted;
    }
};

export struct StatusGpu {
    using Ptr = Arc<StatusGpu>;
    u32 major, minor, vendor, device;
    String driver, description, pci, render_node;
};

export struct StatusLog {
    using Ptr = Arc<StatusLog>;
    String path, content, error;
    u64 revision {};
    bool loading {};
};

export struct StatusSnapshot {
    using Ptr = Arc<StatusSnapshot>;
    String service, health, os, desktop, error;
    bool flatpak {}, renderers_loaded {};
    bool busy[3] {};
    Vec<StatusRenderer::Ptr> renderers;
    Vec<StatusGpu::Ptr> gpus;
    StatusLog::Ptr log { StatusLog::Ptr::make() };

    auto gpu(u32 major, u32 minor) const -> const StatusGpu::Ptr * {
        if (major != u32(0))
            for (const auto &entry : gpus)
                if (entry->major == major && entry->minor == minor)
                    return rstd::addressof(entry);
        return nullptr;
    }
};

namespace {
using StatusPayload = control::M_Request::C_o_payload;
using StatusReply = Result<control::M_Response, ControlError>;

auto short_status_id(ref<str> value) -> String {
    String id;
    unsigned count {};
    for (auto ch : value->chars()) {
        if (count++ == 8)
            break;
        id.push(ch);
    }
    return id;
}

auto status_id_before(ref<str> left, ref<str> right) -> bool {
    const auto a = left->as_bytes();
    const auto b = right->as_bytes();
    const auto count = rstd::cmp::min(a.len(), b.len());
    for (usize i; i < count; ++i)
        if (a[i] != b[i])
            return a[i] < b[i];
    return a.len() < b.len();
}

void project_status_renderer(StatusRenderer &data, const control::M_RendererInstance &wire) {
    data.id = wire.f_renderer_id.clone();
    const auto name = wire.f_name.is_empty() ? "renderer"_str : wire.f_name.as_str();
    auto identity = wire.f_pid != u32(0) ? rstd::format("{}", wire.f_pid) : short_status_id(data.id.as_str());
    data.label = identity.is_empty() ? String::make(name) : rstd::format("{}-{}", name, identity);
    data.fps = wire.f_fps;
    data.width = wire.f_texture_width;
    data.height = wire.f_texture_height;
    data.drm_major = wire.f_drm_render_major;
    data.drm_minor = wire.f_drm_render_minor;
    if (wire.f_state && (*wire.f_state)->o_kind) {
        const auto &state = *(*wire.f_state)->o_kind;
        using Phase = StatusRendererState;
        using Activity = control::E_RendererActivity;
        if (state.is_starting())
            data.state = Phase::Starting;
        else if (state.is_running()) {
            switch (static_cast<Activity>(state.as_running()->f_activity.to_primitive())) {
            case Activity::v_RENDERER_ACTIVITY_PLAYING:
                data.state = Phase::Playing;
                break;
            case Activity::v_RENDERER_ACTIVITY_PAUSED:
                data.state = Phase::Paused;
                break;
            case Activity::v_RENDERER_ACTIVITY_MUTED:
                data.state = Phase::Muted;
                break;
            default:
                break;
            }
        } else if (state.is_stopping()) {
            data.state = Phase::Stopping;
            data.keep = state.as_stopping()->f_keep;
        } else if (state.is_stopped()) {
            data.state = Phase::Stopped;
            data.keep = state.as_stopped()->f_keep;
        } else if (state.is_killed()) {
            data.state = Phase::Killed;
            data.keep = state.as_killed()->f_keep;
        } else if (state.is_failed())
            data.state = Phase::Failed;
    }
    using Kind = control::E_RuntimeConditionKind;
    for (const auto &entry : wire.f_conditions) {
        auto kind = StatusConditionKind::Issue;
        switch (static_cast<Kind>(entry->f_kind.to_primitive())) {
        case Kind::v_RUNTIME_CONDITION_LOADING:
            kind = StatusConditionKind::Loading;
            break;
        case Kind::v_RUNTIME_CONDITION_WAITING:
            kind = StatusConditionKind::Waiting;
            break;
        case Kind::v_RUNTIME_CONDITION_HANG:
            kind = StatusConditionKind::Hang;
            break;
        default:
            break;
        }
        data.conditions.push({ kind, entry->f_reason.clone(), entry->f_related_display_id });
    }
    for (const auto &entry : wire.f_runtime_tags)
        data.tags.push({ entry->f_key.clone(), entry->f_value.clone() });
}
} // namespace

export class StatusFeed {
    enum class Operation { Mute,
                           Pause,
                           Stop,
                           Health,
                           Renderers,
                           Gpus,
                           Log,
                           Kill };
    using Inbox = Arc<Mutex<Option<StatusReply>>>;
    struct Pending {
        Operation operation;
        Inbox result;
        AbortOnDropHandle<void> task;
        u64 renderer_revision;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, renderer_revision_ {}, log_revision_ {};
    StatusSnapshot view_;
    Vec<Pending> active_;
    bool dirty_ { true }, requested_ {}, closed_ {};

    static auto request_result(coro<StatusReply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    [[nodiscard]] bool pending(Operation operation) const {
        for (const auto &request : active_)
            if (request.operation == operation)
                return true;
        return false;
    }

    void publish() {
        dirty_ = true;
        (void)wake_.request();
    }

    void start(Operation operation, StatusPayload payload) {
        if (!session_ || pending(operation))
            return;
        control::M_Request request;
        request.o_payload = Some(rstd::move(payload));
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(request_result(session_->request(rstd::move(request)), inbox.clone(), wake_));
        active_.push(Pending { operation, rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), renderer_revision_ });
        const auto index = static_cast<unsigned>(operation);
        if (index < 3)
            view_.busy[index] = true;
        publish();
    }

    void upsert_renderer(const control::M_RendererInstance &wire) {
        if (wire.f_renderer_id.is_empty())
            return;
        StatusRenderer row;
        project_status_renderer(row, wire);
        auto entry = StatusRenderer::Ptr::make(rstd::move(row));
        const auto id = entry->id.as_str();
        usize index;
        while (index < view_.renderers.len() && status_id_before(view_.renderers[index]->id.as_str(), id))
            ++index;
        if (index < view_.renderers.len() && view_.renderers[index]->id.as_str() == id)
            view_.renderers[index] = rstd::move(entry);
        else
            view_.renderers.insert(index, rstd::move(entry));
    }

    auto complete(Operation operation, u64 renderer_revision, StatusReply reply) -> void {
        const auto index = static_cast<unsigned>(operation);
        if (index < 3)
            view_.busy[index] = false;
        if (!reply) {
            auto error = rstd::move(reply).unwrap_err().message;
            if (operation == Operation::Log) {
                view_.log = StatusLog::Ptr::make(StatusLog { .path = view_.log->path.clone(), .content = view_.log->content.clone(), .error = rstd::move(error), .revision = log_revision_ });
            } else if (operation != Operation::Gpus) {
                view_.error = rstd::move(error);
                if (operation == Operation::Kill) {
                    start(Operation::Health, StatusPayload::make_health(Box<control::M_HealthRequest>::make()));
                    start(Operation::Renderers, StatusPayload::make_renderer_list(Box<control::M_RendererListRequest>::make()));
                }
            }
            return;
        }
        const auto &payload = *reply->o_payload;
        if (operation == Operation::Health) {
            const auto &health = *payload.as_health();
            view_.service = health.f_service.clone();
            view_.health = health.f_state.clone();
            view_.os = health.f_os_name.clone();
        } else if (operation == Operation::Renderers && renderer_revision == renderer_revision_) {
            view_.renderers.clear();
            for (const auto &row : payload.as_renderer_list()->f_instances)
                upsert_renderer(*row);
            view_.renderers_loaded = true;
        } else if (operation == Operation::Gpus) {
            view_.gpus.clear();
            for (const auto &gpu : payload.as_gpu_list()->f_gpus)
                view_.gpus.push(StatusGpu::Ptr::make(StatusGpu {
                    gpu->f_render_major,
                    gpu->f_render_minor,
                    gpu->f_vendor_id,
                    gpu->f_device_id,
                    gpu->f_driver.clone(),
                    gpu->f_name.is_empty() ? gpu->f_description.clone() : gpu->f_name.clone(),
                    gpu->f_pci_bdf.clone(),
                    gpu->f_render_node.clone() }));
        } else if (operation == Operation::Log) {
            const auto &log = *payload.as_log_read();
            if (view_.log->content.as_str() != log.f_content.as_str())
                ++log_revision_;
            view_.log = StatusLog::Ptr::make(StatusLog { .path = log.f_path.clone(), .content = log.f_content.clone(), .revision = log_revision_ });
        }
    }

  public:
    StatusFeed(RuntimeHandle runtime, vui::FrameWaker wake) : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session == session_ && generation == generation_))
            return;
        session_ = session;
        generation_ = generation;
        renderer_revision_ = {};
        active_.clear();
        view_ = {};
        publish();
        if (session_ && requested_)
            refresh();
    }

    void consume(const Vec<control::M_Event> &events) {
        if (!session_)
            return;
        for (const auto &event : events) {
            if (!event.o_payload)
                continue;
            const auto &payload = *event.o_payload;
            if (payload.is_status_sync()) {
                const auto &backend = payload.as_status_sync()->f_display_backend;
                const auto desktop = backend ? (*backend)->f_desktop.as_str() : ""_str;
                const bool flatpak = backend && !(*backend)->f_flatpak_id.is_empty();
                if (desktop != view_.desktop.as_str() || flatpak != view_.flatpak) {
                    view_.desktop = String::make(desktop);
                    view_.flatpak = flatpak;
                    publish();
                }
            } else if (payload.is_renderer_snapshot()) {
                ++renderer_revision_;
                view_.renderers.clear();
                for (const auto &row : payload.as_renderer_snapshot()->f_renderers)
                    upsert_renderer(*row);
                view_.renderers_loaded = true;
                publish();
            } else if (payload.is_renderer_changed() && payload.as_renderer_changed()->f_renderer) {
                ++renderer_revision_;
                upsert_renderer(**payload.as_renderer_changed()->f_renderer);
                publish();
            } else if (payload.is_renderer_removed()) {
                ++renderer_revision_;
                const auto id = payload.as_renderer_removed()->f_renderer_id.as_str();
                for (usize i; i < view_.renderers.len(); ++i)
                    if (view_.renderers[i]->id.as_str() == id) {
                        (void)view_.renderers.remove(i);
                        publish();
                        break;
                    }
            }
        }
    }

    void refresh() {
        requested_ = true;
        view_.error.clear();
        start(Operation::Health, StatusPayload::make_health(Box<control::M_HealthRequest>::make()));
        start(Operation::Renderers, StatusPayload::make_renderer_list(Box<control::M_RendererListRequest>::make()));
        start(Operation::Gpus, StatusPayload::make_gpu_list(Box<control::M_GpuListRequest>::make()));
    }

    void refresh_log() {
        if (!session_ || pending(Operation::Log))
            return;
        view_.log = StatusLog::Ptr::make(StatusLog { .path = view_.log->path.clone(), .content = view_.log->content.clone(), .revision = log_revision_, .loading = true });
        start(Operation::Log, StatusPayload::make_log_read(Box<control::M_LogReadRequest>::make()));
    }

    void toggle(StatusGlobalAction action, bool value) {
        if (!session_)
            return;
        view_.error.clear();
        switch (action) {
        case StatusGlobalAction::Mute: {
            auto cmd = Box<control::M_GlobalMuteSetRequest>::make();
            cmd->f_muted = value;
            start(Operation::Mute, StatusPayload::make_global_mute_set(rstd::move(cmd)));
            break;
        }
        case StatusGlobalAction::Pause: {
            auto cmd = Box<control::M_GlobalPauseSetRequest>::make();
            cmd->f_paused = value;
            start(Operation::Pause, StatusPayload::make_global_pause_set(rstd::move(cmd)));
            break;
        }
        case StatusGlobalAction::Stop: {
            auto cmd = Box<control::M_GlobalStopSetRequest>::make();
            cmd->f_stopped = value;
            start(Operation::Stop, StatusPayload::make_global_stop_set(rstd::move(cmd)));
            break;
        }
        }
    }

    void kill(ref<str> renderer_id) {
        if (!session_ || renderer_id.is_empty())
            return;
        for (const auto &row : view_.renderers)
            if (row->id.as_str() == renderer_id) {
                auto cmd = Box<control::M_RendererKillRequest>::make();
                cmd->f_renderer_id = String::make(renderer_id);
                view_.error.clear();
                start(Operation::Kill, StatusPayload::make_renderer_kill(rstd::move(cmd)));
                return;
            }
    }

    auto drain() -> Option<StatusSnapshot::Ptr> {
        if (closed_)
            return None();
        for (usize index; index < active_.len();) {
            auto reply = active_[index].result->lock().unwrap()->take();
            if (!reply) {
                ++index;
                continue;
            }
            auto finished = active_.remove(index);
            complete(finished.operation, finished.renderer_revision, rstd::move(reply).unwrap());
            dirty_ = true;
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        StatusSnapshot copy { .service = view_.service.clone(), .health = view_.health.clone(), .os = view_.os.clone(), .desktop = view_.desktop.clone(), .error = view_.error.clone(), .flatpak = view_.flatpak, .renderers_loaded = view_.renderers_loaded, .busy = { view_.busy[0], view_.busy[1], view_.busy[2] }, .log = view_.log.clone() };
        for (const auto &renderer : view_.renderers)
            copy.renderers.push(renderer.clone());
        for (const auto &gpu : view_.gpus)
            copy.gpus.push(gpu.clone());
        return Some(StatusSnapshot::Ptr::make(rstd::move(copy)));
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
