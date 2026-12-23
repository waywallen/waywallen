export module waywallen.vui_ui:library.detail_property_divider;
import rstd;
import vui;
import vui.compose;
import vui.material3;

using namespace rstd::prelude;
using vui::Color;
using vui::Scalar;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
struct DriftLine {
    vui::Path path;
    vui::PathStroke stroke;
    Scalar period;

    static auto make(Scalar width, Scalar y, Scalar dash, Scalar period) -> DriftLine {
        const vui::PathCommand line[] {
            { vui::PathVerb::Move, { -period, y } },
            { vui::PathVerb::Line, { width, y } },
        };
        const Scalar intervals[] { dash, period - dash };
        return { vui::Path::create(slice<vui::PathCommand>::from_array(line)).unwrap(),
                 { .width = 4, .dashes = Some(vui::StrokeDash::create(slice<Scalar>::from_array(intervals)).unwrap()) },
                 period };
    }

    void draw(vui::Canvas &canvas, const vui::Gradient &fade, Color color, Scalar progress) const {
        const auto offset = progress * period;
        canvas.save();
        canvas.transform({ .tx = offset });
        canvas.stroke_path(path, vui::GradientPaint(fade, { .tx = -offset }, color), stroke);
        canvas.restore();
    }
};

struct DriftPattern {
    Scalar width;
    DriftLine upper, lower;
    vui::Gradient fade;

    static auto make(Scalar width) -> DriftPattern {
        constexpr Color white { 1, 1, 1, 1 };
        constexpr vui::GradientStop stops[] {
            { 0, white, 0 },
            { .14, white, .3f },
            { .86, white, .3f },
            { 1, white, 0 },
        };
        return { width, DriftLine::make(width, 7, 2, 6), DriftLine::make(width, 16, 5, 12), vui::Gradient::linear({ 0, 0 }, { width, 0 }, slice<vui::GradientStop>::from_array(stops)).unwrap() };
    }
};

struct [[pmacro::derive("rstd::PartialEq")]] HarmonicDrift {
    struct Node {
        static constexpr bool observes_layout = true;
        Color color;
        vui::UiId target;
        bool visible {};
        Scalar progress {};
        Option<DriftPattern> pattern;

        auto sample(vui::MotionContext &context, vui::FrameTiming) -> Result<vui::MotionStatus, vui::MotionError> {
            if (!visible)
                return Ok(vui::MotionStatus::Idle);
            constexpr vui::Serial period = 3'000'000'000;
            progress = Scalar(context.now_ns() % period) / period;
            if (auto result = context.invalidate_paint(target); !result)
                return Err(result.unwrap_err());
            if (auto result = context.request_frame(); !result)
                return Err(result.unwrap_err());
            return Ok(vui::MotionStatus::Running);
        }

        auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> weak) -> cx::ComposeResult<cx::EffectLease> {
            target = context.target();
            auto &runtime = context.session().motion();
            auto motion = runtime.bind(weak.clone(), { .notify_end = false });
            if (!motion)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(vui::UiError::Limit)));
            auto geometry = context.on_layout_changed([weak = rstd::move(weak), &runtime, id = motion->id](
                                                          const Option<vui::ModifierCoordinates> &coordinates) {
                const bool visible = coordinates && coordinates->visible_bounds;
                if (auto live = weak.upgrade(); live && live->get()->visible != visible) {
                    live->get()->visible = visible;
                    (void)runtime.request(id);
                }
            });
            if (!geometry)
                return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(geometry.unwrap_err())));
            return Ok(cx::EffectLease([layout = geometry.unwrap(), binding = motion.unwrap().binding]() mutable {
                layout.disconnect();
                binding.disconnect();
            }));
        }

        auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
            auto &paint = context.paint();
            const auto width = paint.size().width;
            if (width > 0) {
                if (!pattern || pattern->width != width)
                    pattern = Some(DriftPattern::make(width));
                pattern->upper.draw(paint.canvas(), pattern->fade, color, progress);
                pattern->lower.draw(paint.canvas(), pattern->fade, color, progress);
            }
            return Ok(empty {});
        }
    };

    Color color;
    auto create() const -> cx::ComposeResult<Node> { return Ok(Node { .color = color }); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state.color = color;
        return Ok(empty {});
    }
};

export [[vui::compose]] auto property_divider(bool harmonic_drift, Color color) -> cx::Element {
    if (!harmonic_drift)
        return vui::material3::horizontal_divider({ .color = Some(color) });
    return cx::native(vui::LayoutKind::Leaf)
        .modifier(cx::Modifier {}.height(22))
        .align_x(vui::Alignment::Stretch)
        .hit_test_visible(false)
        .behavior(HarmonicDrift { color });
}
} // namespace waywallen::vui_ui
