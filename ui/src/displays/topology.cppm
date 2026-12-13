export module waywallen.vui_ui:displays.topology;
import :displays.canvas_draft;
import :presentation.targets;
import rstd;
import vui;

using namespace rstd::prelude;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Scalar;

namespace waywallen::vui_ui::displays {
export inline constexpr Scalar canvas_inset_x = 24;
export inline constexpr Scalar canvas_inset_y = 16;
export inline constexpr Scalar canvas_header = 36;
export inline constexpr Scalar canvas_padding = 8;

export struct Tile {
    const TargetDisplay *display {};
    const TargetCanvas *canvas {};
    const CanvasDraft *draft {};
    vui::Rect logical;
    Scalar canvas_origin_x {}, canvas_origin_y {};

    auto vertical_title() const -> bool { return canvas && logical.height > logical.width; }
    auto left_decoration() const -> Scalar { return canvas ? canvas_padding + (vertical_title() ? canvas_header : 0) : 0; }
    auto right_decoration() const -> Scalar { return canvas ? canvas_padding : 0; }
};

export struct Topology {
    Vec<Tile> tiles;
    Scalar width {}, height {}, decoration {};
    bool canvases {}, horizontal_canvas {};

    auto drawing_area(vui::Size inner) const -> vui::Rect {
        // The canvas actions occupy the first row. Header and frame insets remain in DIPs.
        const auto inset = canvases ? canvas_padding : Scalar {};
        const auto top = 48 + 12 + (horizontal_canvas ? canvas_header : 0) + inset;
        return { 0, top, inner.width, max(Scalar(1), inner.height - top - inset) };
    }

    auto scale(vui::Rect drawing) const -> Scalar {
        return min(max(Scalar(1), drawing.width - decoration) / max(Scalar(1), width),
                   drawing.height / max(Scalar(1), height));
    }
};

namespace {
auto extent(TargetSize size) -> double { return double(size.width.to_primitive()) * double(size.height.to_primitive()); }

auto fallback_canvas_extent(const TargetSnapshot &snapshot) -> TargetSize {
    Option<TargetSize> smallest;
    for (const auto &display : snapshot.displays) {
        if (display->width == u32 {} || display->height == u32 {})
            continue;
        TargetSize size { display->width, display->height };
        if (!smallest || extent(size) < extent(*smallest))
            smallest = Some(size);
    }
    return smallest.unwrap_or(TargetSize { u32(1280), u32(720) });
}

auto assigned(const TargetDisplay &display, const TargetSnapshot &snapshot, const CanvasDraft *active) -> bool {
    auto key = display.settings_key.is_empty() ? display.name.as_str() : display.settings_key.as_str();
    for (const auto &canvas : snapshot.canvases) {
        if (active && active->source->id.as_str() == canvas->id.as_str()) {
            for (const auto &member : active->members)
                if (member.requested.settings_key.as_str() == key)
                    return true;
        } else {
            for (const auto &member : canvas->members)
                if (member.settings_key.as_str() == key)
                    return true;
        }
    }
    return false;
}
}

export auto canvas_member_rect(const TargetCanvasMember &member) -> const TargetRect * {
    if (member.effective_rect)
        return &*member.effective_rect;
    if (member.rect)
        return &*member.rect;
    return nullptr;
}

export auto display_for(const TargetCanvasMember &member, const TargetSnapshot &snapshot) -> const TargetDisplay * {
    for (auto id : member.display_ids)
        if (const auto *display = snapshot.find_display(id))
            return display;
    return nullptr;
}

export auto topology(const TargetSnapshot &snapshot, const CanvasDraft *active = nullptr) -> Topology {
    Topology result;
    const auto fallback = fallback_canvas_extent(snapshot);
    Scalar next_x {};
    const auto append = [&](Tile tile) {
        tile.logical.x = next_x;
        // Keep the original 80-pixel gap in source coordinates, before scaling.
        next_x += tile.logical.width + 80;
        result.width = max(result.width, tile.logical.x + tile.logical.width);
        result.height = max(result.height, tile.logical.height);
        result.decoration += tile.left_decoration() + tile.right_decoration();
        result.canvases |= bool(tile.canvas);
        result.horizontal_canvas |= tile.canvas && !tile.vertical_title();
        result.tiles.push(rstd::move(tile));
    };
    for (const auto &canvas : snapshot.canvases) {
        auto *draft = active && active->source->id.as_str() == canvas->id.as_str() ? active : nullptr;
        auto width = Scalar(fallback.width.to_primitive());
        auto height = Scalar(fallback.height.to_primitive());
        Scalar origin_x {}, origin_y {};
        if (draft ? !draft->members.is_empty() : !canvas->members.is_empty()) {
            CanvasBounds bounds;
            if (draft) {
                bounds = draft->bounds();
            } else {
                for (const auto &member : canvas->members)
                    if (const auto *rect = canvas_member_rect(member))
                        bounds.include(*rect);
            }
            if (bounds.present) {
                origin_x = Scalar(bounds.left);
                origin_y = Scalar(bounds.top);
                width = Scalar(bounds.right - bounds.left);
                height = Scalar(bounds.bottom - bounds.top);
            } else if (canvas->extent) {
                origin_x = Scalar(canvas->extent->x.to_primitive());
                origin_y = Scalar(canvas->extent->y.to_primitive());
                width = max(Scalar(1), Scalar(canvas->extent->width.to_primitive()));
                height = max(Scalar(1), Scalar(canvas->extent->height.to_primitive()));
            }
        }
        append({ .canvas = &*canvas, .draft = draft, .logical = { 0, 0, width, height }, .canvas_origin_x = origin_x, .canvas_origin_y = origin_y });
    }
    for (const auto &display : snapshot.displays) {
        if (assigned(*display, snapshot, active))
            continue;
        append({ .display = &*display, .logical = { 0, 0, max(Scalar(1), Scalar(display->width.to_primitive())), max(Scalar(1), Scalar(display->height.to_primitive())) } });
    }
    return result;
}
}
