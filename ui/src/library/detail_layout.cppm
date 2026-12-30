export module waywallen.vui_ui:library.detail_layout;
import :icons.slots;
import :l10n.library;
import :l10n.settings;
import :library.detail_feed;
import :presentation.layout_fields;
import :presentation.targets;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::min;
using rstd::cmp::max;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace words = l10n::library;
using ColorField = WallpaperColorEdit::Field;
using ChangeColor = cx::Action<void(WallpaperColorEdit)>;
using Field = WallpaperDisplayEdit::Field;

auto wallpaper_field(LayoutFieldEdit::Field field) -> Field {
    switch (field) {
    case LayoutFieldEdit::Field::Fill:
        return Field::Fill;
    case LayoutFieldEdit::Field::Horizontal:
        return Field::Horizontal;
    case LayoutFieldEdit::Field::Vertical:
        return Field::Vertical;
    case LayoutFieldEdit::Field::Rotation:
        return Field::Rotation;
    case LayoutFieldEdit::Field::Flip:
        return Field::Flip;
    }
    rstd::unreachable();
}

auto color_label(String text, const mat::Theme &theme, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = rstd::move(text),
        .role = mat::TypographyRole::LabelMedium,
        .color = Some(vui::Color(theme.colors.on_surface_variant)),
        .modifier = rstd::move(modifier),
    });
}

[[vui::compose]] auto color_slider(String title, ColorField field, u32 amount, Scalar width, bool enabled,
                                   ChangeColor edit, const mat::Theme &theme) -> cx::Element {
    const auto high = field == ColorField::Hue ? Scalar(360) : Scalar(200);
    auto style = mat::slider_style(theme);
    style.tick_size = style.stop_size = 0;
    auto controls = cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(mat::slider({
            .label = title.clone(),
            .value = Scalar(amount.to_primitive()),
            .on_change = mat::ValueAction { [edit, field, high](Scalar value) {
                const auto rounded = static_cast<unsigned>(max(Scalar(0), min(high, value)) + .5);
                edit({ field, u32(rounded) });
            } },
            .input = { .minimum = 0, .maximum = high, .step = 1, .keyboard_step = 1 },
            .style = Some(style),
            .label_visibility = mat::SliderLabelVisibility::Never,
            .enabled = enabled,
            .modifier = row.weight(1),
        }));
        // Keep the thumb under the pointer at 9 → 10 and 99 → 100.
        auto units = field == ColorField::Hue ? "°"_Str : l10n::settings::pref_percent();
        auto value = mat::text({
            .value = rstd::format("{}{}", amount, units),
            .role = mat::TypographyRole::BodyMedium,
            .color = Some(vui::Color(theme.colors.on_surface_variant)),
            .alignment = Some(vui::TextAlignment::End),
            .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
        });
        row.add(rstd::move(value).width(48));
    });
    auto rows = cx::elements({
        color_label(rstd::move(title), theme, cx::Modifier {}.then(cx::clear_and_set_semantics())),
        rstd::move(controls).align_x(Alignment::Stretch),
    });
    return cx::column({ .modifier = cx::Modifier {}.width(min(width, Scalar(260))) }, rstd::move(rows));
}

[[vui::compose]] auto tint_control(u32 tint, bool enabled, ChangeColor edit, const mat::Theme &theme) -> cx::Element {
    return cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(color_label(words::wallpaper_tint(), theme, row.weight(1)));
        auto picker = mat::color_wheel_picker_button({
            .title = words::wallpaper_tint(),
            .value = tint | u32(0xff000000),
            .on_change = mat::ColorPickerChange { [edit, enabled](mat::Argb selected) {
                if (enabled)
                    edit({ ColorField::Tint, selected & u32(0xffffff) });
            } },
            .options = { .supports_alpha = false },
        });
        row.add(cx::native(vui::LayoutKind::Stack, { .style = { .enabled = enabled } }, cx::elements({ rstd::move(picker).width(96) })));
    });
}

