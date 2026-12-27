export module waywallen.vui_ui:plugins.settings_page;
import :presentation.error_text;
import :backend.plugin_translation;
import :icons.slots;
import :l10n.plugin_settings;
import :plugins.setting_schema;
import :plugins.settings_feed;
import :status.feed;
import :ui.rich_text;
import :ui.window_insets;
import :ui.text;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Color;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct PluginSettingsInputs {
    vui::state::Value<PluginSettingsSnapshot::Ptr> state;
    vui::state::Value<PluginTranslations::Ptr> translations;
    vui::state::Value<StatusSnapshot::Ptr> status;
    cx::Action<void(ref<str>, String)> edit;
    cx::Action<void()> reset, apply;
};

struct [[pmacro::derive("rstd::PartialEq")]] SettingSurface {
    using Node = SettingSurface;
    Color color;
    vui::CornerRadii radii;

    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
        auto &paint = context.paint();
        auto size = paint.size();
        paint.canvas().fill(vui::Shape::rounded_rect({ 0, 0, size.width, size.height }, radii), color);
        return context.draw_content();
    }
};

namespace {
namespace tr = l10n::plugin_settings;
using Role = mat::TypographyRole;
using Edit = cx::Action<void(String)>;

[[vui::compose]] auto tooltip(cx::Element child, String value) -> cx::Element {
    return rstd::move(child).modifier(
        mat::tooltip_trigger(mat::TooltipContent { [value = rstd::move(value)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = value.clone() });
        } }));
}

[[vui::compose]] auto resolution_caption(RendererResolution preset) -> String {
    switch (preset) {
    case RendererResolution::Auto:
        return tr::auto_();
    case RendererResolution::Custom:
        return tr::custom();
    case RendererResolution::Origin:
        return tr::origin();
    case RendererResolution::HD:
        return "720p"_Str;
    case RendererResolution::FHD:
        return "1080p"_Str;
    case RendererResolution::QHD:
        return "1440p"_Str;
    case RendererResolution::UHD:
        return "2160p"_Str;
    }
    return {};
}

[[vui::compose]] auto gpu_details(const StatusGpu &gpu) -> String {
    auto details = gpu.description.clone();
    const auto append = [&details](String next) {
        if (next.is_empty())
            return;
        if (!details.is_empty())
            details.push_str("\n"_str);
        details.push_str(next.as_str());
    };
    if (!gpu.driver.is_empty())
        append(tr::driver(gpu.driver.as_str()));
    auto pci = gpu.pci.clone();
    if (gpu.vendor != u32() || gpu.device != u32()) {
        if (!pci.is_empty())
            pci.push_str(" · "_str);
        pci.push_str(rstd::format("{:04x}:{:04x}", gpu.vendor, gpu.device).as_str());
    }
    if (!pci.is_empty())
        append(tr::pci(pci.as_str()));
    if (!gpu.render_node.is_empty())
        append(tr::render_node(gpu.render_node.as_str()));
    return details;
}

[[vui::compose]] auto render_node_chips(StatusSnapshot::Ptr status, String selected, bool enabled, Edit edit) -> cx::Element {
    Vec<cx::Element> chips;
    chips.push(mat::filter_chip({
        .label = tr::auto_(),
        .selected = selected.is_empty(),
        .on_click = mat::ClickAction { [edit] {
            edit(String {});
        } },
        .enabled = enabled,
        .show_selection_indicator = true,
    }));
    for (const auto &gpu : status->gpus) {
        auto name = rstd::format("{} {}:{}", gpu->driver.is_empty() ? "drm"_str : gpu->driver.as_str(), gpu->major, gpu->minor);
        auto tip = gpu_details(*gpu);
        auto chip = mat::filter_chip({
            .label = rstd::move(name),
            .selected =
                !gpu->render_node.is_empty() && gpu->render_node.as_str() == selected.as_str(),
            .on_click = mat::ClickAction { [edit, gpu = gpu.clone()] {
                edit(gpu->render_node.clone());
            } },
            .enabled = enabled && !gpu->render_node.is_empty(),
            .show_selection_indicator = true,
        });
        if (!tip.is_empty())
            chip = tooltip(rstd::move(chip), rstd::move(tip));
        chips.push(rstd::move(chip));
    }
    return cx::flow_row(rstd::move(chips), { .column_spacing = 6, .row_spacing = 6 });
}

auto display_number(Scalar value, bool integer) -> String {
    if (integer)
        return rstd::format("{}", i64(static_cast<long long>(value)));
    return rstd::format("{:.2f}", f64(value));
}

auto wire_number(Scalar value, bool integer) -> String {
    return integer ? display_number(value, true) : rstd::format("{}", f64(value));
}

