export module waywallen.vui_ui:library.detail_chrome;
import :l10n.library;
import :icons.slots;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
constexpr Scalar action_size = 38;
}

export [[vui::compose]]
auto detail_icon(mat::VectorIcon glyph, String caption, mat::ClickAction click, bool enabled = true) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(caption),
        .on_click = click,
        .enabled = enabled,
        .size = mat::ButtonSize::ExtraSmall,
        .modifier = cx::Modifier {}.size(action_size, action_size),
        .tooltip = mat::label_tooltip({ .enabled = enabled }),
        .content = icons::slot(glyph),
    });
}

export auto detail_action(ref<str> key, mat::VectorIcon glyph, String caption, mat::ClickAction click, bool enabled = true)
    -> mat::ButtonGroupItem {
    return {
        cx::Key { key },
        [glyph, caption = caption.clone(), click, enabled](const mat::ButtonGroupItemScope &) {
            return detail_icon(glyph, caption.clone(), click, enabled);
        },
        [glyph, caption = rstd::move(caption), click, enabled](const mat::MenuItemScope &menu) {
            return mat::legacy_dropdown_menu_item({
                .slots = { .label = caption.clone(), .leading = Some(icons::slot(glyph)) },
                .on_click = menu.on_select(click, mat::DismissOrder::BeforeAction),
                .options = { .enabled = enabled, .right_to_left = menu.right_to_left },
            });
        },
        { .preferred_width = action_size, .compression_limit = 0, .enabled = enabled },
    };
}

export [[vui::compose]]
auto detail_action_bar(Vec<mat::ButtonGroupItem> actions) -> cx::Element {
    const auto width = action_size * actions.len().to_primitive();
    return mat::button_group({
                                 .key = cx::Key { "detail-actions"_str },
                                 .items = rstd::move(actions),
                                 .gap = Some(Scalar(0)),
                                 .expanded_ratio = 0,
                                 .overflow_indicator = Some(
                                     mat::ButtonGroupOverflowSlot { [](mat::ClickAction reveal) {
                                         return detail_icon(icons::more_vert(),
                                                            l10n::library::detail_more(),
                                                            reveal);
                                     } }),
                             })
        .modifier(cx::Modifier {}.width(width))
        .align_x(Alignment::End);
}

export auto detail_tag(ref<str> caption, const mat::Theme &theme) -> cx::Element {
    const auto type = theme.typography.get(mat::TypographyRole::LabelSmall);
    const auto height = type.line_height + Scalar(6);
    auto text = mat::text({
        .value = String::make(caption),
        .role = mat::TypographyRole::LabelSmall,
        .color = Some(vui::Color(theme.colors.on_primary_container)),
        .wrap = Some(vui::TextWrap::None),
    });
    return cx::row(
        { .modifier = cx::Modifier {}.height(height).background(theme.colors.primary_container, height / 2).padding(vui::Insets { 8, 0, 8, 0 }),
          .vertical = Some(Alignment::Center),
          .hit_test_visible = false },
        { rstd::move(text) });
}
}
