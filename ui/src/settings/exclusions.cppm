export module waywallen.vui_ui:settings.exclusions;
import :icons.slots;
import :l10n.settings_exclusions;
import :presentation.targets;
import :settings.exclusions_model;
import :settings.page_feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Color;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui
{
namespace {
namespace words = l10n::settings_exclusions;
using Role = mat::TypographyRole;

auto label(String text, Role role, const mat::Theme& theme, Color color, bool wrap = true) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = wrap ? vui::TextWrap::WordOrCharacter : vui::TextWrap::None;
    return cx::text(text.as_str()).format(format).color(color);
}

auto inset(Scalar width, Scalar height) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder{}.width(width).height(height)
        .hit_test_visible(false).build());
}

[[vui::compose]] auto type_label(WindowExclusionType type) -> String {
    return type == WindowExclusionType::ApplicationId ? words::application_id() : words::window_title();
}

[[vui::compose]] auto type_tag(WindowExclusionType type, const mat::Theme& theme) -> cx::Element {
    auto ink = label(type_label(type), Role::LabelSmall, theme, theme.colors.on_primary_container, false);
    return cx::Row{inset(8, 0), cx::Column{inset(0, 3), rstd::move(ink), inset(0, 3)}, inset(8, 0)}
        .style(NodeStyleBuilder{}.background(theme.colors.primary_container).radius(16)
            .vertical(Alignment::Center).hit_test_visible(false).build());
}

[[vui::compose]]
auto exclusion_row(String value, WindowExclusionBucket bucket, bool enabled, bool first, bool last,
                   cx::Action<void(SettingsEdit)> edit, const mat::Theme& theme) -> cx::Element {
    const auto pattern = make_rc<String>(rstd::move(value));
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shapes = mat::list_item_shapes(theme);
    auto shape = mat::ShapeSpec::rounded(0);
    const Scalar top = first ? 16 : 0;
    const Scalar bottom = last ? 16 : 0;
    shape.radii = {top, top, bottom, bottom};
    shapes.normal = shapes.hovered = shapes.pressed = shape;
    return mat::list_item(
               {
                   .headline = pattern->clone(),
                   .enabled  = enabled,
                   .colors   = Some(colors),
                   .shapes   = Some(shapes),
                   .variant  = mat::ListItemVariant::Baseline,
                   .trailing = Some(mat::ListItemSlot {
                       [pattern, bucket, edit, theme, enabled] [[vui::compose]] (
                           const mat::ListItemScope&) {
                           return cx::Row {
                               type_tag(exclusion_type(bucket), theme),
                               mat::icon_button(
                                   {
                                       .label    = words::remove(),
                                       .on_click = mat::ClickAction { [pattern, bucket, edit] {
                                           edit(window_exclusion_edit(
                                               false, bucket, pattern->clone()));
                                       } },
                                       .enabled = enabled,
                                       .content = icons::slot(icons::icon_delete()),
                                   })
                                   .layout({ .vertical = Alignment::Center }),
                           }
                               .gap(8)
                               .hit_self(false);
                       } }),
                   .content  = Some(mat::ListItemSlot { [pattern](const mat::ListItemScope& scope) {
                       auto format      = scope.text_style.view();
                       format.wrap      = vui::TextWrap::WordOrCharacter;
                       format.max_lines = 3;
                       format.overflow  = vui::TextOverflow::Ellipsis;
                       return cx::text(pattern->as_str()).format(format).color(scope.color);
                   } }),
               })
        .layout({ .horizontal = Alignment::Stretch });
}

