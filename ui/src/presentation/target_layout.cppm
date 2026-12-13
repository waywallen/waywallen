export module waywallen.vui_ui:presentation.target_layout;
import :backend.transport;
import :presentation.targets;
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
export enum class TargetLayoutField { FillMode,
                                      Location,
                                      Rotation,
                                      Flip,
                                      Reset };

export struct TargetLayoutEdit {
    TargetLayoutField field {};
    FillMode fill_mode {};
    LayoutLocation location {};
    Rotation rotation {};
    Flip flip {};
};

export class TargetLayoutCommands;

export struct TargetLayoutCommandView {
    using Ptr = Arc<TargetLayoutCommandView>;
    bool connected {}, busy {};
    String error;

    auto pending_location(ref<str> target_key) const -> Option<LayoutLocation> {
        for (const auto &position : positions_)
            if (position.key.as_str() == target_key)
                return Some(LayoutLocation(position.value));
        return None();
    }

  private:
    friend class TargetLayoutCommands;
    struct Position {
        String key;
        LayoutLocation value;
    };
    Vec<Position> positions_;
};

namespace {
struct LayoutTarget {
    u64 display_id {};
    String canvas_id;

    auto is_display() const -> bool { return display_id != u64(); }
    auto key() const -> String { return is_display() ? display_key(display_id) : canvas_key(canvas_id.as_str()); }
    auto operator==(const LayoutTarget &other) const -> bool {
        return display_id == other.display_id && canvas_id == other.canvas_id;
    }
};

auto valid(TargetLayoutEdit edit) -> bool {
    switch (edit.field) {
    case TargetLayoutField::FillMode:
        return edit.fill_mode != FillMode::Unknown;
    case TargetLayoutField::Rotation:
        return edit.rotation != Rotation::Unknown;
    case TargetLayoutField::Flip:
        return edit.flip != Flip::Unknown;
    default:
        return true;
    }
}

auto layout_override(TargetLayoutEdit edit) -> Option<Box<control::M_LayoutOverride>> {
    if (edit.field == TargetLayoutField::Reset)
        return None();
    auto value = Box<control::M_LayoutOverride>::make();
    switch (edit.field) {
    case TargetLayoutField::FillMode:
        value->f_fillmode_set = true;
        value->f_fillmode = encode_fill_mode(edit.fill_mode);
        break;
    case TargetLayoutField::Location:
        value->f_location_set = true;
        value->f_location_x = edit.location.x;
        value->f_location_y = edit.location.y;
        break;
    case TargetLayoutField::Rotation:
        value->f_rotation_set = true;
        value->f_rotation = encode_rotation(edit.rotation);
        break;
    case TargetLayoutField::Flip:
        value->f_flip_set = true;
        value->f_flip = encode_flip(edit.flip);
        break;
    case TargetLayoutField::Reset:
        break;
    }
    return Some(rstd::move(value));
}

template <class Request>
void set_layout_fields(Request &request, TargetLayoutEdit edit) {
    const bool reset = edit.field == TargetLayoutField::Reset;
    request.f_override = layout_override(edit);
    request.f_clear_fillmode = reset;
    request.f_clear_location = reset;
    request.f_clear_rotation = reset;
    request.f_clear_flip = reset;
}

auto make_request(const LayoutTarget &target, TargetLayoutEdit edit) -> control::M_Request {
    using Payload = control::M_Request::C_o_payload;
    control::M_Request request;
    if (target.is_display()) {
        auto body = Box<control::M_DisplayLayoutSetRequest>::make();
        body->f_display_id = target.display_id;
        set_layout_fields(*body, edit);
        body->f_clear_align = edit.field == TargetLayoutField::Reset;
        request.o_payload = Some(Payload::make_display_layout_set(rstd::move(body)));
    } else {
        auto body = Box<control::M_CanvasLayoutSetRequest>::make();
        body->f_canvas_id = target.canvas_id.clone();
        set_layout_fields(*body, edit);
        request.o_payload = Some(Payload::make_canvas_layout_set(rstd::move(body)));
    }
    return request;
}

auto confirmed(const control::M_Response &response, const LayoutTarget &target) -> bool {
    if (!response.o_payload)
        return false;
    const auto &payload = *response.o_payload;
    if (target.is_display()) {
        if (!payload.is_display_layout_set())
            return false;
        const auto &display = payload.as_display_layout_set()->f_display;
        return display && (*display)->f_display_id == target.display_id;
    }
    if (!payload.is_canvas_layout_set())
        return false;
    const auto &canvas = payload.as_canvas_layout_set()->f_canvas;
    return canvas && (*canvas)->f_canvas_id == target.canvas_id;
}
} // namespace

