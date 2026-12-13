export module waywallen.vui_ui:displays.canvas_draft;
import :displays.canvas_commands;
import :presentation.targets;
import rstd;

using namespace rstd::prelude;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::rc::Rc;
using rstd::rc::make_rc;
using rstd::sync::Arc;

namespace waywallen::vui_ui::displays {
export struct CanvasDraftMember {
    CanvasMemberEdit requested;
    TargetRect effective;
    Option<TargetSize> minimum;
    Vec<u64> display_ids;

    auto clone() const -> CanvasDraftMember {
        return { requested.clone(), effective, minimum.clone(), display_ids.clone() };
    }
};

export struct CanvasBounds {
    double left {}, top {}, right {}, bottom {};
    bool present {};

    void include(TargetRect rect) {
        const auto x = double(rect.x.to_primitive()), y = double(rect.y.to_primitive());
        const auto x2 = x + max(1u, rect.width.to_primitive()), y2 = y + max(1u, rect.height.to_primitive());
        left = present ? min(left, x) : x;
        top = present ? min(top, y) : y;
        right = present ? max(right, x2) : x2;
        bottom = present ? max(bottom, y2) : y2;
        present = true;
    }
};

export struct CanvasMemberPosition {
    double x {}, y {};
    bool snap_x {}, snap_y {};
};

namespace {
auto rounded_ratio(u32 extent, u32 numerator, u32 denominator) -> u32 {
    const auto base = max(denominator, u32(1));
    auto size = (u64(extent.to_primitive()) * u64(numerator.to_primitive()) + u64(base.to_primitive()) / u64(2)) / u64(base.to_primitive());
    return u32(min(max(size, u64(1)), u64(0xffff'ffff)).to_primitive());
}

auto authored_rect(const TargetCanvasMember &member) -> TargetRect {
    if (member.rect)
        return *member.rect;
    if (member.effective_rect)
        return *member.effective_rect;
    return { i32 {}, i32 {}, u32(1920), u32(1080) };
}

auto preview(CanvasDraftMember &member) -> void {
    auto rect = member.requested.rect;
    if (member.minimum) {
        const auto minimum = *member.minimum;
        rect.width = max(rect.width, minimum.width);
        rect.height = member.requested.aspect_locked ? rounded_ratio(rect.width, minimum.height, minimum.width)
                                                     : max(rect.height, minimum.height);
    }
    member.effective = rect;
}

auto grid_coordinate(double value, bool snapped = false) -> i32 {
    if (!snapped)
        value = __builtin_floor(value / 10 + .5) * 10;
    return i32(int(min(max(value, -2147483648.), 2147483647.)));
}
}

export struct CanvasDraft {
    using Ptr = Rc<const CanvasDraft>;
    Arc<TargetCanvas> source, observed;
    String name;
    Vec<CanvasDraftMember> members;

    static auto begin(Arc<TargetCanvas> source) -> Ptr {
        auto draft = make_rc<CanvasDraft>(CanvasDraft { source.clone(), source.clone(), source->name.clone() });
        for (const auto &member : source->members) {
            const auto configured = authored_rect(member);
            draft.get()->members.push(CanvasDraftMember {
                { member.settings_key.clone(), configured, member.aspect_locked },
                member.effective_rect ? *member.effective_rect : configured,
                member.minimum_scale_to.clone(),
                member.display_ids.clone() });
        }
        return rstd::move(draft).to_const();
    }

    auto clone() const -> CanvasDraft {
        Vec<CanvasDraftMember> copy;
        for (const auto &member : members)
            copy.push(member.clone());
        return { source.clone(), observed.clone(), name.clone(), rstd::move(copy) };
    }

    auto is_dirty() const -> bool {
        if (name.as_str() != source->name.as_str() || members.len() != source->members.len())
            return true;
        for (auto i = usize {}; i < members.len(); ++i) {
            const auto &active = members[i].requested;
            const auto &saved = source->members[i];
            if (active.settings_key.as_str() != saved.settings_key.as_str() ||
                active.rect != authored_rect(saved) || active.aspect_locked != saved.aspect_locked)
                return true;
        }
        return false;
    }

    auto configure(ref<str> key, bool horizontal, u32 amount) -> bool {
        for (auto &member : members) {
            if (member.requested.settings_key.as_str() != key)
                continue;
            auto &rect = member.requested.rect;
            TargetSize authored { rect.width, rect.height };
            for (const auto &previous : source->members) {
                if (previous.settings_key.as_str() != key)
                    continue;
                const auto saved = authored_rect(previous);
                authored = { saved.width, saved.height };
                break;
            }
            const auto minimum = member.minimum.clone().unwrap_or(authored);
            const auto before = rect;
            if (horizontal) {
                rect.width = max(amount, minimum.width);
                rect.height = member.requested.aspect_locked
                                  ? rounded_ratio(rect.width, minimum.height, minimum.width)
                                  : max(rect.height, minimum.height);
            } else {
                rect.height = max(amount, minimum.height);
                rect.width = member.requested.aspect_locked
                                 ? rounded_ratio(rect.height, minimum.width, minimum.height)
                                 : max(rect.width, minimum.width);
            }
            if (before == rect)
                return false;
            preview(member);
            return true;
        }
        return false;
    }

    auto set_lock(ref<str> key, bool locked) -> bool {
        for (auto &member : members) {
            if (member.requested.settings_key.as_str() != key || member.requested.aspect_locked == locked)
                continue;
            member.requested.aspect_locked = locked;
            preview(member);
            return true;
        }
        return false;
    }

    auto bounds() const -> CanvasBounds {
        CanvasBounds value;
        for (const auto &member : members)
            value.include(member.effective);
        return value;
    }

    auto add_display_at_edge(const TargetDisplay &display, double pointer_x) -> bool {
        const auto key = display.settings_key.is_empty() ? display.name.as_str() : display.settings_key.as_str();
        if (key->is_empty() || (!display.canvas_id.is_empty() && display.canvas_id.as_str() != source->id.as_str()))
            return false;
        for (const auto &member : members)
            if (member.requested.settings_key.as_str() == key)
                return false;
        const auto width = display.width != u32 {} ? display.width : u32(1920);
        const auto height = display.height != u32 {} ? display.height : u32(1080);
        const auto box = bounds();
        const auto x = !box.present ? 0 : pointer_x < (box.left + box.right) * .5 ? box.left - width.to_primitive()
                                                                                  : box.right;
        const TargetRect rect { grid_coordinate(x), grid_coordinate(box.top), width, height };
        Vec<u64> ids;
        ids.push(u64(display.id));
        members.push({ { String::make(key), rect, true }, rect, Some(TargetSize { width, height }), rstd::move(ids) });
        return true;
    }

    auto snapped_position(ref<str> key, double x, double y, double threshold) const -> CanvasMemberPosition {
        const CanvasDraftMember *target {};
        for (const auto &member : members)
            if (member.requested.settings_key.as_str() == key) {
                target = &member;
                break;
            }
        if (!target)
            return { x, y };
        const auto width = double(target->effective.width.to_primitive());
        const auto height = double(target->effective.height.to_primitive());
        CanvasMemberPosition result { x, y };
        auto dx = threshold + 1, dy = threshold + 1;
        const auto consider = [threshold](double center, double candidate, double &distance, double &position, bool &snapped) {
            const auto gap = __builtin_fabs(center - candidate);
            if (gap > threshold || gap >= distance)
                return;
            distance = gap;
            position = candidate;
            snapped = true;
        };
        for (const auto &member : members) {
            if (&member == target)
                continue;
            const auto &rect = member.effective;
            const auto left = double(rect.x.to_primitive()), top = double(rect.y.to_primitive());
            const auto right = left + rect.width.to_primitive(), bottom = top + rect.height.to_primitive();
            consider(x, left, dx, result.x, result.snap_x);
            consider(x, right, dx, result.x, result.snap_x);
            consider(x, left - width, dx, result.x, result.snap_x);
            consider(x, right - width, dx, result.x, result.snap_x);
            consider(y, top, dy, result.y, result.snap_y);
            consider(y, bottom, dy, result.y, result.snap_y);
            consider(y, top - height, dy, result.y, result.snap_y);
            consider(y, bottom - height, dy, result.y, result.snap_y);
        }
        return result;
    }

    auto move_member(ref<str> key, double x, double y, double threshold) -> bool {
        const auto position = snapped_position(key, x, y, threshold);
        const auto next_x = grid_coordinate(position.x, position.snap_x);
        const auto next_y = grid_coordinate(position.y, position.snap_y);
        for (auto &member : members) {
            auto &rect = member.requested.rect;
            if (member.requested.settings_key.as_str() != key || (rect.x == next_x && rect.y == next_y))
                continue;
            rect.x = next_x;
            rect.y = next_y;
            member.effective.x = next_x;
            member.effective.y = next_y;
            return true;
        }
        return false;
    }

    auto move_member_by(ref<str> key, double dx, double dy, double threshold) -> bool {
        for (const auto &member : members) {
            if (member.requested.settings_key.as_str() != key)
                continue;
            return move_member(key, double(member.effective.x.to_primitive()) + dx, double(member.effective.y.to_primitive()) + dy, threshold);
        }
        return false;
    }

    auto remove_member(ref<str> key) -> bool {
        for (usize i {}; i < members.len(); ++i) {
            if (members[i].requested.settings_key.as_str() != key)
                continue;
            (void)members.remove(i);
            return true;
        }
        return false;
    }

    auto reset_size(ref<str> key) -> bool {
        for (auto &member : members) {
            if (member.requested.settings_key.as_str() != key || !member.minimum)
                continue;
            auto &rect = member.requested.rect;
            const auto minimum = *member.minimum;
            if (rect.width == minimum.width && rect.height == minimum.height)
                return false;
            rect.width = minimum.width;
            rect.height = minimum.height;
            preview(member);
            return true;
        }
        return false;
    }

    auto rename(String label) -> bool {
        if (name.as_str() == label.as_str())
            return false;
        name = rstd::move(label);
        return true;
    }

    auto input() const -> CanvasIntent {
        Vec<CanvasMemberEdit> values;
        for (const auto &member : members)
            values.push(member.requested.clone());
        return { CanvasOperation::Update, source->id.clone(), name.clone(), source->revision, rstd::move(values) };
    }

    auto with_runtime(Arc<TargetCanvas> latest) const -> Ptr {
        auto next = make_rc<CanvasDraft>(clone());
        for (auto &member : next.get()->members) {
            for (const auto &current : latest->members) {
                if (current.settings_key.as_str() != member.requested.settings_key.as_str())
                    continue;
                member.minimum = current.minimum_scale_to.clone();
                member.display_ids = current.display_ids.clone();
                preview(member);
                break;
            }
        }
        next.get()->observed = rstd::move(latest);
        return rstd::move(next).to_const();
    }
};
}
