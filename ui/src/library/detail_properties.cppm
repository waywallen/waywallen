export module waywallen.vui_ui:library.detail_properties;
import :backend.plugin_translation;
import :icons.slots;
import :images.thumbnail_decode;
import :images.thumbnails;
import :l10n.detail_properties;
import :library.detail_feed;
import :library.detail_presets;
import :library.detail_properties_model;
import :library.detail_property_divider;
import :ui.rich_text;
import :ui.text;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Color;
using vui::Scalar;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using PickSceneTexture = cx::Action<void(u64, String)>;

namespace {
namespace words = l10n::detail_properties;
using Role = mat::TypographyRole;
using Edit = cx::Action<void(WallpaperPropertyEdit)>;
using Set = cx::Action<void(String)>;

auto property_caption(const WallpaperProperty &row, const PluginTranslations &translations, ref<str> locale) -> String {
    if (!row.label.is_empty())
        return translations.translate(row.label, locale);
    const auto messages = words::messages(locale);
    switch (row.builtin) {
    case BuiltinProperty::Scheme:
        return messages.scheme_color();
    case BuiltinProperty::Audio:
        return messages.enable_audio();
    case BuiltinProperty::Speed:
        return messages.playback_speed();
    case BuiltinProperty::Parallax:
        return messages.mouse_parallax();
    default:
        return row.key.clone();
    }
}

[[vui::compose]]
auto section_header(WallpaperPropertyProjection::Ptr model, bool builtin, bool enabled, Edit edit,
                    cx::Element presets, const mat::Theme &theme) -> cx::Element {
    auto caption = builtin ? words::properties() : words::user_properties();
    bool changed = false;
    for (const auto &row : model->schema->rows)
        if ((row.builtin != BuiltinProperty::None) == builtin && model->changed(row)) {
            changed = true;
            break;
        }
    auto reset_text = words::reset_to_defaults();
    auto reset = mat::icon_button({
        .label = rstd::move(reset_text),
        .on_click = mat::ClickAction { [model = model.clone(), builtin, edit] {
            for (const auto &row : model->schema->rows)
                if ((row.builtin != BuiltinProperty::None) == builtin && model->changed(row))
                    edit({ .key = row.key.clone(), .value = None() });
        } },
        .enabled = enabled && changed,
        .size = mat::ButtonSize::ExtraSmall,
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(icons::restart_alt()),
    });
    auto header = cx::row({ .gap = 4, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(wrapped_text(rstd::move(caption), Role::LabelLarge, theme.colors.on_surface_variant, row.weight(1)));
        row.add(rstd::move(presets));
        row.add(rstd::move(reset));
    });
    return cx::column({ .modifier = cx::Modifier {}.padding(vui::Insets { 0, 4, 0, 0 }),
                        .gap = 4,
                        .horizontal = Some(Alignment::Stretch) },
                      { mat::list_item_divider(), rstd::move(header) })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto group_header(String caption, bool expanded, mat::ClickAction toggle, const mat::Theme &theme,
                  ThumbnailStore *images) -> cx::Element {
    auto shape = mat::list_item_shapes(theme);
    shape.normal = shape.selected = shape.pressed = shape.hovered = mat::ShapeSpec::rounded(8);
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto typography = theme.typography.get(Role::LabelLarge);
    return mat::list_item({
                              .headline = caption.clone(),
                              .state_description = expanded ? words::expanded() : words::collapsed(),
                              .on_click = toggle,
                              .padding = Some(vui::Insets { 8, 6, 8, 6 }),
                              .colors = Some(colors),
                              .shapes = Some(shape),
                              .trailing = Some(mat::ListItemSlot { [expanded](const mat::ListItemScope &scope) {
                                  return icons::render(
                                      expanded ? icons::expand_less() : icons::expand_more(),
                                      20,
                                      scope.color);
                              } }),
                              .content = Some(mat::ListItemSlot {
                                  [typography, images, caption = rstd::move(caption)](const mat::ListItemScope &scope) {
                                      return rich_label(caption.clone(),
                                                        typography,
                                                        scope.color,
                                                        RichTextSource::Html,
                                                        { .interactive = false, .remote_images = images });
                                  } }),
                          })
        .min_height(40)
        .align_x(Alignment::Stretch);
}

auto fixed_number(f64 value, int precision) -> String {
    switch (precision) {
    case 0:
        return rstd::format("{:.0f}", value);
    case 1:
        return rstd::format("{:.1f}", value);
    case 2:
        return rstd::format("{:.2f}", value);
    case 3:
        return rstd::format("{:.3f}", value);
    case 4:
        return rstd::format("{:.4f}", value);
    case 5:
        return rstd::format("{:.5f}", value);
    case 6:
        return rstd::format("{:.6f}", value);
    case 7:
        return rstd::format("{:.7f}", value);
    case 8:
        return rstd::format("{:.8f}", value);
    case 9:
        return rstd::format("{:.9f}", value);
    case 10:
        return rstd::format("{:.10f}", value);
    case 11:
        return rstd::format("{:.11f}", value);
    case 12:
        return rstd::format("{:.12f}", value);
    case 13:
        return rstd::format("{:.13f}", value);
    case 14:
        return rstd::format("{:.14f}", value);
    default:
        return rstd::format("{:.15f}", value);
    }
}

[[vui::compose]]
auto slider(String caption, ref<str> value, f64 from, f64 to, f64 step, int precision, ref<str> suffix,
            bool enabled, Set set, const mat::Theme &theme) -> cx::Element {
    const auto display = [precision, suffix](f64 amount) {
        auto text = fixed_number(amount, precision);
        text.push_str(suffix);
        return text;
    };
    const auto parsed = rstd::from_str<f64>(value->trim());
    const bool valid_value = parsed && parsed->is_finite();
    const auto color = theme.colors.on_surface_variant;
    if (!from.is_finite() || !to.is_finite())
        return wrapped_text(valid_value ? display(*parsed) : String::make(value), Role::BodySmall, color);

    const auto lo = min(from, to), hi = max(from, to);
    const auto current = valid_value ? max(lo, min(hi, f64(*parsed))) : lo;
    const auto span = hi - lo;
    if (span == f64(0) || !span.is_finite())
        return wrapped_text(display(current), Role::BodySmall, color);

    const auto increment = step.is_finite() && step > f64(0) ? min(step, span) : f64(0);
    const auto continuous_key_step = span / f64(100);
    const auto keyboard_step = increment > f64(0) ? increment : (continuous_key_step > f64(0) ? continuous_key_step : span);
    auto style = mat::slider_style(theme);
    style.tick_size = style.stop_size = 0;
    auto scale = mat::slider({
        .label = rstd::move(caption),
        .value = Scalar(current.to_primitive()),
        .on_change = mat::ValueAction { [set](Scalar selection) {
            set(rstd::format("{}", f64(selection)));
        } },
        .input = { .minimum = Scalar(lo.to_primitive()),
                   .maximum = Scalar(hi.to_primitive()),
                   .step = Scalar(increment.to_primitive()),
                   .keyboard_step = Scalar(keyboard_step.to_primitive()) },
        .style = Some(style),
        .label_visibility = mat::SliderLabelVisibility::Never,
        .enabled = enabled,
    });
    auto minimum = display(lo);
    auto maximum = display(hi);
    const auto &reserved = minimum.len() > maximum.len() ? minimum : maximum;
    auto number = cx::stack({
        wrapped_text(
            reserved.clone(),
            Role::BodySmall,
            { 0, 0, 0, 0 },
            cx::Modifier {}.then(cx::clear_and_set_semantics())),
        wrapped_text(display(current), Role::BodySmall, color).align_x(Alignment::End),
    });
    return cx::row({ .gap = 8 }, [&](cx::RowScope &row) {
               row.add(rstd::move(scale).modifier(row.weight(1)));
               row.add(rstd::move(number).modifier(row.align(Alignment::Center)));
           })
        .align_x(Alignment::Stretch);
}

struct PropertyDraft {
    vui::TextEdit field;
    String published;
    u64 revision;
};

[[vui::compose]]
auto text_input(String caption, String value, u64 revision, bool enabled, Set set) -> cx::Element {
    using Draft = Rc<PropertyDraft>;
    auto local = cx::require(cx::remember_ref<Draft>([value = value.clone(), revision] {
                                 return rstd::rc::make_rc<PropertyDraft>(PropertyDraft {
                                     vui::TextEdit::create(value.as_str()).unwrap(),
                                     value.clone(),
                                     revision });
                             }).get())
                     ->clone();
    const auto editor = cx::snapshot(local->field.value());
    const bool synchronized = local->published == value && local->revision == revision;
    if (!synchronized && !editor.value().composing)
        cx::on_commit([local, value = value.clone(), revision](cx::CommittedContext &) mutable -> cx::ComposeResult<empty> {
            (void)local.get()->field.set_text(value.as_str());
            local.get()->published = rstd::move(value);
            local.get()->revision = revision;
            return Ok(empty {});
        });
    const bool accepting = enabled && synchronized;
    const bool dirty = accepting && !editor.value().composing && editor.value().text.text() != value.as_str();
    const auto submit = mat::ClickAction { [input = local->field.value(), accepting, set, value = rstd::move(value)] {
        if (!accepting)
            return;
        auto draft = vui::state::read(input);
        if (!draft || draft->value().composing)
            return;
        const auto text = draft->value().text.text();
        if (text != value.as_str())
            set(String::make(text));
    } };
    return mat::text_field(
               {
                   .model = local->field.clone(),
                   .semantic_label = rstd::move(caption),
                   .on_submit = Some(cx::TextFieldSubmitAction { [submit](const vui::TextEditState &) {
                       submit();
                   } }),
                   .variant = mat::TextFieldVariant::Outlined,
                   .enabled = enabled,
                   .input = { .propagate_escape = true },
                   .size = mat::TextFieldSize::ExtraSmall,
                   .trailing = Some(mat::TextFieldContent { [dirty, submit](const mat::TextFieldContentScope &scope) {
                       auto apply = words::apply();
                       return mat::icon_button({
                           .label = rstd::move(apply),
                           .on_click = submit,
                           .enabled = scope.enabled && dirty,
                           .size = mat::ButtonSize::ExtraSmall,
                           .modifier = cx::Modifier {}.height(40),
                           .tooltip = mat::label_tooltip(),
                           .content = icons::slot(icons::check()),
                       });
                   } }),
               })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto property_image(ThumbnailStore *images, ref<str> path, bool fit, Scalar width, Scalar scale)
    -> cx::Element {
    const auto request = ThumbnailRequest::from_sources(path, {}, width * scale);
    return with_thumbnail(images, request, ThumbnailContent { [width, fit](ThumbnailPresentation frame) -> cx::Element {
                              if (!frame.frame && !frame.resident.valid())
                                  return {};
                              const auto natural_width = Scalar(frame.intrinsic_width().to_primitive());
                              const auto natural_height = Scalar(frame.intrinsic_height().to_primitive());
                              auto artwork = thumbnail_artwork(rstd::move(frame), vui::ImageFit::Contain);
                              if (natural_width <= 0 || natural_height <= 0)
                                  return rstd::move(artwork).hit_test_visible(false);
                              const auto w = fit ? width : min(width, natural_width);
                              const auto h = w * natural_height / natural_width;
                              return cx::stack({ .modifier = cx::Modifier {}.padding(vui::Insets { 0, 10, 0, 10 }),
                                                 .hit_test_visible = false },
                                               { rstd::move(artwork).width(w).height(h).align_x(Alignment::Center) })
                                  .align_x(Alignment::Stretch);
                          } });
}

[[vui::compose]]
auto property_row(WallpaperPropertyProjection::Ptr model, PluginTranslations::Ptr translations, usize index,
                  ref<str> locale, u64 revision, bool enabled, Edit edit, PickSceneTexture pick_texture,
                  u64 selection, bool can_pick_texture, const mat::Theme &theme, ThumbnailStore *images) -> cx::Element {
    const auto &row = model->schema->rows[index];
    auto caption = property_caption(row, *translations, locale);
    auto name = rich_label(caption.clone(), theme.typography.get(Role::LabelMedium), theme.colors.on_surface, RichTextSource::Html, { .remote_images = images });
    const auto current = model->wire(row);
    const auto set = Set { [edit, key = row.key.clone()](String value) {
        edit({ .key = key.clone(), .value = Some(rstd::move(value)) });
    } };
    cx::Element editor;
    switch (row.kind) {
    case WallpaperPropertyKind::Boolean:
        editor = mat::switch_control({
            .label = rstd::move(caption),
            .checked = current == "true"_str,
            .on_change = cx::Action<void(bool)> { [set](bool checked) {
                set(checked ? "true"_Str : "false"_Str);
            } },
            .enabled = enabled,
        });
        break;
    case WallpaperPropertyKind::Slider:
        editor = slider(rstd::move(caption), current, row.minimum, row.maximum, row.step, row.precision, row.suffix.as_str(), enabled, set, theme);
        break;
    case WallpaperPropertyKind::Choice: {
        Vec<mat::ComboBoxItem> choices;
        usize selected;
        bool matched = false;
        for (usize i; i < row.choices.len(); ++i) {
            const auto &item = row.choices[i];
            if (!matched && item.wire.as_str() == current) {
                selected = i;
                matched = true;
            }
            choices.push({ cx::Key { vui::Serial(i.to_primitive()) }, translations->translate(item.label, locale) });
        }
        editor = mat::combo_box(
                     {
                         .label = rstd::move(caption),
                         .items = rstd::move(choices),
                         .selected = Some(cx::Key { vui::Serial(selected.to_primitive()) }),
                         .on_selected = cx::Action<void(cx::Key)> { [set, model = model.clone(), index](cx::Key which) {
                             const auto &choices = model->schema->rows[index].choices;
                             for (usize i; i < choices.len(); ++i)
                                 if (which == cx::Key { vui::Serial(i.to_primitive()) }) {
                                     set(choices[i].wire.clone());
                                     return;
                                 }
                         } },
                         .enabled = enabled,
                         .max_popup_height = Some(Scalar(320)),
                         .show_label = false,
                     })
                     .align_x(Alignment::Stretch);
        break;
    }
    case WallpaperPropertyKind::String:
        editor = text_input(rstd::move(caption), String::make(current), revision, enabled, set);
        break;
    case WallpaperPropertyKind::SceneTexture: {
        const auto path = local_thumbnail_path(current);
        const auto display = path ? path->as_path().to_str().unwrap_or(current) : current;
        editor = cx::column({ .gap = 2 }, {
                                              display.is_empty() ? cx::Element {} : wrapped_text(String::make(display), Role::BodySmall, theme.colors.on_surface_variant),
                                              mat::button({
                                                  .label = words::choose_image(),
                                                  .on_click = mat::ClickAction { [pick_texture, selection, key = row.key.clone()] {
                                                      pick_texture(selection, key.clone());
                                                  } },
                                                  .variant = mat::ButtonVariant::Outlined,
                                                  .enabled = enabled && can_pick_texture,
                                                  .size = Some(mat::ButtonSize::ExtraSmall),
                                              }),
                                          });
        break;
    }
    case WallpaperPropertyKind::Color: {
        const auto color = WallpaperPropertyColor::from_wire(current);
        const auto initial = mat::argb_from_rgba(color.red, color.green, color.blue, color.alpha);
        editor = cx::native(vui::LayoutKind::Stack,
                            { .style = { .enabled = enabled } },
                            cx::elements({ mat::color_wheel_picker_button({
                                .title = rstd::move(caption),
                                .value = initial,
                                .on_change = mat::ColorPickerChange { [set, initial, enabled, alpha = color.has_alpha](mat::Argb next) {
                                    if (!enabled || next == initial)
                                        return;
                                    set(WallpaperPropertyColor { mat::red_from_argb(next),
                                                                 mat::green_from_argb(next),
                                                                 mat::blue_from_argb(next),
                                                                 mat::alpha_from_argb(next),
                                                                 alpha }
                                            .to_wire());
                                } },
                                .options = { .supports_alpha = color.has_alpha },
                            }) }));
        break;
    }
    case WallpaperPropertyKind::Unsupported:
        editor = wrapped_text(words::unsupported(row.type.as_str()), Role::BodySmall, theme.colors.on_surface_variant);
        break;
    case WallpaperPropertyKind::Text:
    case WallpaperPropertyKind::Group:
    case WallpaperPropertyKind::GroupEnd:
    case WallpaperPropertyKind::Image:
    case WallpaperPropertyKind::Divider:
        break;
    }
    return cx::column({ .gap = 2 }, { rstd::move(name), rstd::move(editor) }).align_x(Alignment::Stretch);
}
} // namespace

export [[vui::compose]]
auto detail_properties(DetailSnapshot::Ptr state, PluginTranslations::Ptr translations, Edit edit,
                       PickSceneTexture pick_texture, bool can_pick_texture, bool connected,
                       ThumbnailStore *images, Scalar width, Scalar scale) -> cx::Element {
    const auto key = cx::group(cx::Key { vui::Serial(state->selection.to_primitive()) });
    const auto theme = mat::current_theme();
    const auto locale = cx::current_locale().message_locale;
    using Schema = WallpaperPropertySchema;
    auto schema = cx::require(cx::remember_ref<Schema::Ptr>(
                                  { cx::Key { state->property_schema.as_str() } },
                                  [state = state.clone()] {
                                      return Schema::read(state->property_schema.as_str());
                                  })
                                  .get())
                      ->clone();
    auto model = WallpaperPropertyProjection::Ptr::make(WallpaperPropertyProjection {
        rstd::move(schema),
        state->parsed_overrides,
        state->property_pending.as_slice() });
    const auto &rows = model->schema->rows;
    const auto presets = current_wallpaper_preset_controls();
    const auto preset_open = cx::state(false);
    const bool preset_menu_open = connected && presets.menu && preset_open.get();
    bool enabled = state->loaded && (!state->loading || !state->property_pending.is_empty()) && state->error.is_empty() && connected && !presets.properties_blocked && !preset_menu_open;
    Vec<cx::Element> children;
    auto preset_trigger = presets.menu ? wallpaper_preset_trigger(*presets.menu, preset_open, preset_menu_open)
                                       : cx::Element {};
    children.push(section_header(model.clone(), true, enabled, edit, rstd::move(preset_trigger), theme));
    bool user_header = false;
    for (usize i; i < rows.len(); ++i) {
        const auto &row = rows[i];
        const auto scope = cx::group(cx::Key { row.key.as_str() });
        if (!model->matches[i]) {
            i += row.group_size;
            continue;
        }
        if (!user_header && row.builtin == BuiltinProperty::None) {
            children.push(section_header(model.clone(), false, enabled, edit, {}, theme));
            user_header = true;
        }
        if (row.kind == WallpaperPropertyKind::Group && row.builtin == BuiltinProperty::None) {
            auto open = cx::state(true);
            const bool expanded = open.get();
            children.push(group_header(property_caption(row, *translations, locale.as_str()), expanded, mat::ClickAction { [open, expanded]() mutable {
                                           (void)open.set(!expanded);
                                       } },
                                       theme,
                                       images));
            if (!expanded)
                i += row.group_size;
        } else if (row.kind == WallpaperPropertyKind::Image) {
            children.push(property_image(images, row.image.path.as_str(), row.image.fit, width, scale));
        } else if (row.kind == WallpaperPropertyKind::Divider) {
            const auto &color = row.divider.color;
            const auto accent = color ? mat::color_from_argb(mat::argb_from_rgba(color->red, color->green, color->blue, u8(255)))
                                      : theme.colors.on_surface_variant;
            children.push(property_divider(row.divider.harmonic_drift, accent));
        } else {
            children.push(property_row(model.clone(), translations.clone(), i, locale.as_str(), state->property_revision, enabled, edit, pick_texture, state->selection, can_pick_texture, theme, images));
        }
    }
    return cx::column({ .gap = 2 }, rstd::move(children)).align_x(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