[[vui::compose]]
auto insert_exclusion(vui::state::Value<SettingsSnapshot::Ptr> settings, cx::Action<void(SettingsEdit)> edit)
    -> cx::Element {
    const auto selected = cx::state(WindowExclusionType::ApplicationId);
    const auto current = selected.get();
    const auto  remembered       = cx::remember_ref<vui::TextEdit>([] {
        return vui::TextEdit::create(""_str).unwrap();
    });
    const auto model = cx::require(remembered.get());
    const auto model_value = model->value();
    const auto editor = cx::snapshot(model_value);
    const auto& state = editor.value();
    const auto current_settings = cx::snapshot(settings);
    const auto& snapshot = current_settings.value();
    const auto text = state.text.text();
    const auto bucket = exclusion_bucket(current, text);
    const bool enabled = snapshot->loaded && !state.composing && snapshot->exclusions.can_add(bucket, text);
    const auto add = mat::ClickAction{[settings, remembered, selected, edit] {
        const auto current_type = vui::state::read(selected.value());
        const auto model = remembered.get();
        if (!model || !current_type) return;
        const auto current_text = vui::state::read((*model)->value());
        const auto rules = vui::state::read(settings);
        if (!current_text || current_text->value().composing || !rules || !rules->value()->loaded) return;
        const auto text = current_text->value().text.text();
        const auto bucket = exclusion_bucket(current_type->value(), text);
        if (!rules->value()->exclusions.can_add(bucket, text)) return;
        edit(window_exclusion_edit(true, bucket, String::make(text)));
        (void)(*model)->set_text(""_str);
    }};
    auto       input =
        mat::text_field(
            {
                .model          = model->clone(),
                .placeholder    = words::new_exclusion(),
                .semantic_label = words::new_exclusion(),
                .on_submit = Some(cx::TextFieldSubmitAction { [add](const vui::TextEditState&) {
                    add();
                } }),
                .variant   = mat::TextFieldVariant::Outlined,
                .enabled   = snapshot->loaded,
                .input     = { .propagate_escape = true },
                .size      = mat::TextFieldSize::Small,
                .trailing  = Some(mat::TextFieldContent {
                    [enabled, add] [[vui::compose]] (const mat::TextFieldContentScope&) {
                        return mat::tooltip_box({
                            .anchor  = mat::icon_button({
                                .label    = words::add(),
                                .on_click = add,
                                .enabled  = enabled,
                                .size     = mat::ButtonSize::ExtraSmall,
                                .content  = icons::slot(icons::check()),
                            }),
                            .content = mat::TooltipContent { [](const mat::TooltipScope&) {
                                return mat::plain_tooltip({ .label = words::add() });
                            } },
                        });
                    } }),
            })
            .weight(1);
    Vec<mat::ComboBoxItem> types;
    types.push({cx::Key{"application-id"_str}, words::application_id()});
    types.push({cx::Key{"window-title"_str}, words::window_title()});
    auto picker =
        mat::combo_box({
                           .label    = words::type(),
                           .items    = rstd::move(types),
                           .selected = Some(cx::Key { current == WindowExclusionType::ApplicationId
                                                          ? "application-id"_str
                                                          : "window-title"_str }),
                           .on_selected = cx::Action<void(cx::Key)> { [selected](cx::Key key) {
                               (void)selected.set(key == cx::Key { "window-title"_str }
                                                      ? WindowExclusionType::WindowTitle
                                                      : WindowExclusionType::ApplicationId);
                           } },
                           .enabled     = snapshot->loaded,
                       })
            .layout({ .width    = Some(Scalar(150)),
                      .height   = Some(Scalar(48)),
                      .vertical = Alignment::Center });
    return cx::Row{rstd::move(input), rstd::move(picker)}.gap(8).layout({.horizontal = Alignment::Stretch});
}
}

export [[vui::compose]]
auto window_exclusions_content(vui::state::Value<SettingsSnapshot::Ptr> settings,
                               vui::state::Value<TargetSnapshot::Ptr> targets,
                               cx::Action<void(SettingsEdit)> edit) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto current_settings = cx::snapshot(settings);
    const auto current_targets = cx::snapshot(targets);
    const auto& view = current_settings.value();
    const auto& topology = current_targets.value();
    Vec<cx::Element> entries;
    const auto count = view->exclusions.count();
    if (count == usize{}) {
        entries.push(label(words::empty(), Role::BodyMedium, theme, theme.colors.on_surface_variant));
    } else {
        for (unsigned index{}; index < 4; ++index) {
            const auto bucket = WindowExclusionBucket(index);
            for (const auto& value : view->exclusions.rules(bucket)) {
                const auto entry = cx::group(cx::Key{rstd::format("{}:{}", index, value).as_str()});
                const auto at = entries.len();
                entries.push(exclusion_row(value.clone(), bucket, view->loaded,
                    at == usize{}, at + usize(1) == count, edit, theme));
            }
        }
    }
    Vec<cx::Element> rows;
    rows.push(label(words::help(), Role::BodySmall, theme, theme.colors.on_surface_variant).layout({.horizontal = Alignment::Stretch}));
    rows.push(insert_exclusion(settings, edit));
    rows.push(cx::Column{inset(0, 8), label(words::exclusions(), Role::TitleSmall, theme, theme.colors.on_surface_variant)});
    rows.push(cx::column(rstd::move(entries)).layout({.horizontal = Alignment::Stretch}));
    for (const auto& display : topology->displays) {
        if (display->unsupported_window_exclusions == u32{}) continue;
        const auto name = display->display_label();
        rows.push(label(words::unsupported(name.as_str()), Role::BodySmall, theme, theme.colors.error)
            .layout({.horizontal = Alignment::Stretch}));
    }
    if (!view->error.is_empty())
        rows.push(label(view->error.clone(), Role::BodyMedium, theme, theme.colors.error));
    return cx::column(rstd::move(rows)).layout({.gap = 16, .horizontal = Alignment::Stretch});
}
}
