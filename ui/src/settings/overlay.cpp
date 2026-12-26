module waywallen.vui_ui;
import :settings.overlay;
import :l10n.settings;
import :l10n.remote;
import :icons.slots;
import :images.thumbnail_types;
import :presentation.targets;
import :settings.about;
import :settings.disk_cache_preferences;
import :settings.exclusions;
import :settings.image_cache_preferences;
import :settings.language;
import :settings.page_feed;
import :settings.preferences;
import :settings.updates;
import :ui.byte_size;
import :ui.page_stack;
import :ui.text;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::min;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Color;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
struct [[pmacro::derive("rstd::PartialEq")]] RowSurface {
    using Node = RowSurface;
    Color color;
    vui::CornerRadii radii;

    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
        auto &paint = context.paint();
        const auto size = paint.size();
        paint.canvas().fill(vui::Shape::rounded_rect({ 0, 0, size.width, size.height }, radii), color);
        return context.draw_content();
    }
};

namespace {
namespace tr = l10n::settings;
using Role = mat::TypographyRole;
using Label = String (tr::Messages::*)() const;
enum class SettingsPage { Main,
                          Windows,
                          Playback };

auto caption(String title, const mat::Theme &theme, String hint = {}) -> cx::Element {
    auto main = wrapped_text(rstd::move(title), Role::LabelLarge, theme.colors.on_surface);
    if (hint.is_empty())
        return main;
    return cx::column({ .gap = 2 },
                      { rstd::move(main), wrapped_text(rstd::move(hint), Role::BodySmall, theme.colors.on_surface_variant) });
}

auto preference_row(cx::Element heading, Vec<cx::Element> controls) -> cx::Element {
    return cx::row({ .gap = 8, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
               row.add(rstd::move(heading).modifier(row.weight(1)));
               for (auto &control : controls)
                   row.add(rstd::move(control));
           })
        .align_x(Alignment::Stretch);
}

void section(Vec<cx::Element> &target, String title, Vec<cx::Element> content, const mat::Theme &theme,
             Option<cx::Element> link = {}) {
    target.push(wrapped_text(rstd::move(title),
                             Role::TitleSmall,
                             theme.colors.on_surface_variant,
                             cx::Modifier {}.padding(vui::Insets { 4, 16, 0, 6 }))
                    .align_x(Alignment::Stretch));
    for (usize index; index < content.len(); ++index) {
        const Scalar first = index == usize(0) ? 16 : 0;
        const Scalar last = !link && index + usize(1) == content.len() ? 16 : 0;
        auto background = RowSurface { theme.colors.surface_container, { first, first, last, last } };
        target.push(cx::column({ .modifier = cx::Modifier {}.then(background).padding(vui::Insets { 16, 8, 16, 8 }),
                                 .horizontal = Some(Alignment::Stretch) },
                               { rstd::move(content[index]) })
                        .align_x(Alignment::Stretch));
    }
    if (link)
        target.push(rstd::move(link).unwrap());
}

template <class T>
auto set_preference(const SettingsOverlayInputs &inputs, T AppearancePreferences::*field, T value) {
    auto current = vui::state::read(inputs.preferences);
    if (current) {
        auto next = current->value();
        next.*field = rstd::move(value);
        inputs.save(rstd::move(next));
    }
}

template <class T>
struct Choice {
    T value;
    Label text;
};

template <class T>
[[vui::compose]] auto segments(slice<Choice<T>> choices, T checked, const SettingsOverlayInputs &inputs,
                               T AppearancePreferences::*field) -> cx::Element {
    const auto messages = tr::messages();
    Vec<mat::SegmentedButtonItem> rows;
    for (const auto &choice : choices)
        rows.push({ .key = cx::Key { vui::Serial(choice.value) },
                    .label = (messages.*choice.text)(),
                    .selected = choice.value == checked });
    return mat::single_choice_segmented_button_row({
        .items = rstd::move(rows),
        .on_selected = cx::Action<void(cx::Key)> { [choices, inputs, field](cx::Key key) {
            for (const auto &choice : choices)
                if (key == cx::Key { vui::Serial(choice.value) }) {
                    set_preference(inputs, field, choice.value);
                    return;
                }
        } },
        .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
    });
}

[[vui::compose]] auto combo(String label_text, slice<Label> choices, u32 selected, Scalar width,
                            bool enabled, SettingField field, const SettingsOverlayInputs &inputs, bool show_label = false)
    -> cx::Element {
    const auto messages = tr::messages();
    Vec<mat::ComboBoxItem> items;
    for (usize index; index < choices.len(); ++index)
        items.push({ cx::Key { index.to_primitive() }, (messages.*choices[index])() });
    if (selected.to_primitive() >= choices.len().to_primitive())
        selected = u32(0);
    return mat::combo_box(
               {
                   .label = rstd::move(label_text),
                   .items = rstd::move(items),
                   .selected = Some(cx::Key { selected.to_primitive() }),
                   .on_selected =
                       cx::Action<void(cx::Key)> {
                           [edit = inputs.edit, field, num = choices.len()](cx::Key key) {
                               for (usize i; i < num; ++i)
                                   if (key == cx::Key { i.to_primitive() }) {
                                       edit({ field, u32(i.to_primitive()), {} });
                                       return;
                                   }
                           } },
                   .enabled = enabled,
                   .show_label = show_label,
               })
        .width(width);
}

[[vui::compose]] auto languages(const AppearancePreferences &prefs, const SettingsOverlayInputs &inputs) -> cx::Element {
    Vec<mat::ComboBoxItem> items;
    items.push({ cx::Key { ""_str }, tr::system() });
    auto selected = cx::Key { ""_str };
    for (const auto &language : ui_languages()) {
        items.push({ cx::Key { language.id }, String::make(language.native_name) });
        if (prefs.language.as_str() == language.id)
            selected = cx::Key { language.id };
    }
    return mat::combo_box({
                              .label = tr::language(),
                              .items = rstd::move(items),
                              .selected = Some(rstd::move(selected)),
                              .on_selected = cx::Action<void(cx::Key)> { [inputs](cx::Key key) {
                                  if (key == cx::Key { ""_str }) {
                                      set_preference(
                                          inputs,
                                          &AppearancePreferences::language,
                                          String {});
                                      return;
                                  }
                                  for (const auto &language : ui_languages())
                                      if (key == cx::Key { language.id }) {
                                          set_preference(inputs,
                                                         &AppearancePreferences::language,
                                                         String::make(language.id));
                                          return;
                                      }
                              } },
                              .show_label = false,
                          })
        .width(180);
}

[[vui::compose]] auto output_menu(SettingsSnapshot::Ptr current, const SettingsOverlayInputs &inputs) -> cx::Element {
    Vec<mat::ComboBoxItem> items;
    items.push({ cx::Key { ""_str }, tr::pref_default_device() });
    const auto selected = current->output.as_str();
    bool present = selected.is_empty();
    for (const auto &device : current->outputs) {
        present = present || selected == device.id.as_str();
        items.push({ cx::Key { device.id.as_str() }, device.label.is_empty() ? device.id.clone() : device.label.clone() });
    }
    if (!present)
        items.push({ cx::Key { selected }, tr::pref_device_unavailable(selected) });
    return mat::combo_box(
               {
                   .label = tr::pref_audio_output(),
                   .items = rstd::move(items),
                   .selected = Some(cx::Key { selected }),
                   .on_selected =
                       cx::Action<void(cx::Key)> {
                           [edit = inputs.edit, current = current.clone()](cx::Key key) {
                               if (key == cx::Key { ""_str }) {
                                   edit({ SettingField::AudioOutput, {}, {} });
                                   return;
                               }
                               for (const auto &output : current->outputs)
                                   if (key == cx::Key { output.id.as_str() }) {
                                       edit({ SettingField::AudioOutput, {}, output.id.clone() });
                                       return;
                                   }
                           } },
                   .enabled = current->loaded,
                   .show_label = false,
               })
        .width(260);
}

[[vui::compose]] auto toggle(String title, bool checked, bool enabled, cx::Action<void(bool)> change,
                             const mat::Theme &theme, String hint = {}) -> cx::Element {
    auto button = mat::switch_control({
        .label = title.clone(),
        .checked = checked,
        .on_change = change,
        .enabled = enabled,
    });
    return preference_row(caption(rstd::move(title), theme, rstd::move(hint)), cx::elements({ rstd::move(button) }));
}

auto toggle_edit(const SettingsOverlayInputs &inputs, SettingField field) -> cx::Action<void(bool)> {
    return cx::Action<void(bool)> { [edit = inputs.edit, field](bool checked) {
        edit({ field, u32(checked), {} });
    } };
}

[[vui::compose]] auto system_wallpaper(const SettingsOverlayInputs &inputs, const SettingsSnapshot &settings,
                                       const mat::Theme &theme) -> cx::Element {
    const auto confirm = cx::state(false);
    const auto manage = inputs.manage_snapshots;
    const bool enabled = settings.values.system_wallpaper_enabled;
    const bool available = settings.loaded && !settings.snapshot_busy;
    auto controls = cx::elements({
        toggle(tr::pref_system_wallpaper(), enabled, available, toggle_edit(inputs, SettingField::SystemWallpaper), theme, tr::pref_system_wallpaper_hint()),
        cx::row({ .gap = 8 },
                cx::elements({
                    mat::button({
                        .label = tr::pref_retake_snapshot(),
                        .on_click = mat::ClickAction { [manage] {
                            manage(SnapshotAction::Retake);
                        } },
                        .enabled = available && enabled,
                        .variant = mat::ButtonVariant::Text,
                    }),
                    mat::button({
                        .label = tr::pref_clear_snapshots(),
                        .on_click = mat::ClickAction { [confirm] {
                            (void)confirm.set(true);
                        } },
                        .enabled = available,
                        .variant = mat::ButtonVariant::Text,
                    }),
                })),
    });
    if (confirm.get()) {
        const auto dismiss = mat::ClickAction { [confirm] {
            (void)confirm.set(false);
        } };
        controls.push(mat::alert_dialog({
            .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [dismiss](vui::PopupCloseReason) {
                dismiss();
            } },
            .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
                return mat::text({ .value = tr::pref_confirm_clear_snapshots() });
            } }),
            .text = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
                return mat::text({ .value = tr::pref_clear_snapshots_message() });
            } }),
            .dismiss_button = [dismiss] {
                return mat::button({ .label = tr::pref_cancel(), .on_click = dismiss, .variant = mat::ButtonVariant::Text });
            },
            .confirm_button = [dismiss, manage, available] {
                return mat::button({
                    .label = tr::pref_clear_snapshots(),
                    .on_click = mat::ClickAction { [dismiss, manage] {
                        dismiss();
                        manage(SnapshotAction::Clear);
                    } },
                    .enabled = available,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        }));
    }
    return cx::column({ .gap = 4 }, rstd::move(controls));
}