[[vui::compose]] auto color_controls(WallpaperColors colors, Scalar width, bool enabled,
                                     bool unsupported, ChangeColor edit, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> rows;
    rows.push(mat::list_item_divider().align_x(Alignment::Stretch));
    auto header = cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(mat::text({
            .value = words::wallpaper_colors(),
            .role = mat::TypographyRole::LabelLarge,
            .color = Some(vui::Color(theme.colors.on_surface_variant)),
            .modifier = row.weight(1),
        }));
        row.add(mat::switch_control({
            .label = words::wallpaper_colors_enable(),
            .checked = colors.enabled,
            .on_change = cx::Action<void(bool)> { [edit](bool checked) {
                edit({ ColorField::Enable, u32(checked) });
            } },
            .enabled = enabled,
        }));
    });
    rows.push(rstd::move(header).align_x(Alignment::Stretch));
    rows.push(color_label(words::wallpaper_colors_hint(), theme));
    if (unsupported)
        rows.push(color_label(words::wallpaper_colors_unsupported(), theme));
    if (colors.enabled) {
        rows.push(tint_control(colors.tint_rgb, enabled, edit, theme).align_x(Alignment::Stretch));
        rows.push(color_slider(words::wallpaper_hue(), ColorField::Hue, colors.hue, width, enabled, edit, theme));
        rows.push(color_slider(words::wallpaper_saturation(), ColorField::Saturation, colors.saturation, width, enabled, edit, theme));
        rows.push(color_slider(words::wallpaper_brightness(), ColorField::Brightness, colors.brightness, width, enabled, edit, theme));
        rows.push(color_slider(words::wallpaper_contrast(), ColorField::Contrast, colors.contrast, width, enabled, edit, theme));
        auto reset = mat::button({
            .label = words::wallpaper_colors_reset(),
            .on_click = mat::ClickAction { [edit] {
                edit({ ColorField::Reset, {} });
            } },
            .variant = mat::ButtonVariant::Text,
            .enabled = enabled && colors != WallpaperColors { .enabled = true },
        });
        rows.push(rstd::move(reset).align_x(Alignment::End));
    }
    return cx::column(rstd::move(rows)).align_x(Alignment::Stretch);
}
} // namespace

export [[vui::compose]] auto wallpaper_detail_layout(DetailSnapshot::Ptr state, Scalar width, bool connected,
                                                     TargetSnapshot::Ptr targets,
                                                     cx::Action<void(ref<str>, WallpaperDisplayEdit)> edit_display) -> cx::Element {
    const auto theme = mat::current_theme();
    const bool enabled = connected && state->loaded;
    auto values = state->wallpaper_layout ? LayoutPreferences(*state->wallpaper_layout) : wallpaper_layout_defaults();
    if (values.fill_mode == FillMode::Unknown)
        values.fill_mode = FillMode::Crop;
    if (values.rotation == Rotation::Unknown)
        values.rotation = Rotation::Normal;
    if (values.flip == Flip::Unknown)
        values.flip = Flip::None;
    if (!values.location_set)
        values.location = { u32(50), u32(50) };
    const auto edit = cx::Action<void(WallpaperDisplayEdit)> { [edit_display, row = state->row->clone()](WallpaperDisplayEdit command) {
        edit_display(row->id.as_str(), command);
    } };
    auto reset = mat::icon_button({
        .label = words::wallpaper_layout_reset(),
        .on_click = mat::ClickAction { [edit] {
            edit({ .field = Field::Clear });
        } },
        .enabled = enabled && bool(state->wallpaper_layout),
        .size = mat::ButtonSize::ExtraSmall,
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(icons::restart_alt()),
    });
    auto header = cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(mat::text({
            .value = words::wallpaper_layout_override(),
            .role = mat::TypographyRole::LabelLarge,
            .color = Some(vui::Color(theme.colors.on_surface_variant)),
            .modifier = row.weight(1),
        }));
        row.add(rstd::move(reset));
    });
    auto change = cx::Action<void(LayoutFieldEdit)> { [edit](LayoutFieldEdit value) {
        edit({ .field = wallpaper_field(value.field), .fill_mode = value.fill_mode, .rotation = value.rotation, .flip = value.flip, .percent = value.percent });
    } };
    auto rows = cx::elements({
        mat::list_item_divider().align_x(Alignment::Stretch),
        rstd::move(header).align_x(Alignment::Stretch),
        layout_fields(values, width, enabled, enabled, rstd::move(change)),
    });
    if (state->wallpaper_colors) {
        bool unsupported = false;
        for (const auto &display : targets->displays) {
            if (display->supports_color_transform)
                continue;
            const auto key = display->canvas_id.is_empty() ? display_key(display->id) : canvas_key(display->canvas_id.as_str());
            if (targets->presentation_state((*state->row)->id.as_str(), key.as_str()) >= PresentationState::Starting) {
                unsupported = true;
                break;
            }
        }
        auto change_color = ChangeColor { [edit](WallpaperColorEdit value) {
            edit({ .field = Field::Colors, .color = value });
        } };
        rows.push(color_controls(*state->wallpaper_colors, width, enabled, unsupported, rstd::move(change_color), theme));
    }
    return cx::column(rstd::move(rows)).align_x(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
