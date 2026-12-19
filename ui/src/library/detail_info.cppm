export module waywallen.vui_ui:library.detail_info;
import :icons.slots;
import :l10n.library;
import :library.detail_feed;
import :library.detail_labels;
import :ui.window_insets;
import rstd;
import rstd.json;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace strings = waywallen::vui_ui::l10n::library;

namespace waywallen::vui_ui {
export [[vui::compose]] auto detail_type_label(ref<str> value) -> String {
    if (value == "image"_str)
        return strings::type_image();
    if (value == "video"_str)
        return strings::type_video();
    if (value == "scene"_str)
        return strings::type_scene();
    if (value == "web"_str)
        return strings::type_web();
    return String::make(value);
}

export auto bytes_label(i64 bytes) -> String {
    if (bytes < i64(1024))
        return rstd::format("{} B", bytes);
    constexpr ref<str> units[] { "KiB"_str, "MiB"_str, "GiB"_str, "TiB"_str };
    auto value = static_cast<double>(bytes.to_primitive()) / 1024;
    usize unit;
    while (value >= 1024 && unit < usize(3)) {
        value /= 1024;
        ++unit;
    }
    return rstd::format("{:.1} {}", value, units[unit.to_primitive()]);
}

namespace {
struct Entry {
    String caption, value;
    bool tertiary {};
};
}

export [[vui::compose]]
auto detail_info_row(String label, String value, bool tertiary, const mat::Theme &theme) -> cx::Element {
    auto value_key = cx::group(cx::Key { value.as_str() });
    auto model = cx::remember_ref<vui::TextEdit>([&] {
        return vui::TextEdit::create(value.as_str(), { .single_line = false }).unwrap();
    });
    auto text = theme.typography.get(mat::TypographyRole::BodyMedium).format();
    text.wrap = vui::TextWrap::Character;
    auto field = cx::basic_text_field(*cx::require(model.get()),
                                      { .appearance = { .format = text,
                                                        .text = tertiary ? theme.colors.tertiary : theme.colors.on_surface,
                                                        .selection = theme.colors.secondary_container,
                                                        .caret = theme.colors.primary },
                                        .semantic_label = label.clone(),
                                        .read_only = true,
                                        .propagate_escape = true })
                     .min_height(24)
                     .align_x(Alignment::Stretch);
    return cx::row({ .gap = 12 }, [&](cx::RowScope &row) {
               row.add(mat::text({
                   .value = rstd::move(label),
                   .role = mat::TypographyRole::LabelMedium,
                   .color = Some(vui::Color(theme.colors.on_surface_variant)),
                   .modifier = cx::Modifier {}.width(104).then(cx::clear_and_set_semantics()),
                   .max_lines = Some(vui::Index(1)),
                   .overflow = Some(vui::TextOverflow::Ellipsis),
               }));
               row.add(rstd::move(field).modifier(row.weight(1)));
           })
        .align_x(Alignment::Stretch);
}

export [[vui::compose]]
auto wallpaper_info_dialog(Size window, String title, String back, Vec<cx::Element> rows,
                           mat::ClickAction close) -> cx::Element {
    const bool compact = window.width < mat::adaptive::MediumWidthLowerBound;
    const auto theme = mat::current_theme();
    const auto scroll_ref = cx::node();
    const auto overlap = cx::state(false);
    const auto scroll_state = *cx::require(cx::remember_ref<mat::TopAppBarScrollState>([] {
                                               return mat::TopAppBarScrollState {};
                                           }).get());
    auto bar = mat::top_app_bar({
        .title = title.clone(),
        .options = { .overlap_fraction = overlap.get() ? Scalar(1) : Scalar(0),
                     .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close, back = rstd::move(back)](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = back.clone(),
                .on_click = close,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
    });
    auto scroll = cx::scroll_view(cx::column({ .gap = 10 }, rstd::move(rows)),
                                  { .motion = { .enabled = true, .synchronous_drag = true },
                                    .viewport_layout = { .fit_width = true, .fit_height = !compact } })
                      .reference(scroll_ref);
    scroll = mat::with_top_app_bar_scroll({
        .scroll_view = scroll_ref,
        .state = scroll_state,
        .on_change = mat::ClickAction { [overlap, scroll_state] {
            (void)overlap.set(scroll_state.progress().overlap_fraction > 0);
        } },
        .content = rstd::move(scroll),
    });
    return window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = true,
                     .content_insets = { 16, 12, 16, 24 },
                     .width = compact ? None<Scalar>() : Some(Scalar(400)),
                     .max_height = compact ? None<Scalar>() : Some(window.height * .8),
                     .scrim = compact ? Some(vui::Color { 0, 0, 0, 0 }) : None<vui::Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(title)),
                     .size_motion = mat::DialogSizeMotion::Height },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(scroll)] {
                return item;
            },
    });
}

export [[vui::compose]]
auto wallpaper_info(Size window, DetailSnapshot::Ptr detail, WallpaperLabelInputs label_inputs,
                    mat::ClickAction close) -> cx::Element {
    if (!detail->row)
        return {};
    const auto &row = **detail->row;
    Vec<Entry> fields;
    auto add = [&fields](String caption, String value, bool show = true, bool tertiary = false) {
        if (show)
            fields.push(Entry { rstd::move(caption), rstd::move(value), tertiary });
    };
    add(strings::info_id(), row.id.clone());
    add(strings::info_external_id(), detail->external_id.clone(), !detail->external_id.is_empty());
    add(strings::browse_name(), row.name.clone());
    add(strings::info_type(), detail_type_label(row.wp_type.as_str()));
    add(strings::info_resource(), row.resource.clone());
    add(strings::info_preview(), row.preview.clone(), !row.preview.is_empty());
    if (detail->size > i64())
        add(strings::browse_size(), bytes_label(detail->size));
    add(strings::info_update(), strings::info_update_available(), row.update_available, true);
    if (row.width != u32())
        add(strings::info_width(), rstd::format("{}", row.width));
    if (row.height != u32())
        add(strings::info_height(), rstd::format("{}", row.height));
    const auto labels = WallpaperLabels { cx::read(label_inputs.source),
                                          cx::read(label_inputs.translations),
                                          cx::current_locale().message_locale };
    add(strings::info_rating(), labels.value(row.content_rating.as_str()), !row.content_rating.is_empty());
    String tags;
    for (const auto &tag : row.tags) {
        if (!tags.is_empty())
            tags.push_str(", "_str);
        tags.push_str(labels.value(tag.as_str()).as_str());
    }
    if (!tags.is_empty())
        add(strings::tags(), rstd::move(tags));
    add(strings::description(), detail->description.clone(), !detail->description.is_empty());
    add(strings::info_metadata(), detail->metadata.clone(), !detail->metadata.is_empty());
    if (!detail->overrides.is_empty()) {
        auto text = detail->parsed_overrides
                        ? rstd::json::to_string(**detail->parsed_overrides, { .pretty = true, .indent = usize(2) })
                        : detail->overrides.clone();
        add(strings::info_overrides(), rstd::move(text));
    }

    const auto theme = mat::current_theme();
    Vec<cx::Element> rows;
    for (const auto &info : fields) {
        auto key = cx::group(cx::Key { info.caption.as_str() });
        rows.push(detail_info_row(info.caption.clone(), info.value.clone(), info.tertiary, theme));
    }
    return wallpaper_info_dialog(window, strings::info_title(), strings::back(), rstd::move(rows), close);
}
}