[[vui::compose]] auto slider_row(String title, String units, u32 value, unsigned low, unsigned high, unsigned step,
                                 const SettingsOverlayInputs &inputs, SettingField field, bool enabled, Scalar width,
                                 const mat::Theme &theme) -> cx::Element {
    auto control =
        mat::slider({
                        .label = title.clone(),
                        .value = Scalar(value.to_primitive()),
                        .on_change = mat::ValueAction { [edit = inputs.edit, field](Scalar next) {
                            edit({ field, u32(unsigned(next + .5f)), {} });
                        } },
                        .input = { .minimum = Scalar(low),
                                   .maximum = Scalar(high),
                                   .step = Scalar(step),
                                   .keyboard_step = Scalar(step) },
                        .label_visibility = mat::SliderLabelVisibility::Never,
                        .enabled = enabled,
                    })
            .width(width);
    auto number = wrapped_text(rstd::format("{}", value), Role::BodyMedium, theme.colors.on_surface_variant);
    return preference_row(caption(rstd::move(title), theme),
                          cx::elements({ rstd::move(control),
                                         rstd::move(number),
                                         wrapped_text(rstd::move(units), Role::BodyMedium, theme.colors.on_surface_variant) }));
}

[[vui::compose]] auto rotation_interval(u32 value, bool enabled, const SettingsOverlayInputs &inputs,
                                        const mat::Theme &theme) -> cx::Element {
    const auto model = cx::remember_ref<vui::TextEdit>([value] {
        return vui::TextEdit::create(rstd::format("{}", value).as_str()).unwrap();
    });
    auto *text = cx::require(model.get());
    const auto focused = cx::state(false);
    const auto focus = focused.get();
    const auto content = cx::snapshot(text->value());
    const auto entry = content.value().text.text();
    const auto parsed = entry.is_empty() ? Some(u32(0)) : rstd::from_str<u32>(entry).ok();
    cx::on_commit([enabled, focus, parsed, value, text, edit = inputs.edit](cx::CommittedContext &) -> cx::ComposeResult<empty> {
        if (!enabled)
            return Ok(empty {});
        if (focus) {
            if (parsed && *parsed != value)
                edit({ SettingField::RotationInterval, *parsed, {} });
        } else {
            (void)text->set_text(rstd::format("{}", value).as_str());
        }
        return Ok(empty {});
    });
    auto field = mat::text_field({
                                     .model = text->clone(),
                                     .placeholder = tr::pref_interval(),
                                     .semantic_label = tr::pref_rotation_interval(),
                                     .variant = mat::TextFieldVariant::Outlined,
                                     .enabled = enabled,
                                     .input = { .propagate_escape = true },
                                     .size = mat::TextFieldSize::ExtraSmall,
                                 })
                     .width(120);
    field = cx::on_focus_changed(rstd::move(field), cx::FocusChangedAction { [focused](vui::FocusState next) {
                                     (void)focused.set(next.is_focused);
                                 } });
    return preference_row(caption(tr::pref_rotation_interval(), theme),
                          cx::elements(
                              { rstd::move(field), wrapped_text(tr::pref_s(), Role::BodyMedium, theme.colors.on_surface_variant) }));
}