[[vui::compose]] auto slider_field(RendererSettingRange range, String caption, String data, bool enabled,
                                   Edit edit, const mat::Theme &theme) -> cx::Element {
    auto parsed = rstd::from_str<f64>(data.as_str());
    const auto value = parsed && parsed->is_finite() ? parsed->to_primitive() : range.minimum;
    auto track = mat::slider({
        .label = caption.clone(),
        .value = value,
        .on_change = mat::ValueAction { [edit, integer = range.integer](Scalar number) {
            edit(wire_number(number, integer));
        } },
        .input = { .minimum = range.minimum,
                   .maximum = range.maximum,
                   .step = range.step,
                   .keyboard_step = range.step },
        .label_visibility = mat::SliderLabelVisibility::Never,
        .enabled = enabled,
    });
    return cx::row([&](cx::RowScope &row) {
               row.add(rstd::move(track).modifier(row.weight(1)));
               row.add(wrapped_text(display_number(value, range.integer), Role::LabelMedium, theme.colors.on_surface_variant)
                           .align_y(Alignment::Center));
           })
        .align_x(Alignment::Stretch);
}

auto numeric_text(ref<str> input, bool integer, bool positive) -> bool {
    bool first = true, dot = false;
    for (auto c : input->as_bytes()) {
        if (rstd::ascii::is_digit(c) || (first && !positive && c == u8('-'))) {
            first = false;
            continue;
        }
        if (!integer && !dot && c == u8('.')) {
            dot = true;
            first = false;
            continue;
        }
        return false;
    }
    return true;
}

struct SettingText {
    vui::TextEdit model;
    String published, draft;
};

