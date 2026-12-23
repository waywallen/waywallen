export module waywallen.vui_ui:displays.canvas_drag;
import rstd;
import vui;
import vui.compose;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::Rc;
using rstd::rc::Weak;
using vui::Point;
using vui::Rect;
using vui::Scalar;

namespace cx = vui::compose;

namespace waywallen::vui_ui::displays {
export inline constexpr Scalar canvas_snap_distance = 12;

export struct CanvasDragSource {
    u64 display;
    Rc<const String> canvas, member;
    Rect frame;

    auto same_member(const Rc<const String> &id, ref<str> key) const -> bool {
        return member && id && canvas->as_str() == id->as_str() && member->as_str() == key;
    }
};

export struct CanvasDropArea {
    Rc<const String> id;
    Rect frame, body;
    Scalar logical_body_x {}, scale {};
    bool accepts_display {};
};

export struct CanvasDragLayout {
    Vec<CanvasDragSource> sources;
    Vec<CanvasDropArea> destinations;
};

export struct CanvasDragPreview {
    Option<CanvasDragSource> source;
    Point delta;

    auto hotspot() const -> Point {
        const auto &frame = source->frame;
        return { frame.x + frame.width * .5f + delta.x, frame.y + frame.height * .5f + delta.y };
    }
    bool operator==(const CanvasDragPreview &other) const {
        if (!source || !other.source)
            return !source && !other.source;
        return source->display == other.source->display && source->canvas.get() == other.source->canvas.get() && source->member.get() == other.source->member.get() && source->frame == other.source->frame && delta == other.delta;
    }
};

export enum class CanvasDropKind { Attach,
                                   Move,
                                   Detach };
export struct CanvasDrop {
    CanvasDropKind kind;
    Rc<const String> canvas, member;
    u64 display;
    double x {}, y {}, snap {};
};

export using CanvasDropAction = cx::Action<void(const CanvasDrop &)>;
export using CanvasPreviewState = cx::State<CanvasDragPreview>;

struct CanvasDragState {
    auto attach(cx::BehaviorContext &context, Weak<CanvasDragState> receiver) -> cx::ComposeResult<cx::EffectLease>;
    struct Contact {
        vui::PointerKey key;
        CanvasDragSource source;
        Point start;
        bool captured {};
    };

    Rc<const CanvasDragLayout> layout;
    CanvasPreviewState preview;
    CanvasDropAction dropped;
    vui::UiId node;
    Option<Contact> contact;

    static auto primary(const vui::InputEvent &event) -> bool {
        return event.pointer_kind == vui::PointerKind::Touch || event.button == vui::PointerButton::Primary;
    }

    auto observe(vui::InputContext &context, const vui::InputPacket &packet) -> vui::InputDecision {
        using Event = vui::EventType;
        const auto &event = packet.input;
        const auto to_surface = context.snapshot().local_to_surface(node);
        const auto transform = to_surface ? to_surface->inverse() : None<vui::Transform>();
        if (!transform)
            return vui::InputDecision::reject();
        const auto point = transform->map(event.position);
        if (event.type == Event::PointerDown) {
            if (contact || !primary(event))
                return vui::InputDecision::reject();
            for (usize i = layout->sources.len(); i > usize {}; --i) {
                const auto &source = layout->sources[i - usize(1)];
                if (!source.frame.contains(point))
                    continue;
                contact = Some(Contact { context.pointer(), source, point });
                return {};
            }
            return vui::InputDecision::reject();
        }
        if (!contact || contact->key != context.pointer())
            return vui::InputDecision::reject();
        if (contact->captured)
            return {};
        if (event.type == Event::PointerMove) {
            const auto dx = point.x - contact->start.x, dy = point.y - contact->start.y;
            if (dx * dx + dy * dy >= 8 * 8)
                return vui::InputDecision::accept();
        }
        if (event.type == Event::PointerUp || event.type == Event::PointerCancel) {
            contact = None();
            return vui::InputDecision::reject();
        }
        return {};
    }

    void reset() {
        if (contact && contact->captured)
            (void)preview.set({});
        contact = None();
    }