auto cache_slider_row(cx::Element slider, String value, String maximum, const mat::Theme &theme,
                      Scalar width) -> cx::Element {
    constexpr Scalar value_width = 64;
    const auto slider_width = rstd::cmp::max(Scalar(1), width - 2 * (16 + 16) - value_width - 8);
    auto measure = mat::text({
        .value = rstd::move(maximum),
        .role = Role::LabelMedium,
        .color = Some(vui::Color { 0, 0, 0, 0 }),
        .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
        .alignment = Some(vui::TextAlignment::End),
    });
    auto label = mat::text({
        .value = rstd::move(value),
        .role = Role::LabelMedium,
        .color = Some(vui::Color(theme.colors.on_surface_variant)),
        .alignment = Some(vui::TextAlignment::End),
    });
    auto value_label =
        cx::stack({ .modifier = cx::Modifier {}.width(value_width) }, { rstd::move(measure), rstd::move(label) });
    return cx::row({ .gap = 8, .vertical = Some(Alignment::Center) },
                   { rstd::move(slider).width(slider_width), rstd::move(value_label) })
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto preview_quality_control(const SettingsOverlayInputs &inputs, const mat::Theme &theme) -> cx::Element {
    static constexpr Choice<PreviewQuality> choices[] {
        { PreviewQuality::Economy, &tr::Messages::pref_preview_economy },
        { PreviewQuality::Balanced, &tr::Messages::pref_preview_balanced },
        { PreviewQuality::Full, &tr::Messages::pref_preview_full },
    };
    const auto quality = cx::read(inputs.image_caches).preview_quality;
    const auto messages = tr::messages();
    Vec<mat::ComboBoxItem> items;
    for (const auto &choice : choices)
        items.push({ cx::Key { vui::Serial(choice.value) }, (messages.*choice.text)() });
    auto hint = quality == PreviewQuality::Economy ? tr::pref_preview_economy_hint()
                : quality == PreviewQuality::Full  ? tr::pref_preview_full_hint()
                                                   : tr::pref_preview_balanced_hint();
    auto menu = mat::combo_box({
        .label = tr::pref_preview_quality(),
        .items = rstd::move(items),
        .selected = Some(cx::Key { vui::Serial(quality) }),
        .on_selected = cx::Action<void(cx::Key)> { [set = inputs.set_image_cache](cx::Key key) {
            for (const auto &choice : choices)
                if (key == cx::Key { vui::Serial(choice.value) }) {
                    set({ .preview_quality = Some(PreviewQuality(choice.value)) });
                    return;
                }
        } },
        .show_label = false,
    });
    return preference_row(caption(tr::pref_preview_quality(), theme, rstd::move(hint)),
                          cx::elements({ rstd::move(menu).width(160) }));
}

[[vui::compose]] auto gif_fps_control(const SettingsOverlayInputs &inputs, const mat::Theme &theme,
                                      Scalar width) -> cx::Element {
    const auto fps = cx::read(inputs.image_caches).gif_fps;
    const auto step = Scalar(gif_fps_step.to_primitive());
    const auto maximum = Scalar(gif_fps_maximum.to_primitive());
    auto slider = mat::slider({
        .label = tr::pref_gif_fps_limit(),
        .value = Scalar(fps.to_primitive()),
        .on_change = mat::ValueAction { [set = inputs.set_image_cache](Scalar value) {
            set({ .gif_fps = Some(normalize_gif_fps(f64(value))) });
        } },
        .input = { .minimum = step, .maximum = maximum, .step = step, .keyboard_step = step },
        .label_visibility = mat::SliderLabelVisibility::Never,
    });
    return cx::column({ .gap = 4 },
                      { caption(tr::pref_gif_fps_limit(), theme),
                        cache_slider_row(rstd::move(slider),
                                         tr::pref_fps(i64(fps.to_primitive())),
                                         tr::pref_fps(i64(gif_fps_maximum.to_primitive())),
                                         theme,
                                         width) })
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto image_cache_controls(ImageCacheBudget budget, const SettingsOverlayInputs &inputs,
                                           const mat::Theme &theme, Scalar width) -> cx::Element {
    const auto cache = cx::read(inputs.image_caches);
    const bool decode = budget == ImageCacheBudget::Decode;
    auto title = decode ? tr::pref_decode_cache() : tr::pref_gpu_cache();
    auto hint = decode ? tr::pref_decode_cache_hint() : tr::pref_gpu_cache_hint();
    const auto value = decode ? cache.decode_mib : cache.texture_mib;
    const auto maximum = image_cache_limit_mib(budget);
    const auto step = Scalar(image_cache_step_mib.to_primitive());
    auto slider = mat::slider({
        .label = title.clone(),
        .value = Scalar(value.to_primitive()),
        .on_change = mat::ValueAction { [budget, set = inputs.set_image_cache](Scalar next) {
            auto mib = Some(normalize_image_cache_mib(f64(next), budget));
            if (budget == ImageCacheBudget::Decode)
                set({ .decode_mib = rstd::move(mib) });
            else
                set({ .texture_mib = rstd::move(mib) });
        } },
        .input = { .minimum = 0, .maximum = Scalar(maximum.to_primitive()), .step = step, .keyboard_step = step },
        .label_visibility = mat::SliderLabelVisibility::Never,
    });
    return cx::column({ .gap = 4 },
                      {
                          caption(rstd::move(title), theme, rstd::move(hint)),
                          cache_slider_row(rstd::move(slider),
                                           tr::pref_mib(i64(value.to_primitive())),
                                           tr::pref_mib(i64(maximum.to_primitive())),
                                           theme,
                                           width),
                      })
        .align_x(Alignment::Stretch);
}

template <class View>
[[vui::compose]] auto disk_cache_controls(const DiskCacheInputs<View> &inputs, String title,
                                          const mat::Theme &theme, Scalar width) -> cx::Element {
    const auto cache = cx::read(inputs.view);
    const auto draft = cx::state(None<u32>());
    const auto &edited = draft.get();
    const auto preview = edited ? *edited : cache.maximum_mib;
    const auto units = l10n::remote::messages();
    const auto capacity_text = [units, words = tr::messages()](u32 mib) {
        if (mib == u32())
            return words.pref_none();
        return format_byte_size(double(mib.to_primitive()) * double(disk_cache_mib.to_primitive()), units);
    };
    const bool enabled = cache.available && !cache.busy;
    auto slider = mat::slider({
        .label = title.clone(),
        .value = Scalar(preview.to_primitive()),
        .on_change = mat::ValueAction { [draft](Scalar value) {
            (void)draft.set(Some(u32(unsigned(value + .5f))));
        } },
        .input = {
            .minimum = Scalar(disk_cache_minimum_mib.to_primitive()),
            .maximum = Scalar(disk_cache_maximum_mib.to_primitive()),
            .step = Scalar(disk_cache_step_mib.to_primitive()),
            .keyboard_step = Scalar(disk_cache_step_mib.to_primitive()),
        },
        .label_visibility = mat::SliderLabelVisibility::Never,
        .enabled = enabled,
        .interaction = {
            .drag_phase = Some(cx::Action<void(vui::SliderDragPhase)> { [draft](vui::SliderDragPhase phase) {
                if (phase == vui::SliderDragPhase::Cancelled)
                    (void)draft.set(None<u32>());
            } }),
            .value_change_finished = Some(cx::Action<void()> { [draft, submit = inputs.set_maximum] {
                if (auto current = vui::state::read(draft.value()); current && current->value()) {
                    submit(*current->value());
                    (void)draft.set(None<u32>());
                }
            } }),
        },
    });
    auto usage = cache.available && cache.maximum_mib != u32 {}
                     ? tr::pref_cache_usage(format_byte_size(double(cache.bytes_used.to_primitive()), units).as_str(),
                                            capacity_text(cache.maximum_mib).as_str())
                     : String {};
    return cx::column({ .gap = 4 },
                      {
                          preference_row(caption(rstd::move(title), theme, rstd::move(usage)),
                                         cx::elements({
                                             mat::button({
                                                 .label = tr::pref_clear(),
                                                 .on_click = inputs.clear,
                                                 .enabled = enabled && cache.bytes_used != u64 {},
                                                 .variant = mat::ButtonVariant::Text,
                                             }),
                                         })),
                          caption(tr::pref_maximum_cache_size(), theme),
                          cache_slider_row(
                              rstd::move(slider),
                              capacity_text(preview),
                              capacity_text(disk_cache_maximum_mib),
                              theme,
                              width),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto settings_body(const SettingsOverlayInputs &inputs, const AppearancePreferences &prefs,
                                    SettingsSnapshot::Ptr settings, const mat::Theme &theme, Scalar width,
                                    cx::State<SettingsPage> page) -> cx::Element {
    const auto &global = settings->values;
    const bool ready = settings->loaded;
    const auto slider_width = min(Scalar(186), width * Scalar(.40));
    static constexpr Choice<ThemePreference> themes[] { { ThemePreference::Light, &tr::Messages::light },
                                                        { ThemePreference::Dark, &tr::Messages::dark },
                                                        { ThemePreference::System, &tr::Messages::system } };
    static constexpr Choice<AccentPreference> accents[] {
        { AccentPreference::Custom, &tr::Messages::custom },
        { AccentPreference::System, &tr::Messages::system }
    };
    auto accent_line = preference_row(caption(tr::accent_color(), theme),
                                      cx::elements({ segments(slice<Choice<AccentPreference>>::from_array(accents),
                                                              prefs.accent,
                                                              inputs,
                                                              &AppearancePreferences::accent) }));
    if (prefs.accent == AccentPreference::Custom) {
        const auto color = prefs.accent_rgb | u32(0xff000000);
        auto swatch = mat::color_wheel_picker_button(
                          {
                              .title = tr::accent_color(),
                              .value = color,
                              .on_change = mat::ColorPickerChange { [inputs](mat::Argb selected) {
                                  set_preference(inputs,
                                                 &AppearancePreferences::accent_rgb,
                                                 selected & u32(0x00ffffff));
                              } },
                              .options = { .supports_alpha = false },
                          })
                          .width(96)
                          .align_x(Alignment::End);
        accent_line = cx::column({ .gap = 4 }, { rstd::move(accent_line), rstd::move(swatch) });
    }
    Vec<cx::Element> rows;
    section(rows,
            tr::appearance(),
            cx::elements({ preference_row(caption(tr::theme(), theme),
                                          cx::elements({ segments(slice<Choice<ThemePreference>>::from_array(themes),
                                                                  prefs.theme,
                                                                  inputs,
                                                                  &AppearancePreferences::theme) })),
                           rstd::move(accent_line),
                           preference_row(caption(tr::language(), theme), cx::elements({ languages(prefs, inputs) })) }),
            theme);

    constexpr Label replay_labels[] {
        &tr::Messages::pref_any_window,
        &tr::Messages::pref_focused_window,
        &tr::Messages::pref_maximized_window,
        &tr::Messages::pref_fullscreen_window,
        &tr::Messages::pref_session_locked,
        &tr::Messages::pref_session_inactive,
        &tr::Messages::pref_gamemode_is_active,
        &tr::Messages::pref_on_battery
    };
    constexpr Label replay_actions[] { &tr::Messages::pref_none,
                                       &tr::Messages::pref_mute,
                                       &tr::Messages::pref_pause,
                                       &tr::Messages::pref_stop };
    constexpr Label non_stop_actions[] { &tr::Messages::pref_none,
                                         &tr::Messages::pref_mute,
                                         &tr::Messages::pref_pause };
    constexpr Label replay_scopes[] { &tr::Messages::pref_current_display, &tr::Messages::pref_all_displays };
    const auto messages = tr::messages();
    auto replay_rows = Vec<cx::Element> {};
    for (unsigned i = 0; i < 8; ++i) {
        const auto keyed = cx::group(cx::Key { vui::Serial(i) });
        auto title = (messages.*replay_labels[i])();
        auto heading = caption(title.clone(), theme);
        Vec<cx::Element> row;
        const auto actions = i < 2 ? slice<Label>::from_array(non_stop_actions) : slice<Label>::from_array(replay_actions);
        if (i < 4 && (global.action[i] == u32(2) || (i == 3 && global.action[i] == u32(3))))
            row.push(combo(tr::pref_applies_to(), slice<Label>::from_array(replay_scopes), global.scope[i], 120, ready, SettingField(static_cast<unsigned>(SettingField::AnyWindowScope) + i), inputs, true));
        row.push(combo(rstd::move(title), actions, global.action[i], 120, ready, SettingField(static_cast<unsigned>(SettingField::AnyWindow) + i), inputs));
        replay_rows.push(preference_row(rstd::move(heading), rstd::move(row)));
    }
    replay_rows.push(slider_row(tr::pref_resume_delay(), tr::pref_ms(), global.resume_delay, 0, 2000, 50, inputs, SettingField::ResumeDelay, ready, slider_width, theme));
    section(rows, tr::pref_auto_replay(), rstd::move(replay_rows), theme, Some(exclusion_link(tr::pref_excluded_windows(), ready, mat::ClickAction { [page] {
                                                                                                  (void)page.set(SettingsPage::Windows);
                                                                                              } },
                                                                                              theme)));

    auto login_label = caption(tr::pref_start_at_login(), theme);
    if (!settings->autostart_unavailable.is_empty()) {
        auto reason = mat::tooltip_trigger(
            [settings = settings.clone()] {
                return mat::plain_tooltip({ .label = settings->autostart_unavailable.clone() });
            },
            { .passive_hover = true });
        login_label = rstd::move(login_label).modifier(reason);
    }
    auto behavior = cx::elements({
        toggle(tr::pref_auto_expand_sidebar(),
               prefs.sidebar_auto_expand,
               true,
               cx::Action<void(bool)> { [inputs](bool checked) {
                   set_preference(inputs, &AppearancePreferences::sidebar_auto_expand, checked);
               } },
               theme,
               tr::pref_auto_expand_hint()),
        toggle(tr::pref_single_ui_instance(),
               cx::read(inputs.single_ui_instance),
               inputs.single_ui_supported,
               inputs.set_single_ui_instance,
               theme,
               tr::pref_single_ui_hint()),
        toggle(tr::pref_quit_ui_with_daemon(),
               cx::read(inputs.quit_with_daemon),
               true,
               inputs.set_quit_with_daemon,
               theme,
               tr::pref_quit_ui_hint()),
#if LITO_FEAT_UPDATE_CHECK
        toggle(tr::pref_check_for_updates(),
               cx::read(inputs.updates)->enabled,
               true,
               inputs.set_update_check,
               theme,
               tr::pref_check_updates_hint()),
#endif
        preference_row(rstd::move(login_label),
                       cx::elements({ mat::switch_control({
                           .label = tr::pref_start_at_login(),
                           .checked = settings->autostart,
                           .on_change = inputs.set_autostart,
                           .enabled = settings->autostart_supported && !settings->autostart_busy,
                       }) })),
        toggle(tr::pref_hide_tray_icon(),
               global.hide_tray,
               ready,
               toggle_edit(inputs, SettingField::HideTray),
               theme,
               tr::pref_hide_tray_hint()),
        toggle(tr::pref_allow_duplicate_renderers(),
               global.duplicate_renderers,
               ready,
               toggle_edit(inputs, SettingField::DuplicateRenderers),
               theme),
        toggle(tr::pref_mouse_forwarding(),
               global.pointer_forwarding,
               ready,
               toggle_edit(inputs, SettingField::PointerForwarding),
               theme),
        toggle(tr::pref_plugin_update_notifications(),
               global.plugin_updates,
               ready,
               toggle_edit(inputs, SettingField::PluginUpdates),
               theme),
    });
    if (settings->system_wallpaper_supported)
        behavior.push(system_wallpaper(inputs, *settings, theme));
    section(rows, tr::pref_behavior(), rstd::move(behavior), theme);

    constexpr Label transition_modes[] { &tr::Messages::pref_none,
                                         &tr::Messages::pref_fade,
                                         &tr::Messages::pref_wipe,
                                         &tr::Messages::pref_grow };
    constexpr Label directions[] {
        &tr::Messages::pref_left_to_right,
        &tr::Messages::pref_top_left_to_bottom_right,
        &tr::Messages::pref_top_to_bottom,
        &tr::Messages::pref_top_right_to_bottom_left,
        &tr::Messages::pref_right_to_left,
        &tr::Messages::pref_bottom_right_to_top_left,
        &tr::Messages::pref_bottom_to_top,
        &tr::Messages::pref_bottom_left_to_top_right
    };
    auto effects = cx::elements({
        toggle(tr::pref_blur_while_paused(), global.blur, ready, toggle_edit(inputs, SettingField::Blur), theme),
        slider_row(tr::pref_blur_radius(),
                   tr::pref_px(),
                   global.blur_radius,
                   1,
                   64,
                   1,
                   inputs,
                   SettingField::BlurRadius,
                   ready && global.blur,
                   slider_width,
                   theme),
        preference_row(caption(tr::pref_wallpaper_transition(), theme),
                       cx::elements({ combo(tr::pref_wallpaper_transition(),
                                            slice<Label>::from_array(transition_modes),
                                            global.transition_kind,
                                            180,
                                            ready,
                                            SettingField::Transition,
                                            inputs) })),
        slider_row(tr::pref_transition_duration(),
                   tr::pref_ms(),
                   global.transition_duration,
                   100,
                   3000,
                   100,
                   inputs,
                   SettingField::TransitionDuration,
                   ready && global.transition_kind != u32(0),
                   slider_width,
                   theme),
    });
    if (global.transition_kind == u32(2))
        effects.push(preference_row(caption(tr::pref_wipe_direction(), theme),
                                    cx::elements({ combo(tr::pref_wipe_direction(),
                                                         slice<Label>::from_array(directions),
                                                         u32(((global.wipe_direction.to_primitive() + 22) / 45) % 8),
                                                         220,
                                                         ready,
                                                         SettingField::WipeDirection,
                                                         inputs) })));
    if (global.transition_kind == u32(3)) {
        effects.push(slider_row(tr::pref_grow_center_horizontal(), tr::pref_percent(), global.grow_x, 0, 100, 5, inputs, SettingField::GrowX, ready, slider_width, theme));
        effects.push(slider_row(tr::pref_grow_center_vertical(), tr::pref_percent(), global.grow_y, 0, 100, 5, inputs, SettingField::GrowY, ready, slider_width, theme));
    }
    section(rows, tr::pref_effect(), rstd::move(effects), theme);
    section(rows,
            tr::pref_audio(),
            cx::elements({
                toggle(tr::pref_enable_audio(), global.audio, ready, toggle_edit(inputs, SettingField::EnableAudio), theme),
                toggle(tr::pref_enable_audio_capture(),
                       global.audio_capture,
                       ready,
                       toggle_edit(inputs, SettingField::AudioCapture),
                       theme),
                preference_row(
                    caption(tr::pref_audio_output(), theme),
                    cx::elements({ output_menu(settings.clone(), inputs) })),
                slider_row(tr::pref_volume(),
                           tr::pref_percent(),
                           global.volume,
                           0,
                           100,
                           1,
                           inputs,
                           SettingField::Volume,
                           ready,
                           slider_width,
                           theme),
                toggle(tr::pref_mute_for_other_active_playback_streams(),
                       global.mute_other_audio,
                       ready,
                       toggle_edit(inputs, SettingField::MuteOtherAudio),
                       theme),
                slider_row(tr::pref_mute_fade(),
                           tr::pref_ms(),
                           global.audio_fade,
                           0,
                           2000,
                           100,
                           inputs,
                           SettingField::AudioFade,
                           ready,
                           slider_width,
                           theme),
            }),
            theme,
            Some(exclusion_link(tr::pref_excluded_playback_streams(),
                                ready && settings->playback_exclusions_supported,
                                mat::ClickAction { [page, refresh = inputs.refresh_playback_streams] {
                                    (void)page.set(SettingsPage::Playback);
                                    refresh();
                                } },
                                theme)));

    constexpr Label modes[] { &tr::Messages::pref_sequential,
                              &tr::Messages::pref_shuffle,
                              &tr::Messages::pref_random };
    section(rows,
            tr::pref_rotation(),
            cx::elements({
                preference_row(caption(tr::pref_queue_mode(), theme),
                               cx::elements({ combo(tr::pref_queue_mode(),
                                                    slice<Label>::from_array(modes),
                                                    global.queue_mode,
                                                    180,
                                                    ready,
                                                    SettingField::QueueMode,
                                                    inputs) })),
                rotation_interval(global.rotation_interval, ready, inputs, theme),
            }),
            theme);
    section(rows, tr::pref_previews(), cx::elements({ preview_quality_control(inputs, theme), gif_fps_control(inputs, theme, width) }), theme);
    section(rows, tr::pref_cache(), cx::elements({
                                        image_cache_controls(ImageCacheBudget::Decode, inputs, theme, width),
                                        image_cache_controls(ImageCacheBudget::Texture, inputs, theme, width),
                                        disk_cache_controls(inputs.network_cache, tr::pref_network_image_cache(), theme, width),
                                        disk_cache_controls(inputs.local_cache, tr::pref_local_thumbnail_cache(), theme, width),
                                    }),
            theme);
    section(rows,
            tr::pref_debug(),
            cx::elements({
                toggle(tr::pref_diagnostics_panel(),
                       cx::read(inputs.diagnostics_panel),
                       true,
                       inputs.set_diagnostics_panel,
                       theme,
                       tr::pref_diagnostics_panel_hint()),
                toggle(tr::pref_debug_logging(),
                       global.debug_log,
                       ready && !settings->ww_log_active,
                       toggle_edit(inputs, SettingField::DebugLogging),
                       theme,
                       settings->ww_log_active ? tr::pref_disabled_because_ww_log_is_set() : tr::pref_debug_logging_hint()),
                preference_row(caption(tr::pref_log_folder(), theme),
                               cx::elements({ mat::button({
                                   .label = tr::pref_open(),
                                   .on_click = mat::ClickAction { [settings = settings.clone(), open = inputs.open_log] {
                                       open(settings->log_directory.as_str());
                                   } },
                                   .enabled = !settings->log_directory.is_empty(),
                                   .variant = mat::ButtonVariant::Text,
                               }) })),
            }),
            theme);
    return cx::column({ .gap = 2 }, rstd::move(rows)).align_x(Alignment::Stretch);
}

[[vui::compose]]
auto settings_title(SettingsPage page) -> String {
    switch (page) {
    case SettingsPage::Main:
        return tr::settings();
    case SettingsPage::Windows:
        return tr::pref_excluded_windows();
    case SettingsPage::Playback:
        return tr::pref_excluded_playback_streams();
    }
    return {};
}

[[vui::compose]]
auto settings_page(PageStackLayout layout, const SettingsOverlayInputs &inputs, SettingsPage page,
                   cx::State<SettingsPage> navigation, cx::State<bool> reset_open, mat::ClickAction back) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto scrolled = cx::state(false);
    const auto scroll_ref = cx::node();
    const auto scroll = cx::remember([] {
        return mat::TopAppBarScrollState {};
    });
    mat::TopAppBarArgs bar {
        .title = settings_title(page),
        .options = { .overlap_fraction = scrolled.get() ? Scalar(1) : Scalar(0),
                     .container_color = Some(Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [back](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = tr::back(),
                .on_click = back,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
    };
    cx::Element content;
    const bool narrow = layout.width() < 420;
    if (page == SettingsPage::Windows) {
        content = window_exclusions_content(inputs.global, inputs.exclusion_targets, inputs.edit, narrow);
    } else if (page == SettingsPage::Playback) {
        content = playback_exclusions_content(inputs.global, inputs.edit, inputs.refresh_playback_streams, narrow);
    } else {
        const auto settings = cx::read(inputs.global);
        const auto prefs = cx::read(inputs.preferences);
        auto error = cx::read(inputs.error);
        if (error.is_empty())
            error = settings->error.clone();
        auto items = cx::elements({ settings_body(inputs, prefs, settings.clone(), theme, min(Scalar(480), layout.width()), navigation) });
        if (!error.is_empty())
            items.push(wrapped_text(rstd::move(error), Role::BodyMedium, theme.colors.error));
        content = cx::column(rstd::move(items));
        bar.actions = Some(mat::ButtonSlot {
            [reset_open, enabled = settings->loaded](const mat::ButtonContentScope &) {
                return mat::icon_button({
                    .label = tr::pref_reset(),
                    .on_click = mat::ClickAction { [reset_open] {
                        (void)reset_open.set(true);
                    } },
                    .enabled = enabled,
                    .content = mat::ButtonSlot { [](const mat::ButtonContentScope &scope) {
                        return icons::render(
                            icons::settings_backup_restore(),
                            scope.icon_size,
                            scope.color);
                    } },
                });
            } });
    }
    auto panel = cx::column({ .modifier = cx::Modifier {}.padding(vui::Insets { 16, 0, 16, 0 }),
                              .horizontal = Some(Alignment::Stretch) },
                            { rstd::move(content) });
    auto view = cx::scroll_view(rstd::move(panel).align_x(Alignment::Stretch),
                                { .motion = { .enabled = true, .synchronous_drag = true },
                                  .viewport_layout = { .fit_width = true, .fit_height = !layout.compact() } })
                    .reference(scroll_ref);
    auto body = mat::with_top_app_bar_scroll({
        .scroll_view = scroll_ref,
        .state = scroll,
        .on_change = mat::ClickAction { [scrolled, scroll] {
            (void)scrolled.set(scroll.progress().overlap_fraction > 0);
        } },
        .options = { .overlap_distance = 0 },
        .content = mat::interactive_scrollbar({ .viewport = rstd::move(view), .scroll = scroll_ref }),
    });
    return mat::page_dialog_destination(mat::top_app_bar(rstd::move(bar)), rstd::move(body), layout.size_motion());
}

} // namespace

auto settings_overlay(Size viewport, const SettingsOverlayInputs &inputs,
                      cx::Action<void()> close, bool standalone_about,
                      ref<str> daemon_version) -> cx::Element {
    if (standalone_about)
        return about_overlay(viewport, daemon_version, inputs.updates, inputs.check_for_updates, close);
    const PageStackLayout layout { viewport };
    const auto reset_open = cx::state(false);
    const auto navigation = cx::state(SettingsPage::Main);
    const auto current = navigation.get();
    const auto close_settings = mat::ClickAction { [close, flush = inputs.flush] {
        flush();
        close();
    } };
    const auto back = mat::ClickAction { [navigation, flush = inputs.flush] {
        flush();
        (void)navigation.set(SettingsPage::Main);
    } };
    const auto main_id = cx::remember([] {
        return vui::new_page_id();
    });
    auto pages = make_rc<Vec<cx::PageEntry>>();
    pages.get()->push({ main_id, cx::Content { [layout, inputs, navigation, reset_open, close_settings] [[vui::compose]] {
                            return settings_page(layout, inputs, SettingsPage::Main, navigation, reset_open, close_settings);
                        } },
                        cx::PageRetention::KeepMounted });
    if (current != SettingsPage::Main) {
        const auto page_id = cx::remember({ current }, [] {
            return vui::new_page_id();
        });
        pages.get()->push({ page_id, cx::Content { [layout, inputs, current, navigation, reset_open, back] [[vui::compose]] {
                                return settings_page(layout, inputs, current, navigation, reset_open, back);
                            } } });
    }
    auto page = page_stack_dialog({
        .layout = layout,
        .title = settings_title(current),
        .content_insets = { 0, 0, 0, 12 },
        .stack = { pages.to_const(), {} },
        .on_back = back,
        .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [current, back, close_settings](vui::PopupCloseReason reason) {
            if (reason == vui::PopupCloseReason::Escape && current != SettingsPage::Main)
                back();
            else
                close_settings();
        } },
    });
    Vec<cx::Element> overlays;
    if (reset_open.get()) {
        const auto dismiss = mat::ClickAction { [reset_open] {
            (void)reset_open.set(false);
        } };
        overlays.push(mat::alert_dialog({
            .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [dismiss](vui::PopupCloseReason) {
                dismiss();
            } },
            .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
                return mat::text({ .value = tr::pref_reset_settings() });
            } }),
            .text = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
                return mat::text({ .value = tr::pref_reset_message() });
            } }),
            .dismiss_button =
                [dismiss] {
                    return mat::button({
                        .label = tr::pref_cancel(),
                        .on_click = dismiss,
                        .variant = mat::ButtonVariant::Text,
                    });
                },
            .confirm_button =
                [inputs, dismiss] {
                    return mat::button({
                        .label = tr::pref_reset(),
                        .on_click = mat::ClickAction { [inputs, dismiss] {
                            inputs.edit({ SettingField::Reset, {}, {} });
                            inputs.flush();
                            inputs.save(AppearancePreferences {});
                            inputs.set_image_cache(ImageCacheEdit::reset());
                            inputs.network_cache.set_maximum(network_cache_default_mib);
                            inputs.local_cache.set_maximum(local_cache_default_mib);
                            inputs.set_quit_with_daemon(default_quit_with_daemon);
#if LITO_FEAT_UPDATE_CHECK
                            inputs.set_update_check(default_update_check);
#endif
                            if (inputs.single_ui_supported)
                                inputs.set_single_ui_instance(default_single_ui_instance);
                            inputs.set_diagnostics_panel(default_diagnostics_panel);
                            dismiss();
                        } },
                        .variant = mat::ButtonVariant::Text,
                    });
                },
        }));
    }
    return cx::window_popup_host(rstd::move(page), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
