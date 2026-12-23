export module waywallen.vui_ui:window.playback_progress;
import :playlists.feed;
import rstd;
import vui;
import vui.compose;
import vui.material3;

using namespace rstd::prelude;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::time::Instant;
using vui::Color;
using vui::Scalar;
using vui::Serial;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
struct ProgressTicker {
    struct Node {
        static constexpr bool observes_layout = true;
        static constexpr bool auto_invalidate = false;
        PlaylistTiming timing;
        cx::State<mat::ProgressValue> value;
        vui::MotionId motion;
        bool visible {};

        auto sample(vui::MotionContext &context, vui::FrameTiming frame) -> Result<vui::MotionStatus, vui::MotionError> {
            if (!visible || timing.interval_secs == u32())
                return Ok(vui::MotionStatus::Idle);
            const auto progress = timing.progress(Instant::now());
            if (value.set({ .progress = progress }).is_err())
                return Err(vui::MotionError::Unavailable);
            if (progress >= 1)
                return Ok(vui::MotionStatus::Idle);
            // About half a pixel per update at title-bar size.
            const auto period = Serial(timing.interval_secs.to_primitive()) * 1'000'000'000 / 128;
            const auto delay = min(Serial(30'000'000'000), max(Serial(125'000'000), period));
            auto tick = context.request_tick(frame.now_ns + min(delay, ~Serial {} - frame.now_ns));
            if (!tick)
                return Err(tick.unwrap_err());
            return Ok(vui::MotionStatus::Running);
        }

        auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> weak) -> cx::ComposeResult<cx::EffectLease> {
            auto &runtime = context.session().motion();
            auto registration = runtime.bind(weak.clone(), { .notify_end = false });
            if (!registration)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(vui::UiError::Limit)));
            motion = registration->id;
            auto geometry = context.on_layout_changed([weak = rstd::move(weak), &runtime](const Option<vui::ModifierCoordinates> &coordinates) {
                const bool visible = coordinates && coordinates->visible_bounds;
                if (auto live = weak.upgrade(); live && live->get()->visible != visible) {
                    live->get()->visible = visible;
                    (void)runtime.request(live->get()->motion);
                }
            });
            if (!geometry)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(geometry.unwrap_err())));
            return Ok(cx::EffectLease([layout = geometry.unwrap(), binding = registration.unwrap().binding]() mutable {
                layout.disconnect();
                binding.disconnect();
            }));
        }
    };

    PlaylistTiming timing;
    cx::State<mat::ProgressValue> value;

    auto create() const -> cx::ComposeResult<Node> { return Ok(Node { timing, value }); }
    auto update(Node &node, cx::BehaviorContext &context) const -> cx::ComposeResult<empty> {
        if (node.timing != timing || node.value.value().id() != value.value().id()) {
            node.timing = timing;
            node.value = value;
            if (node.visible)
                (void)context.session().motion().request(node.motion);
        }
        return Ok(empty {});
    }
};
} // namespace

export [[vui::compose]]
auto playback_progress(PlaylistTiming timing, bool circular, Scalar extent, Color accent) -> cx::Element {
    const auto value = cx::state(mat::ProgressValue { .progress = timing.progress(Instant::now()) });
    mat::ProgressIndicatorOptions options {
        .extent = Some(Scalar(extent)),
        .thickness = Some(Scalar(circular ? 2 : 3)),
        .gap = Some(Scalar(0)),
        .stop_size = Some(Scalar(0)),
        .color = Some(Color(accent)),
        .track_color = Some(Color { 1, 1, 1, 1 }.opacity(.22f)),
        .animate = false,
        .live_value = value.value(),
    };
    auto indicator = circular ? mat::circular_progress_indicator(rstd::move(options))
                              : mat::linear_progress_indicator(rstd::move(options));
    return rstd::move(indicator).behavior(ProgressTicker { timing, value });
}
} // namespace waywallen::vui_ui
