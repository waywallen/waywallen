export module waywallen.vui_ui:window.playback_reveal;
import rstd;
import vui;
import vui.compose;
import vui.material3;

using namespace rstd::prelude;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Scalar;
using vui::Size;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
struct Reveal {
    struct Node {
        cx::State<bool> retained;
        Size size, compact;
        bool expanded;
        vui::SpringSpec spring;
        vui::SpringTransition progress { 0 };
        vui::UiId visual;
        vui::MotionId motion;
        vui::PresentationLease lease;

        auto sample(vui::MotionContext &context, vui::FrameTiming) -> Result<vui::MotionStatus, vui::MotionError> {
            const auto now = context.now_ns();
            progress.retarget(expanded ? 1 : 0, now, spring);
            const auto t = min(Scalar(1), max(Scalar(0), progress.sample(now).value));
            const auto width = compact.width + (size.width - compact.width) * t;
            const auto height = compact.height + (size.height - compact.height) * t;
            const auto radius = compact.height / 2;
            vui::PresentationBatch frame;
            frame.clip(visual, { true, { (size.width - width) / 2, 0, width, height }, radius + (20 - radius) * t });
            frame.opacity(visual, t);
            if (auto result = context.write(lease, frame); !result)
                return Err(result.unwrap_err());
            if (progress.running(now) && (expanded || t > .04f)) {
                if (auto result = context.request_frame(); !result)
                    return Err(result.unwrap_err());
                return Ok(vui::MotionStatus::Running);
            }
            if (!expanded && retained.set(false).is_err())
                return Err(vui::MotionError::Unavailable);
            return Ok(vui::MotionStatus::Idle);
        }

        auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> weak) -> cx::ComposeResult<cx::EffectLease> {
            visual = context.target();
            const vui::PropertyKey properties[] { { visual, vui::PresentationProperty::Clip },
                                                  { visual, vui::PresentationProperty::Opacity } };
            auto claim = context.document().take_over(slice<vui::PropertyKey>::from_array(properties), vui::TakeoverPolicy::RejectOccupied);
            if (!claim)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(claim.unwrap_err())));
            lease = claim.unwrap();
            auto &runtime = context.session().motion();
            auto registration = runtime.bind(rstd::move(weak), { .notify_end = false });
            if (!registration)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(vui::UiError::Limit)));
            motion = registration->id;
            (void)runtime.request(motion);
            return Ok(cx::EffectLease([binding = registration.unwrap().binding]() mutable {
                binding.disconnect();
            }));
        }
    };

    cx::State<bool> retained;
    Size size, compact;
    bool expanded;
    vui::SpringSpec spring;
    auto create() const -> cx::ComposeResult<Node> {
        return Ok(Node { retained, size, compact, expanded, spring });
    }
    auto update(Node &node, cx::BehaviorContext &context) const -> cx::ComposeResult<empty> {
        if (node.expanded != expanded || node.size != size || node.compact != compact || node.spring != spring) {
            node.expanded = expanded;
            node.size = size;
            node.compact = compact;
            node.spring = spring;
            if (node.motion.value)
                (void)context.session().motion().request(node.motion);
        }
        return Ok(empty {});
    }
};
}

export [[vui::compose]]
auto playback_popup(cx::Element panel, cx::NodeRef anchor, Size size, Size compact, Scalar top,
                    bool expanded, cx::State<bool> retained, mat::ClickAction close) -> cx::Element {
    cx::PopupOptions options;
    options.presentation = cx::PopupPresentation::Overlay;
    options.backdrop = { 0, 0, 0, 0 };
    options.placement = Some(cx::PopupPlacement {
        .anchor = anchor,
        .position = cx::Action<vui::Point(vui::Rect, vui::Rect, Size)> { [top](vui::Rect bounds, vui::Rect area, Size measured) {
            const auto x = bounds.x + (bounds.width - measured.width) / 2;
            return vui::Point { max(area.x + 4, min(x, area.x + area.width - measured.width - 4)),
                                max(bounds.y, area.y + top) };
        } },
    });
    auto surface = cx::native(vui::LayoutKind::Stack,
                              { .style = { .opacity = 0, .enabled = expanded },
                                .modifier = cx::Modifier {}.size(size).then(Reveal { retained, size, compact, expanded, mat::current_theme().motion.fast_effects }) },
                              cx::elements({ rstd::move(panel) }));
    return cx::popup(rstd::move(surface), [close](vui::PopupCloseReason) {
        close();
    },
                     rstd::move(options));
}
} // namespace waywallen::vui_ui
