export module waywallen.vui_ui:displays.canvas_commands;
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

export namespace waywallen::vui_ui {
enum class CanvasOperation { Create,
                             Update,
                             Delete };

struct CanvasMemberEdit {
    String settings_key;
    TargetRect rect;
    bool aspect_locked { true };

    auto clone() const -> CanvasMemberEdit { return { settings_key.clone(), rect, aspect_locked }; }
    auto operator==(const CanvasMemberEdit &other) const -> bool {
        return settings_key.as_str() == other.settings_key.as_str() && rect == other.rect &&
               aspect_locked == other.aspect_locked;
    }
};

struct CanvasIntent {
    CanvasOperation operation;
    String id, name;
    u64 expected_revision {};
    Vec<CanvasMemberEdit> members;
};

struct CanvasCommandView {
    using Ptr = Arc<CanvasCommandView>;
    u64 ticket {}, revision {};
    CanvasOperation operation { CanvasOperation::Create };
    bool connected {}, busy {}, accepted {};
    String id, error;

    auto clone() const -> CanvasCommandView {
        return { ticket, revision, operation, connected, busy, accepted, id.clone(), error.clone() };
    }
};
}

export template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::CanvasMemberEdit>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::CanvasMemberEdit> {
    auto clone() const -> waywallen::vui_ui::CanvasMemberEdit { return this->self().clone(); }
};

namespace waywallen::vui_ui {
namespace {
auto canvas_inputs(Vec<CanvasMemberEdit> values) -> Vec<Box<control::M_CanvasMemberInput>> {
    Vec<Box<control::M_CanvasMemberInput>> members;
    for (const auto &value : values) {
        auto rect = Box<control::M_CanvasRect>::make();
        rect->f_x = value.rect.x;
        rect->f_y = value.rect.y;
        rect->f_width = value.rect.width;
        rect->f_height = value.rect.height;
        auto member = Box<control::M_CanvasMemberInput>::make();
        member->f_settings_key = value.settings_key.clone();
        member->f_rect = Some(rstd::move(rect));
        member->f_aspect_locked = value.aspect_locked;
        members.push(rstd::move(member));
    }
    return members;
}

auto canvas_request(CanvasIntent intent) -> control::M_Request {
    using Payload = control::M_Request::C_o_payload;
    control::M_Request request;
    switch (intent.operation) {
    case CanvasOperation::Create: {
        auto body = Box<control::M_CanvasCreateRequest>::make();
        body->f_name = rstd::move(intent.name);
        body->f_members = canvas_inputs(rstd::move(intent.members));
        request.o_payload = Some(Payload::make_canvas_create(rstd::move(body)));
        break;
    }
    case CanvasOperation::Update: {
        auto body = Box<control::M_CanvasUpdateRequest>::make();
        body->f_canvas_id = rstd::move(intent.id);
        body->f_expected_revision = intent.expected_revision;
        body->f_name = rstd::move(intent.name);
        body->f_members = canvas_inputs(rstd::move(intent.members));
        request.o_payload = Some(Payload::make_canvas_update(rstd::move(body)));
        break;
    }
    case CanvasOperation::Delete: {
        auto body = Box<control::M_CanvasDeleteRequest>::make();
        body->f_canvas_id = rstd::move(intent.id);
        body->f_expected_revision = intent.expected_revision;
        request.o_payload = Some(Payload::make_canvas_delete(rstd::move(body)));
        break;
    }
    }
    return request;
}

struct Confirmation {
    String id;
    u64 revision {};
};

auto canvas_confirmation(const control::M_Response &response, CanvasOperation op, ref<str> id)
    -> Result<Confirmation, String> {
    if (!response.o_payload)
        return Err("The daemon did not confirm the canvas change."_Str);
    const auto &payload = *response.o_payload;
    if (op == CanvasOperation::Delete && payload.is_canvas_delete())
        return Ok(Confirmation { String::make(id) });
    const control::M_CanvasInfo *canvas {};
    if (op == CanvasOperation::Create && payload.is_canvas_create()) {
        const auto &done = payload.as_canvas_create();
        if (done->f_canvas)
            canvas = &**done->f_canvas;
    } else if (op == CanvasOperation::Update && payload.is_canvas_update()) {
        const auto &done = payload.as_canvas_update();
        if (done->f_canvas)
            canvas = &**done->f_canvas;
    }
    if (!canvas || canvas->f_canvas_id.is_empty() ||
        (op == CanvasOperation::Update && canvas->f_canvas_id.as_str() != id))
        return Err("The daemon did not confirm the selected canvas."_Str);
    return Ok(Confirmation { canvas->f_canvas_id.clone(), canvas->f_revision });
}
}

export class CanvasCommands {
    using Reply = Result<Confirmation, String>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };
    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, next_ {};
    Option<Pending> pending_;
    CanvasCommandView value_;
    bool dirty_ {}, closed_ {};

    static auto deliver(coro<Result<control::M_Response, ControlError>> request, CanvasOperation operation,
                        String id, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        auto confirmation = reply ? canvas_confirmation(reply.unwrap(), operation, id.as_str())
                                  : Reply(Err(rstd::move(reply).unwrap_err().message));
        *inbox->lock().unwrap() = Some(rstd::move(confirmation));
        (void)wake.request();
    }

    void publish(CanvasCommandView value) {
        value_ = rstd::move(value);
        dirty_ = true;
        (void)wake_.request();
    }

  public:
    CanvasCommands(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        pending_ = None();
        session_ = session;
        generation_ = generation;
        publish({ .connected = bool(session) });
    }

    auto submit(CanvasIntent intent) -> u64 {
        if (closed_ || pending_ || !session_)
            return {};
        const auto op = intent.operation;
        const auto ticket = ++next_;
        auto id = intent.id.clone();
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(deliver(session_->request(canvas_request(rstd::move(intent))),
                                           op,
                                           id.clone(),
                                           inbox.clone(),
                                           wake_));
        pending_.insert(Pending { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
        publish({ .ticket = ticket, .operation = op, .connected = true, .busy = true, .id = rstd::move(id) });
        return ticket;
    }

    auto drain() -> Option<CanvasCommandView::Ptr> {
        if (closed_)
            return None();
        if (pending_) {
            auto result = pending_->inbox->lock().unwrap()->take();
            if (result) {
                pending_ = None();
                value_.busy = false;
                value_.accepted = result->is_ok();
                if (result->is_ok()) {
                    auto saved = rstd::move(*result).unwrap();
                    value_.id = rstd::move(saved.id);
                    value_.revision = saved.revision;
                } else {
                    value_.error = rstd::move(*result).unwrap_err();
                }
                dirty_ = true;
            }
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        return Some(CanvasCommandView::Ptr::make(value_.clone()));
    }

    void close() {
        closed_ = true;
        pending_ = None();
        session_ = nullptr;
    }
};
}
