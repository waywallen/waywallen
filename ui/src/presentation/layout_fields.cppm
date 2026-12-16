export module waywallen.vui_ui:presentation.layout_fields;
import :l10n.displays;
import :presentation.targets;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct LayoutFieldEdit {
    enum class Field { Fill,
                       Horizontal,
                       Vertical,
                       Rotation,
                       Flip };
    Field field;
    FillMode fill_mode {};
    u32 percent {};
    Rotation rotation {};
    Flip flip {};
};

namespace layout_fields_ui {
namespace words = l10n::displays;
using Role = mat::TypographyRole;
using Field = LayoutFieldEdit::Field;
using EditLayout = cx::Action<void(LayoutFieldEdit)>;

auto label(String value, const mat::Theme &theme, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = rstd::move(value),
        .role = Role::LabelMedium,
        .color = Some(vui::Color(theme.colors.on_surface_variant)),
        .modifier = rstd::move(modifier),
    });
}

template <class T>
auto key(T value) -> cx::Key { return cx::Key { vui::Serial(value) }; }

[[vui::compose]] auto fill_mode(FillMode mode, Scalar width, bool enabled, EditLayout edit, const mat::Theme &theme)
    -> cx::Element {
    Vec<mat::ComboBoxItem> values;
    values.push({ key(FillMode::Stretch), words::stretch() });
    values.push({ key(FillMode::Fit), words::fit() });
    values.push({ key(FillMode::Crop), words::crop() });
    values.push({ key(FillMode::Center), words::center() });
    auto title = words::fill_mode();
    return cx::column({ .modifier = cx::Modifier {}.width(min(width, Scalar(220))) }, {
                                                                                          label(title.clone(), theme, cx::Modifier {}.then(cx::clear_and_set_semantics())),
                                                                                          mat::combo_box({
                                                                                                             .label = rstd::move(title),
                                                                                                             .items = rstd::move(values),
                                                                                                             .selected = Some(key(mode)),
                                                                                                             .on_selected = cx::Action<void(cx::Key)> { [edit](cx::Key chosen) {
                                                                                                                 for (auto value :
                                                                                                                      { FillMode::Stretch, FillMode::Fit, FillMode::Crop, FillMode::Center })
                                                                                                                     if (chosen == key(value)) {
                                                                                                                         edit({ .field = Field::Fill, .fill_mode = value });
                                                                                                                         return;
                                                                                                                     }
                                                                                                             } },
                                                                                                             .enabled = enabled,
                                                                                                             .show_label = false,
                                                                                                         })
                                                                                              .align_x(Alignment::Stretch),
                                                                                      });
}

[[vui::compose]] auto location(String title, Field field, u32 percent, Scalar width, bool enabled, bool supported,
                               EditLayout edit, const mat::Theme &theme) -> cx::Element {
    const auto amount = min(percent, u32(100));
    auto style = mat::slider_style(theme);
    style.tick_size = style.stop_size = 0;
    auto controls = cx::row([&](cx::RowScope &row) {
        row.add(mat::slider({
            .label = title.clone(),
            .value = Scalar(amount.to_primitive()),
            .on_change = mat::ValueAction { [edit, field](Scalar value) {
                const auto rounded =
                    static_cast<unsigned>(max(Scalar(0), min(Scalar(100), value)) + .5);
                edit({ .field = field, .percent = u32(rounded) });
            } },
            .input = { .minimum = 0, .maximum = 100, .step = 1, .keyboard_step = 1 },
            .style = Some(style),
            .label_visibility = mat::SliderLabelVisibility::Never,
            .enabled = enabled && supported,
            .modifier = row.weight(1),
        }));
        auto number = row.align(Alignment::Center).then(cx::clear_and_set_semantics());
        row.add(label(rstd::format("{}", amount), theme, rstd::move(number)).min_width(24));
    });
    return cx::native(vui::LayoutKind::Column,
                      { .style = { .opacity = supported ? 1.f : .4f },
                        .modifier = cx::Modifier {}.width(min(width, Scalar(260))) },
                      cx::elements({
                          label(rstd::move(title), theme, cx::Modifier {}.then(cx::clear_and_set_semantics())),
                          rstd::move(controls).align_x(Alignment::Stretch),
                      }));
}

constexpr Rotation rotations[] { Rotation::Normal, Rotation::Clockwise90, Rotation::Clockwise180, Rotation::Clockwise270 };
constexpr ref<str> rotation_labels[] { "0°"_str, "90°"_str, "180°"_str, "270°"_str };
constexpr Flip flips[] { Flip::None, Flip::Horizontal, Flip::Vertical, Flip::Both };

