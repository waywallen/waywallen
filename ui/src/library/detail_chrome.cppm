export module waywallen.vui_ui:library.detail_chrome;
import :l10n.library;
import :icons.slots;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
constexpr Scalar action_size = 38;
}

export [[vui::compose]]
auto detail_icon(mat::VectorIcon glyph, String caption, mat::ClickAction click, bool enabled = true) -> cx::Element {
    auto icon = mat::icon_button({
                                     .label    = caption.clone(),
                                     .on_click = click,
                                     .enabled  = enabled,
                                     .size     = mat::ButtonSize::ExtraSmall,
                                     .content  = icons::slot(glyph),
                                 })
                    .style(NodeStyleBuilder {}.width(action_size).height(action_size).build());
    return mat::tooltip_box({
        .anchor  = rstd::move(icon),
        .options = { .enabled = enabled },
        .content = mat::TooltipContent { [caption = rstd::move(caption)](const mat::TooltipScope&) {
            return mat::plain_tooltip({ .label = caption.clone() });
        } },
    });
}

export auto detail_action(ref<str> key, mat::VectorIcon glyph, String caption, mat::ClickAction click, bool enabled = true)
    -> mat::ButtonGroupItem {
    return { cx::Key { key },
             mat::ButtonGroupItemSlot { [glyph, caption = caption.clone(), click, enabled](
                                            const mat::ButtonGroupItemScope&) {
                 return detail_icon(glyph, caption.clone(), click, enabled);
             } },
             mat::ButtonGroupMenuSlot {
                 [glyph, caption = rstd::move(caption), click, enabled](mat::ClickAction dismiss) {
                     return mat::legacy_dropdown_menu_item({
                         .slots = { .label = caption.clone(), .leading = Some(icons::slot(glyph)) },
                         .on_click = mat::ClickAction { [dismiss, click] {
                             dismiss();
                             click();
                         } },
                         .options  = { .enabled = enabled },
                     });
                 } },
             { .preferred_width = action_size, .compression_limit = 0, .enabled = enabled } };
}

export [[vui::compose]]
auto detail_action_bar(Vec<mat::ButtonGroupItem> actions) -> cx::Element {
    const auto width = action_size * actions.len().to_primitive();
    return mat::button_group({
                                 .key                = cx::Key { "detail-actions"_str },
                                 .items              = rstd::move(actions),
                                 .gap                = Some(Scalar(0)),
                                 .expanded_ratio     = 0,
                                 .overflow_indicator = Some(
                                     mat::ButtonGroupOverflowSlot { [](mat::ClickAction reveal) {
                                         return detail_icon(icons::more_vert(),
                                                            l10n::library::detail_more(),
                                                            reveal);
                                     } }),
                             })
        .style(NodeStyleBuilder {}.width(width).horizontal(Alignment::End).build());
}

export auto detail_tag(ref<str> caption, const mat::Theme& theme) -> cx::Element {
    const auto type = theme.typography.get(mat::TypographyRole::LabelSmall);
    const auto height = type.line_height + Scalar(6);
    auto format = type.format();
    format.wrap = vui::TextWrap::None;
    auto inset = [] {
        return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder{}.width(8).build());
    };
    return cx::Row{inset(), cx::text(caption).format(format).color(theme.colors.on_primary_container)
        .style(NodeStyleBuilder{}.vertical(Alignment::Center).build()), inset()}
        .style(NodeStyleBuilder{}.height(height).radius(height / 2)
            .background(theme.colors.primary_container).hit_test_visible(false).build());
}
}
