export module waywallen.vui_ui:library.card_badges;
import :library.model;
import :icons.slots;
import :l10n.library;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Scalar;
using vui::Size;
using vui::LayoutMeasureContext;
using vui::LayoutArrangeContext;
using vui::LayoutConstraints;
using vui::UiError;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
constexpr auto gap = Scalar(4);

template <class T>
auto prepare_layout(const T &layout, cx::PrepareContext &context, Option<vui::UiId> previous,
                    vui::NodeStyle style) -> cx::ComposeResult<vui::UiNodeRef> {
    const auto node = previous ? context.edit().existing(*previous)
                               : context.edit().create(vui::LayoutKind::Custom, style);
    context.style(node, style);
    context.edit().layout(node, layout);
    return Ok(node);
}

struct CardMarkers {
    Size size;
    Scalar badge_cap;
    bool labels, update, hidden;

    auto measure(LayoutMeasureContext &context, LayoutConstraints) -> Result<Size, UiError> {
        usize index {};
        Scalar occupied {};
        if (labels) {
            auto row = context.measure_child(index++, { Some(badge_cap), Some(size.height) });
            if (!row)
                return Err(row.unwrap_err());
            if (row->width > 0)
                occupied = row->width + 5;
        }
        if (update) {
            auto pill = context.measure_child(index++, { Some(max(Scalar(0), size.width - 12 - occupied)), Some(Scalar(24)) });
            if (!pill)
                return Err(pill.unwrap_err());
        }
        if (hidden) {
            auto icon = context.measure_child(index, { Some(Scalar(32)), Some(Scalar(32)) });
            if (!icon)
                return Err(icon.unwrap_err());
        }
        return Ok(size);
    }

    auto arrange(LayoutArrangeContext &context, Size box) -> Result<empty, UiError> {
        usize index {};
        auto place_at_end = [&](Scalar edge, Scalar top) -> Result<empty, UiError> {
            auto desired = context.desired_child(index);
            if (!desired)
                return Err(desired.unwrap_err());
            return context.place_child(index++,
                                       { { box.width - edge - desired->width, top, desired->width, desired->height }, *desired, {} });
        };
        if (labels) {
            auto placed = place_at_end(5, 5);
            if (!placed)
                return placed;
        }
        if (update) {
            auto placed = place_at_end(6, hidden ? 42 : 6);
            if (!placed)
                return placed;
        }
        if (hidden)
            return place_at_end(8, 8);
        return Ok(empty {});
    }

    auto prepare(cx::PrepareContext &context, Option<vui::UiId> previous, vui::NodeStyle style)
        -> cx::ComposeResult<vui::UiNodeRef> {
        return prepare_layout(*this, context, previous, style);
    }
};

auto marker_label(ref<str> text, vui::Color fg, vui::Color bg, Scalar height, Scalar inset, Scalar radius)
    -> cx::Element {
    auto value = mat::text({
                               .value = String::make(text),
                               .role = mat::TypographyRole::LabelSmall,
                               .color = Some(vui::Color(fg)),
                               .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
                               .max_lines = Some(vui::Index(1)),
                               .overflow = Some(vui::TextOverflow::Ellipsis),
                               .wrap = Some(vui::TextWrap::WordOrCharacter),
                           })
                     .align_y(Alignment::Center)
                     .hit_test_visible(false);
    return cx::intrinsic_inset(
               rstd::move(value),
               { .horizontal = inset, .height = Some(Scalar(height)), .ceil_content_width = true })
        .modifier(cx::Modifier {}.background(bg, radius))
        .hit_test_visible(false);
}

auto hidden_mark(const mat::Theme &theme) -> cx::Element {
    auto background =
        cx::stack({ .modifier = cx::Modifier {}.size(26, 26).background(theme.colors.secondary_container, 13),
                    .hit_test_visible = false },
                  {})
            .align_x(Alignment::Center)
            .align_y(Alignment::Center);
    auto glyph = icons::render(icons::visibility_off(), 20, theme.colors.on_secondary_container);
    return cx::stack(
        { .modifier = cx::Modifier {}.size(32, 32).background(theme.colors.secondary, 16), .hit_test_visible = false },
        { rstd::move(background), rstd::move(glyph) });
}
} // namespace

export auto wallpaper_badges(const l10n::library::Messages &words, Size size,
                             const WallpaperRecord &row, rstd::slice<String> labels,
                             const mat::Theme &theme) -> cx::Element {
    const auto cap = max(Scalar(0), size.width - (row.update_available ? min(Scalar(120), size.width / 2) + 12 : 10));
    const bool show_labels = !labels.is_empty() && cap > 0;
    if (!show_labels && !row.update_available && !row.hidden)
        return {};
    Vec<cx::Element> children;
    if (show_labels) {
        const auto height = Scalar(f64(theme.typography.get(mat::TypographyRole::LabelSmall).line_height)
                                       .ceil()
                                       .to_primitive()) +
                            2;
        Vec<cx::Element> strip;
        for (const auto &text : labels)
            strip.push(marker_label(text.as_str(), { 1, 1, 1, 1 }, { 0, 0, 0, .26f }, height, 4, 4));
        children.push(cx::trailing_clip_row(rstd::move(strip), gap).hit_test_visible(false));
    }
    if (row.update_available) {
        auto label = words.info_update_available();
        children.push(marker_label(
            label.as_str(),
            theme.colors.on_tertiary_container,
            theme.colors.tertiary_container,
            24,
            8,
            12));
    }
    if (row.hidden)
        children.push(hidden_mark(theme));
    return cx::element(CardMarkers { size, cap, show_labels, row.update_available, row.hidden },
                       { .style = { .hit_test_visible = false }, .modifier = cx::Modifier {}.size(size) },
                       rstd::move(children));
}
} // namespace waywallen::vui_ui