[[vui::compose]] auto rotation_buttons(Rotation selected, bool enabled, EditLayout edit, const mat::Theme &theme)
    -> cx::Element {
    Vec<mat::SegmentedButtonItem> buttons;
    for (unsigned i = 0; i < 4; ++i)
        buttons.push({ .key = key(rotations[i]), .label = String::make(rotation_labels[i]), .selected = selected == rotations[i], .enabled = enabled });
    return cx::column({ .gap = 4 }, { label(words::rotation(), theme), mat::single_choice_segmented_button_row({
                                                                           .items = rstd::move(buttons),
                                                                           .on_selected = cx::Action<void(cx::Key)> { [edit](cx::Key chosen) {
                                                                               for (auto value : rotations)
                                                                                   if (chosen == key(value)) {
                                                                                       edit({ .field = Field::Rotation, .rotation = value });
                                                                                       return;
                                                                                   }
                                                                           } },
                                                                           .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
                                                                       }) });
}

[[vui::compose]] auto flip_label(Flip value) -> String {
    switch (value) {
    case Flip::Horizontal:
        return words::horizontal();
    case Flip::Vertical:
        return words::vertical();
    case Flip::Both:
        return words::both();
    default:
        return words::none();
    }
}

[[vui::compose]] auto flip_button_row(Flip selected, bool enabled, unsigned first, unsigned last, EditLayout edit)
    -> cx::Element {
    Vec<mat::SegmentedButtonItem> buttons;
    for (unsigned i = first; i < last; ++i)
        buttons.push({ .key = key(flips[i]), .label = flip_label(flips[i]), .selected = selected == flips[i], .enabled = enabled });
    return mat::single_choice_segmented_button_row({
        .items = rstd::move(buttons),
        .on_selected = cx::Action<void(cx::Key)> { [edit](cx::Key chosen) {
            for (auto value : flips)
                if (chosen == key(value)) {
                    edit({ .field = Field::Flip, .flip = value });
                    return;
                }
        } },
        .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
    });
}

[[vui::compose]] auto flip_width(vui::UiDocument &document, Flip selected, const mat::Theme &theme)
    -> Scalar {
    const auto style = theme.typography.get(Role::LabelLarge);
    const auto format = style.format();
    const auto metrics = mat::button_metrics(theme, mat::ButtonSize::ExtraSmall);
    const Scalar horizontal_pad = metrics.padding.left + metrics.padding.right;
    const auto typography = vui::TextFormatValue(format);
    const auto view = typography.view();
    Scalar width {};
    for (const auto option : flips) {
        auto caption = flip_label(option);
        auto shape = document.shape_text({ .text = caption.as_str(), .family = view.family, .language = view.language, .size = view.size, .wrap = vui::TextWrap::None, .bold = view.bold, .italic = view.italic, .character_spacing = view.character_spacing, .spacing = view.spacing, .weight = view.weight });
        if (!shape)
            return 284;
        const Scalar marked = option == selected ? metrics.icon_size + metrics.icon_spacing : 0;
        width += max(metrics.height, Scalar(shape->logical_bounds().width) + marked + horizontal_pad);
    }
    return width - 3 * metrics.outline_width;
}

[[vui::compose]] auto fields(LayoutPreferences values, bool enabled, bool position_enabled, Scalar width, bool wrapped, EditLayout edit)
    -> cx::Element {
    const auto theme = mat::current_theme();
    const bool positioning = values.fill_mode != FillMode::Stretch;
    auto flip = cx::column({ .gap = 4 }, [&](cx::ColumnScope &column) {
        column.add(label(words::flip(), theme));
        column.add(flip_button_row(values.flip, enabled, 0, wrapped ? 2 : 4, edit));
        if (wrapped)
            column.add(flip_button_row(values.flip, enabled, 2, 4, edit));
    });
    return cx::flow_row(cx::elements({
                            fill_mode(values.fill_mode, width, enabled, edit, theme),
                            location(words::horizontal(), Field::Horizontal, values.location.x, width, position_enabled, positioning, edit, theme),
                            location(words::vertical(), Field::Vertical, values.location.y, width, position_enabled, positioning, edit, theme),
                            rotation_buttons(values.rotation, enabled, edit, theme),
                            rstd::move(flip),
                        }),
                        { .column_spacing = 12, .row_spacing = 12 })
        .align_x(Alignment::Stretch);
}
} // namespace layout_fields_ui

export [[vui::compose]] auto layout_fields(LayoutPreferences values, Scalar width, bool enabled,
                                           bool position_enabled, cx::Action<void(LayoutFieldEdit)> edit) -> cx::Element {
    const auto theme = mat::current_theme();
    return cx::with_constraints(cx::Key { "layout-fields"_str }, [values, enabled, position_enabled, width, edit, theme](cx::CompositionContext &context, vui::LayoutConstraints limits) -> cx::Element {
        const auto available = limits.max_width ? min(width, *limits.max_width) : width;
        const bool wrapped = available + 1 < layout_fields_ui::flip_width(context.session().document(), values.flip, theme);
        return layout_fields_ui::fields(values, enabled, position_enabled, available, wrapped, edit);
    });
}
} // namespace waywallen::vui_ui
