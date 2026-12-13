export module waywallen.vui_ui:library.detail_layout;
import :icons.slots;
import :l10n.library;
import :library.detail_feed;
import :presentation.layout_fields;
import :presentation.targets;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace words = l10n::library;
using Field = WallpaperLayoutEdit::Field;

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
} // namespace

export [[vui::compose]] auto wallpaper_detail_layout(DetailSnapshot::Ptr state, Scalar width, bool connected,
                                                     cx::Action<void(ref<str>, WallpaperLayoutEdit)> edit_layout) -> cx::Element {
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
    const auto edit = cx::Action<void(WallpaperLayoutEdit)> { [edit_layout, row = state->row->clone()](WallpaperLayoutEdit command) {
        edit_layout(row->id.as_str(), command);
    } };
    auto reset_label = words::wallpaper_layout_reset();
    auto reset = mat::icon_button({
        .label = reset_label.clone(),
        .on_click = mat::ClickAction { [edit] {
            edit({ .field = Field::Clear });
        } },
        .enabled = enabled && bool(state->wallpaper_layout),
        .size = mat::ButtonSize::ExtraSmall,
        .content = icons::slot(icons::restart_alt()),
    });
    reset = mat::tooltip_box({
        .anchor = rstd::move(reset),
        .content = mat::TooltipContent { [reset_label =
                                              rstd::move(reset_label)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = reset_label.clone() });
        } },
    });
    const auto title = words::wallpaper_layout_override();
    return cx::Column {
        mat::list_item_divider().layout({ .horizontal = Alignment::Stretch }),
        cx::Row { cx::text(title.as_str()).format(theme.typography.get(mat::TypographyRole::LabelLarge).format()).color(theme.colors.on_surface_variant).layout({ .vertical = Alignment::Center }).weight(1), rstd::move(reset) }.gap(4).layout({ .horizontal = Alignment::Stretch }),
        layout_fields(values, width, enabled, enabled, cx::Action<void(LayoutFieldEdit)> { [edit](LayoutFieldEdit change) {
                          edit({ .field = wallpaper_field(change.field), .fill_mode = change.fill_mode, .rotation = change.rotation, .flip = change.flip, .percent = change.percent });
                      } }),
    }
        .gap(8)
        .layout({ .horizontal = Alignment::Stretch });
}
} // namespace waywallen::vui_ui