    void cancel(vui::InputContext &context, vui::CancelReason) {
        if (contact && contact->key == context.pointer())
            reset();
    }

    auto resolve(const CanvasDragPreview &drag, Point release) const -> Option<CanvasDrop> {
        const auto &source = *drag.source;
        bool still_present {};
        for (const auto &item : layout->sources) {
            if (source.member ? item.same_member(source.canvas, source.member->as_str())
                              : item.display == source.display && !item.member) {
                still_present = true;
                break;
            }
        }
        if (!still_present)
            return None();
        for (const auto &area : layout->destinations) {
            if (area.scale <= 0)
                continue;
            if (source.member) {
                if (area.id->as_str() != source.canvas->as_str())
                    continue;
                return Some(CanvasDrop { area.frame.contains(release) ? CanvasDropKind::Move : CanvasDropKind::Detach,
                                         area.id,
                                         source.member,
                                         {},
                                         double(drag.delta.x) / area.scale,
                                         double(drag.delta.y) / area.scale,
                                         double(canvas_snap_distance) / area.scale });
            }
            const auto hotspot = drag.hotspot();
            if (area.accepts_display && area.body.contains(hotspot))
                return Some(CanvasDrop { CanvasDropKind::Attach, area.id, {}, source.display, double(area.logical_body_x) + (hotspot.x - area.body.x) / area.scale });
        }
        return None();
    }

    void handle(vui::EventContext &context, const vui::RoutedEvent &event) {
        using Event = vui::EventType;
        const auto &input = event.input;
        if (event.current != node || event.target != node || !contact ||
            contact->key != vui::PointerKey { input.device, input.pointer })
            return;
        if (input.type == Event::PointerCancel || input.type == Event::CaptureLost) {
            reset();
            return;
        }
        if (input.type == Event::CaptureGained)
            contact->captured = true;
        const bool released = input.type == Event::PointerUp && primary(input);
        if (!contact->captured || (input.type != Event::CaptureGained && input.type != Event::PointerMove && !released))
            return;
        context.prevent_default();
        context.stop_propagation();
        CanvasDragPreview next { Some(CanvasDragSource(contact->source)),
                                 { event.local.x - contact->start.x, event.local.y - contact->start.y } };
        if (!released) {
            (void)preview.set(rstd::move(next));
        } else {
            const auto result = resolve(next, event.local);
            reset();
            if (result)
                dropped(*result);
        }
    }
};
}

namespace rstd {
template <>
struct Impl<vui::InputParticipant, waywallen::vui_ui::displays::CanvasDragState>
    : ImplBase<waywallen::vui_ui::displays::CanvasDragState> {
    auto observe(vui::InputContext &context, const vui::InputPacket &packet) -> vui::InputDecision {
        return self().observe(context, packet);
    }
    void cancel(vui::InputContext &context, vui::CancelReason reason) { self().cancel(context, reason); }
};
}

namespace waywallen::vui_ui::displays {
auto CanvasDragState::attach(cx::BehaviorContext &context, Weak<CanvasDragState> receiver)
    -> cx::ComposeResult<cx::EffectLease> {
    node = context.target();
    auto participant = context.session().input().arena().bind(node, rstd::move(receiver));
    if (!participant) {
        cx::ComposeError error(cx::ComposeStage::Input);
        error.input = Some(participant.unwrap_err());
        return Err(rstd::move(error));
    }
    return Ok(cx::EffectLease([binding = participant.unwrap().binding]() mutable {
        binding.disconnect();
    }));
}

namespace {
struct CanvasDrag {
    using Node = CanvasDragState;
    Rc<const CanvasDragLayout> layout;
    CanvasPreviewState preview;
    CanvasDropAction dropped;

    auto create() const -> cx::ComposeResult<Node> { return Ok(Node { layout, preview, dropped }); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state.layout = layout;
        state.dropped = dropped;
        return Ok(empty {});
    }
};
}

export auto canvas_drag(cx::Element content, Rc<const CanvasDragLayout> layout, CanvasPreviewState preview,
                        CanvasDropAction dropped) -> cx::Element {
    return rstd::move(content).behavior(CanvasDrag { rstd::move(layout), preview, dropped });
}
}
