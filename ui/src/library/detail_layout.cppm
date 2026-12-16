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
    return cx::column({
                          mat::list_item_divider().align_x(Alignment::Stretch),
                          rstd::move(header).align_x(Alignment::Stretch),
                          layout_fields(values, width, enabled, enabled, rstd::move(change)),
                      })
        .align_x(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