[[vui::compose]] auto editing_field(String caption, String value, bool enabled, bool numeric, bool integer, bool positive,
                                    Edit edit) -> cx::Element {
    using TextState = rstd::rc::Rc<SettingText>;
    const auto remembered = cx::remember_ref<TextState>([value = value.clone()] {
        return rstd::rc::make_rc<SettingText>(SettingText {
            vui::TextEdit::create(value.as_str()).unwrap(),
            value.clone(),
            value.clone() });
    });
    auto editor = cx::require(remembered.get())->clone();
    const auto input = cx::snapshot(editor->model.value());
    const auto entered = input.value().text.text();
    if (enabled && !input.value().composing && (entered != editor->draft.as_str() || value != editor->published)) {
        cx::on_commit([editor, value = rstd::move(value), next = String::make(entered), numeric, integer, positive, edit](cx::CommittedContext &) mutable -> cx::ComposeResult<empty> {
            if (next != editor->draft) {
                if (!numeric || numeric_text(next.as_str(), integer, positive)) {
                    editor.get()->draft = next.clone();
                    editor.get()->published = rstd::move(value);
                    edit(rstd::move(next));
                } else
                    (void)editor.get()->model.set_text(editor->draft.as_str());
            } else if (value != editor->published) {
                editor.get()->draft = value.clone();
                editor.get()->published = rstd::move(value);
                (void)editor.get()->model.set_text(editor->draft.as_str());
            }
            return Ok(empty {});
        });
    }
    return mat::text_field({
                               .model = editor->model.clone(),
                               .label = caption.clone(),
                               .semantic_label = caption.clone(),
                               .variant = mat::TextFieldVariant::Outlined,
                               .enabled = enabled,
                               .input = { .propagate_escape = true },
                               .size = mat::TextFieldSize::ExtraSmall,
                           })
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto render_field(PluginSettingsSnapshot::Ptr state, RendererSettingSchema::Ptr schema,
                                   usize g, usize i, String caption, bool enabled, Edit edit,
                                   StatusSnapshot::Ptr status, PluginTranslations::Ptr translations, ref<str> locale,
                                   const mat::Theme &theme) -> cx::Element {
    const auto &field = schema->groups[g].fields[i];
    auto value = state->value(field);
    switch (field.control) {
    case RendererSettingControl::Switch:
        return cx::row({ mat::switch_control({
            .label = caption.clone(),
            .checked = value == "true"_str,
            .on_change = cx::Action<void(bool)> { [edit](bool checked) {
                edit(checked ? "true"_Str : "false"_Str);
            } },
            .enabled = enabled,
        }) });
    case RendererSettingControl::Slider:
        return slider_field(field.range, rstd::move(caption), String::make(value), enabled, edit, theme);
    case RendererSettingControl::Choice: {
        Vec<mat::ComboBoxItem> choices;
        usize selected {};
        for (usize n {}; n < field.choices.len(); ++n) {
            const auto &item = field.choices[n];
            if (item.value.as_str() == value)
                selected = n;
            choices.push({ cx::Key { n.to_primitive() }, translations->translate(item.label, locale) });
        }
        return mat::combo_box(
                   {
                       .label = caption.clone(),
                       .items = rstd::move(choices),
                       .selected = Some(cx::Key { selected.to_primitive() }),
                       .on_selected = cx::Action<void(cx::Key)> { [schema = schema.clone(), g, i, edit](cx::Key key) {
                           const auto &items = schema->groups[g].fields[i].choices;
                           for (usize n {}; n < items.len(); ++n)
                               if (key == cx::Key { n.to_primitive() }) {
                                   edit(items[n].value.clone());
                                   return;
                               }
                       } },
                       .enabled = enabled,
                       .show_label = false,
                   })
            .align_x(Alignment::Stretch);
    }
    case RendererSettingControl::Resolution: {
        Vec<cx::Element> chips;
        for (const auto &item : field.resolutions) {
            const auto current = item.value;
            chips.push(mat::filter_chip({
                .label = resolution_caption(item.preset),
                .selected = current == value,
                .on_click = mat::ClickAction { [edit, current] {
                    edit(String::make(current));
                } },
                .enabled = enabled,
                .show_selection_indicator = true,
            }));
        }
        return cx::flow_row(rstd::move(chips), { .column_spacing = 6, .row_spacing = 6 });
    }
    case RendererSettingControl::RenderNode:
        return render_node_chips(rstd::move(status), String::make(value), enabled, edit);
    case RendererSettingControl::Text:
    case RendererSettingControl::Number:
        return editing_field(rstd::move(caption), String::make(value), enabled, field.control == RendererSettingControl::Number, field.integer, field.unsigned_number, edit);
    }
    return {};
}

[[vui::compose]] auto setting_row(PluginSettingsSnapshot::Ptr state, RendererSettingSchema::Ptr schema,
                                  usize g, usize i, StatusSnapshot::Ptr status, PluginTranslations::Ptr translations,
                                  ref<str> locale, const PluginSettingsInputs &inputs, const mat::Theme &theme) -> cx::Element {
    const auto &group = schema->groups[g];
    const auto &field = group.fields[i];
    auto label = translations->translate(field.label, locale);
    auto hint = translations->translate(field.description, locale);
    const bool input = field.control == RendererSettingControl::Text || field.control == RendererSettingControl::Number;
    Vec<cx::Element> parts;
    if (!input || field.identity) {
        auto right = field.identity
                         ? tooltip(icons::render(icons::restart_alt(), 16, theme.colors.on_surface_variant), tr::restart())
                         : cx::Element {};
        if (input)
            parts.push(cx::row({ rstd::move(right) }).align_x(Alignment::Stretch));
        else
            parts.push(cx::row([&](cx::RowScope &row) {
                           row.add(wrapped_text(label.clone(), Role::LabelLarge, theme.colors.on_surface, row.weight(1)));
                           row.add(rstd::move(right));
                       }).align_x(Alignment::Stretch));
    }
    parts.push(render_field(state.clone(), schema.clone(), g, i, rstd::move(label), state->connected && state->loaded && !state->saving, Edit { [submit = inputs.edit, key = field.key.clone()](String value) {
                                submit(key.as_str(), rstd::move(value));
                            } },
                            rstd::move(status),
                            rstd::move(translations),
                            locale,
                            theme));
    if (!hint.is_empty())
        parts.push(rich_label(rstd::move(hint), theme.typography.get(Role::BodySmall), theme.colors.on_surface_variant, RichTextSource::AutoLink));
    const Scalar top = i == usize() ? 16 : 0;
    const Scalar bottom = i + usize(1) == group.fields.len() ? 16 : 0;
    auto background = SettingSurface { theme.colors.surface_container, { top, top, bottom, bottom } };
    return cx::column({ .modifier = cx::Modifier {}.then(background).padding(vui::Insets { 16, 8, 16, 8 }), .gap = 4 },
                      rstd::move(parts))
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto setting_list(PluginSettingsSnapshot::Ptr state, StatusSnapshot::Ptr status,
                                   PluginTranslations::Ptr translations, ref<str> locale,
                                   const PluginSettingsInputs &inputs, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> group_rows;
    if (!state->error.is_empty())
        group_rows.push(wrapped_text(error_text(state->error.as_str()), Role::BodySmall, theme.colors.error));
    if (state->schema) {
        auto schema = state->schema->clone();
        for (usize g {}; g < schema->groups.len(); ++g) {
            const auto &group = schema->groups[g];
            auto title = translations->translate(group.label, locale);
            if (title.is_empty())
                title = group.key.is_empty() ? tr::general() : group.key.clone();
            group_rows.push(wrapped_text(rstd::move(title),
                                         Role::TitleSmall,
                                         theme.colors.on_surface_variant,
                                         cx::Modifier {}.padding(vui::Insets { 4, 16, 0, 6 })));
            for (usize i {}; i < group.fields.len(); ++i) {
                const auto id = cx::group(cx::Key { group.fields[i].key.as_str() });
                group_rows.push(setting_row(state.clone(), schema.clone(), g, i, status.clone(), translations.clone(), locale, inputs, theme).key(cx::Key { group.fields[i].key.as_str() }));
            }
        }
    }
    return cx::column(
               { .modifier = cx::Modifier {}.padding(vui::Insets { 16, 4, 16, 24 }), .gap = 2 },
               rstd::move(group_rows))
        .align_x(Alignment::Stretch);
}
} // namespace

export [[vui::compose]] auto plugin_settings_overlay(Size viewport, const PluginSettingsInputs &inputs,
                                                     mat::ClickAction close) -> cx::Element {
    const auto theme = mat::current_theme();
    auto state = cx::read(inputs.state);
    auto translations = cx::read(inputs.translations);
    auto status = cx::read(inputs.status);
    const bool compact = viewport.width < mat::adaptive::MediumWidthLowerBound;
    auto title = tr::title(state->component_name.as_str());
    const bool can_reset = state->dirty && !state->saving;
    const bool can_apply = state->dirty && !state->saving && state->connected;
    auto scroll = *cx::require(cx::remember_ref<mat::TopAppBarScrollState>([] {
                                   return mat::TopAppBarScrollState {};
                               }).get());
    const auto overlap = cx::state(false);
    auto pane = mat::combo_box_host({
        .content = cx::Content { [state = rstd::move(state),
                                  status = rstd::move(status),
                                  translations = rstd::move(translations),
                                  inputs,
                                  theme,
                                  compact,
                                  scroll,
                                  overlap,
                                  can_reset,
                                  can_apply] [[vui::compose]] {
            const auto locale = cx::current_locale().message_locale;
            const auto scroll_ref = cx::node();
            auto rows =
                setting_list(state.clone(), status.clone(), translations.clone(), locale.as_str(), inputs, theme);
            auto view = cx::scroll_view(rstd::move(rows),
                                        { .motion = { .enabled = true, .synchronous_drag = true },
                                          .viewport_layout = { .fit_width = true, .fit_height = !compact } })
                            .reference(scroll_ref);
            auto listing = mat::with_top_app_bar_scroll({
                .scroll_view = scroll_ref,
                .state = scroll,
                .on_change = mat::ClickAction { [scroll, overlap] {
                    (void)overlap.set(scroll.progress().overlap_fraction > 0);
                } },
                .content = mat::interactive_scrollbar({ .viewport = rstd::move(view), .scroll = scroll_ref }),
            });
            auto footer = cx::row({ .modifier = cx::Modifier {}.padding(vui::Insets { 24, 12, 24, 16 }),
                                    .gap = 8,
                                    .arrangement = vui::MainAxisArrangement::End },
                                  { mat::button({
                                        .label = tr::reset(),
                                        .on_click = inputs.reset,
                                        .enabled = can_reset,
                                        .variant = mat::ButtonVariant::Text,
                                    }),
                                    mat::button({
                                        .label = tr::apply(),
                                        .on_click = inputs.apply,
                                        .enabled = can_apply,
                                        .variant = mat::ButtonVariant::Text,
                                    }) });
            return cx::column([&](cx::ColumnScope &page) {
                       page.add(rstd::move(listing).modifier(page.weight(1)));
                       page.add(rstd::move(footer).modifier(page.align(Alignment::Stretch)));
                   })
                .align_x(Alignment::Stretch)
                .align_y(Alignment::Stretch);
        } },
    });
    auto header = mat::top_app_bar({
        .title = title.clone(),
        .options = mat::TopAppBarOptions { .overlap_fraction =
                                               overlap.get() ? Scalar(1) : Scalar(0),
                                           .container_color = Some(Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = tr::back(),
                .on_click = close,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
    });
    return window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .width = compact ? None<Scalar>() : Some(min(Scalar(400), viewport.width)),
                     .max_height = compact ? None<Scalar>() : Some(Scalar(viewport.height * .8)),
                     .scrim = compact ? Some(Color { 0, 0, 0, 0 }) : None<Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(title)),
                     .size_motion = mat::DialogSizeMotion::Height },
        .app_bar =
            [item = rstd::move(header)] {
                return item;
            },
        .content =
            [item = rstd::move(pane)] {
                return item;
            },
    });
}
} // namespace waywallen::vui_ui