export class TargetLayoutCommands {
    using Inbox = Arc<Mutex<Option<String>>>;
    struct Job {
        LayoutTarget target;
        TargetLayoutEdit edit;
    };
    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
        Job job;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    Option<Pending> pending_;
    Vec<Job> positions_;
    String error_;
    bool dirty_ {}, closed_ {};

    static auto deliver(coro<Result<control::M_Response, ControlError>> request, LayoutTarget target,
                        Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        String error;
        if (!reply) {
            error = rstd::move(reply).unwrap_err().message;
            if (error.is_empty())
                error = "The daemon rejected the target layout change."_Str;
        } else if (!confirmed(*reply, target)) {
            error = "The daemon did not confirm the selected target's layout change."_Str;
        }
        *inbox->lock().unwrap() = Some(rstd::move(error));
        (void)wake.request();
    }

    void start(Job job) {
        auto request = make_request(job.target, job.edit);
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(deliver(session_->request(rstd::move(request)),
                                           { job.target.display_id, job.target.canvas_id.clone() },
                                           inbox.clone(),
                                           wake_));
        pending_.insert(Pending { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), rstd::move(job) });
        dirty_ = true;
    }

    void submit(LayoutTarget target, TargetLayoutEdit edit) {
        if (!session_ || closed_ || !valid(edit))
            return;
        if (edit.field == TargetLayoutField::Location) {
            edit.location.x = rstd::cmp::min(edit.location.x, u32(100));
            edit.location.y = rstd::cmp::min(edit.location.y, u32(100));
        }
        if (pending_) {
            if (edit.field != TargetLayoutField::Location)
                return;
            bool coalesced {};
            for (auto &queued : positions_) {
                if (queued.target != target)
                    continue;
                queued.edit = edit;
                coalesced = true;
                break;
            }
            if (!coalesced) {
                if (pending_->job.target == target && pending_->job.edit.field == TargetLayoutField::Location &&
                    pending_->job.edit.location == edit.location)
                    return;
                positions_.push({ rstd::move(target), edit });
            }
        } else {
            start({ rstd::move(target), edit });
        }
        error_.clear();
        dirty_ = true;
        (void)wake_.request();
    }

  public:
    TargetLayoutCommands(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        pending_ = None();
        positions_.clear();
        session_ = session;
        generation_ = generation;
        error_.clear();
        dirty_ = true;
    }

    void edit_display(u64 id, TargetLayoutEdit edit) {
        if (id != u64())
            submit({ .display_id = id }, edit);
    }

    void edit_canvas(String id, TargetLayoutEdit edit) {
        if (!id.is_empty())
            submit({ .canvas_id = rstd::move(id) }, edit);
    }

    auto drain() -> Option<TargetLayoutCommandView::Ptr> {
        if (closed_)
            return None();
        if (pending_) {
            auto result = pending_->inbox->lock().unwrap()->take();
            if (result) {
                error_ = rstd::move(result).unwrap();
                if (!error_.is_empty())
                    for (usize index {}; index < positions_.len(); ++index)
                        if (positions_[index].target == pending_->job.target) {
                            (void)positions_.remove(index);
                            break;
                        }
                pending_ = None();
                dirty_ = true;
            }
        }
        if (!pending_ && !positions_.is_empty())
            start(positions_.remove(usize {}));
        if (!rstd::exchange(dirty_, false))
            return None();
        TargetLayoutCommandView view;
        view.connected = bool(session_);
        view.busy = bool(pending_);
        view.error = error_.clone();
        for (const auto &job : positions_)
            view.positions_.push({ job.target.key(), job.edit.location });
        if (pending_ && pending_->job.edit.field == TargetLayoutField::Location)
            view.positions_.push({ pending_->job.target.key(), pending_->job.edit.location });
        return Some(TargetLayoutCommandView::Ptr::make(rstd::move(view)));
    }

    void close() {
        closed_ = true;
        pending_ = None();
        positions_.clear();
        session_ = nullptr;
    }
};
} // namespace waywallen::vui_ui
