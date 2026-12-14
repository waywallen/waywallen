export module waywallen.vui_ui:settings.overlay;
import :images.thumbnails;
import :l10n.settings;
import :l10n.remote;
import :icons.slots;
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
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::min;
using vui::Alignment;
using vui::Color;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export template <class View>
struct DiskCacheInputs {
    vui::state::Value<View> view;
    cx::Action<void()> clear;
    cx::Action<void(u32)> set_maximum;
};

export struct SettingsOverlayInputs {
    vui::state::Value<AppearancePreferences> preferences;
    vui::state::Value<String> error;
    cx::Action<void(AppearancePreferences)> save;
    vui::state::Value<SettingsSnapshot::Ptr> global;
    cx::Action<void(SettingsEdit)> edit;
    cx::Action<void()> refresh, flush, refresh_playback_streams;
    cx::Action<void(bool)> set_autostart;
    cx::Action<void(ref<str>)> open_log;
    vui::state::Value<TargetSnapshot::Ptr> exclusion_targets;
    vui::state::Value<ImageCachePreferences> image_caches;
    cx::Action<void(ImageCacheBudget, u32)> set_image_cache;
    DiskCacheInputs<NetworkThumbnailCacheView> network_cache;
    DiskCacheInputs<LocalThumbnailCacheView> local_cache;
    vui::state::Value<bool> quit_with_daemon;
    cx::Action<void(bool)> set_quit_with_daemon;
    vui::state::Value<AppUpdateSnapshot::Ptr> updates;
    cx::Action<void()> check_for_updates;
    cx::Action<void(bool)> set_update_check;
    vui::state::Value<bool> single_ui_instance;
    bool single_ui_supported;
    cx::Action<void(bool)> set_single_ui_instance;
    vui::state::Value<bool> diagnostics_panel;
    cx::Action<void(bool)> set_diagnostics_panel;
};

namespace {
namespace tr = l10n::settings;
using Role = mat::TypographyRole;
using Label = String (tr::Messages::*)() const;
enum class SettingsPage { Main,
                          Windows,
                          Playback };

struct RowSurface {
    using Node = RowSurface;
    Color color;
    vui::CornerRadii radii;

    auto eq(const RowSurface &other) const noexcept -> bool { return color == other.color && radii == other.radii; }
    auto ne(const RowSurface &other) const noexcept -> bool { return !eq(other); }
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

auto label(String caption, Role role, const mat::Theme &theme, Color color) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(caption.as_str()).format(format).color(color);
}

auto caption(String title, const mat::Theme &theme, String hint = {}) -> cx::Element {
    auto main = label(rstd::move(title), Role::LabelLarge, theme, theme.colors.on_surface);
    if (hint.is_empty())
        return rstd::move(main).weight(1);
    return cx::Column { rstd::move(main), label(rstd::move(hint), Role::BodySmall, theme, theme.colors.on_surface_variant) }
        .gap(2)
        .weight(1);
}

auto horizontal(Vec<cx::Element> content) -> cx::Element {
    return cx::row(rstd::move(content)).style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).gap(8).build()).linear_layout({ .cross_axis_alignment = Some(Alignment::Center) });
}

auto gap(Scalar w, Scalar h) -> cx::Element {
    return cx::Stack {}.style(NodeStyleBuilder {}.width(w).height(h).hit_self(false).build());
}

void section(Vec<cx::Element> &target, String title, Vec<cx::Element> content, const mat::Theme &theme,
             Option<cx::Element> link = {}) {
    target.push(cx::Column { gap(0, 16), cx::Row { gap(4, 0), label(rstd::move(title), Role::TitleSmall, theme, theme.colors.on_surface_variant) }, gap(0, 6) }
                    .layout({ .horizontal = Alignment::Stretch }));
    for (usize index; index < content.len(); ++index) {
        const Scalar first = index == usize(0) ? 16 : 0;
        const Scalar last = !link && index + usize(1) == content.len() ? 16 : 0;
        auto child = rstd::move(content[index]);
        target.push(cx::Column { gap(0, 8), cx::Row { gap(16, 0), rstd::move(child).weight(1), gap(16, 0) }.layout({ .horizontal = Alignment::Stretch }), gap(0, 8) }.layout({ .horizontal = Alignment::Stretch }).behavior(RowSurface { theme.colors.surface_container, { first, first, last, last } }));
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
    return horizontal(cx::elements({ caption(rstd::move(title), theme, rstd::move(hint)), rstd::move(button) }));
}

auto toggle_edit(const SettingsOverlayInputs &inputs, SettingField field) -> cx::Action<void(bool)> {
    return cx::Action<void(bool)> { [edit = inputs.edit, field](bool checked) {
        edit({ field, u32(checked), {} });
    } };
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
    auto number = label(rstd::format("{}", value), Role::BodyMedium, theme, theme.colors.on_surface_variant);
    return horizontal(cx::elements({ caption(rstd::move(title), theme), rstd::move(control), rstd::move(number), label(rstd::move(units), Role::BodyMedium, theme, theme.colors.on_surface_variant) }));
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
    return horizontal(cx::elements({ caption(tr::pref_rotation_interval(), theme), rstd::move(field), label(tr::pref_s(), Role::BodyMedium, theme, theme.colors.on_surface_variant) }));
}

auto cache_slider_row(cx::Element slider, String value, String maximum, const mat::Theme &theme,
                      Scalar width) -> cx::Element {
    constexpr Scalar value_width = 64;
    const auto slider_width = rstd::cmp::max(Scalar(1), width - 2 * (16 + 16) - value_width - 8);
    auto format = theme.typography.get(Role::LabelMedium).format();
    format.alignment = vui::TextAlignment::End;
    auto value_label = cx::Stack {
        cx::text(maximum.as_str()).format(format).style(NodeStyleBuilder {}.opacity(0).hit_test_visible(false).build()),
        cx::text(value.as_str()).format(format).color(theme.colors.on_surface_variant),
    }
                           .width(value_width);
    return horizontal(cx::elements({ rstd::move(slider).width(slider_width), rstd::move(value_label) }));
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
            set(budget, normalize_image_cache_mib(f64(next), budget));
        } },
        .input = { .minimum = 0, .maximum = Scalar(maximum.to_primitive()), .step = step, .keyboard_step = step },
        .label_visibility = mat::SliderLabelVisibility::Never,
    });
    return cx::Column {
        caption(rstd::move(title), theme, rstd::move(hint)).weight(0),
        cache_slider_row(rstd::move(slider), tr::pref_mib(i64(value.to_primitive())),
                         tr::pref_mib(i64(maximum.to_primitive())), theme, width),
    }
        .layout({ .horizontal = Alignment::Stretch })
        .gap(4);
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
    return cx::Column {
        horizontal(cx::elements({
            caption(rstd::move(title), theme, rstd::move(usage)),
            mat::button({
                .label = tr::pref_clear(),
                .on_click = inputs.clear,
                .enabled = enabled && cache.bytes_used != u64 {},
                .variant = mat::ButtonVariant::Text,
            }),
        })),
        caption(tr::pref_maximum_cache_size(), theme).weight(0),
        cache_slider_row(rstd::move(slider), capacity_text(preview), capacity_text(disk_cache_maximum_mib), theme, width),
    }
        .layout({ .horizontal = Alignment::Stretch })
        .gap(4);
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
    auto accent_line = horizontal(cx::elements({ caption(tr::accent_color(), theme),
                                                 segments(slice<Choice<AccentPreference>>::from_array(accents), prefs.accent, inputs, &AppearancePreferences::accent) }));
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
        accent_line = cx::Column { rstd::move(accent_line), rstd::move(swatch) }.gap(4);
    }
    Vec<cx::Element> rows;
    section(rows, tr::appearance(), cx::elements({ horizontal(cx::elements({ caption(tr::theme(), theme), segments(slice<Choice<ThemePreference>>::from_array(themes), prefs.theme, inputs, &AppearancePreferences::theme) })), rstd::move(accent_line), horizontal(cx::elements({ caption(tr::language(), theme), languages(prefs, inputs) })) }), theme);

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
        auto row = cx::elements({ caption(title.clone(), theme) });
        const auto actions = i < 2 ? slice<Label>::from_array(non_stop_actions) : slice<Label>::from_array(replay_actions);
        if (i < 4 && (global.action[i] == u32(2) || (i == 3 && global.action[i] == u32(3))))
            row.push(combo(tr::pref_applies_to(), slice<Label>::from_array(replay_scopes), global.scope[i], 120, ready, SettingField(static_cast<unsigned>(SettingField::AnyWindowScope) + i), inputs, true));
        row.push(combo(rstd::move(title), actions, global.action[i], 120, ready, SettingField(static_cast<unsigned>(SettingField::AnyWindow) + i), inputs));
        replay_rows.push(horizontal(rstd::move(row)));
    }
    replay_rows.push(slider_row(tr::pref_resume_delay(), tr::pref_ms(), global.resume_delay, 0, 2000, 50, inputs, SettingField::ResumeDelay, ready, slider_width, theme));
    section(rows, tr::pref_auto_replay(), rstd::move(replay_rows), theme, Some(exclusion_link(tr::pref_excluded_windows(), ready, mat::ClickAction { [page] {
                                                                                                  (void)page.set(SettingsPage::Windows);
                                                                                              } },
                                                                                              theme)));

    auto login_label = caption(tr::pref_start_at_login(), theme);
    if (!settings->autostart_unavailable.is_empty()) {
        login_label =
            mat::tooltip_box({
                                 .anchor = rstd::move(login_label),
                                 .content = mat::TooltipContent { [settings = settings.clone()](
                                                                      const mat::TooltipScope &) {
                                     return mat::plain_tooltip(
                                         { .label = settings->autostart_unavailable.clone() });
                                 } },
                             })
                .weight(1);
    }
    section(rows,
            tr::pref_behavior(),
            cx::elements({
                toggle(tr::pref_auto_expand_sidebar(),
                       prefs.sidebar_auto_expand,
                       true,
                       cx::Action<void(bool)> { [inputs](bool checked) {
                           set_preference(
                               inputs,
                               &AppearancePreferences::sidebar_auto_expand,
                               checked);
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
                horizontal(cx::elements(
                    { rstd::move(login_label),
                      mat::switch_control({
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
            }),
            theme);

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
        slider_row(tr::pref_blur_radius(), tr::pref_px(), global.blur_radius, 1, 64, 1, inputs, SettingField::BlurRadius, ready && global.blur, slider_width, theme),
        horizontal(cx::elements({ caption(tr::pref_wallpaper_transition(), theme),
                                  combo(tr::pref_wallpaper_transition(), slice<Label>::from_array(transition_modes), global.transition_kind, 180, ready, SettingField::Transition, inputs) })),
        slider_row(tr::pref_transition_duration(), tr::pref_ms(), global.transition_duration, 100, 3000, 100, inputs, SettingField::TransitionDuration, ready && global.transition_kind != u32(0), slider_width, theme),
    });
    if (global.transition_kind == u32(2))
        effects.push(horizontal(cx::elements({ caption(tr::pref_wipe_direction(), theme), combo(tr::pref_wipe_direction(), slice<Label>::from_array(directions), u32(((global.wipe_direction.to_primitive() + 22) / 45) % 8), 220, ready, SettingField::WipeDirection, inputs) })));
    if (global.transition_kind == u32(3)) {
        effects.push(slider_row(tr::pref_grow_center_horizontal(), tr::pref_percent(), global.grow_x, 0, 100, 5, inputs, SettingField::GrowX, ready, slider_width, theme));
        effects.push(slider_row(tr::pref_grow_center_vertical(), tr::pref_percent(), global.grow_y, 0, 100, 5, inputs, SettingField::GrowY, ready, slider_width, theme));
    }
    section(rows, tr::pref_effect(), rstd::move(effects), theme);
    section(rows, tr::pref_audio(), cx::elements({
                                        toggle(tr::pref_enable_audio(), global.audio, ready, toggle_edit(inputs, SettingField::EnableAudio), theme),
                                        toggle(tr::pref_enable_audio_capture(), global.audio_capture, ready, toggle_edit(inputs, SettingField::AudioCapture), theme),
                                        horizontal(cx::elements({ caption(tr::pref_audio_output(), theme), output_menu(settings.clone(), inputs) })),
                                        slider_row(tr::pref_volume(), tr::pref_percent(), global.volume, 0, 100, 1, inputs, SettingField::Volume, ready, slider_width, theme),
                                        toggle(tr::pref_mute_for_other_active_playback_streams(), global.mute_other_audio, ready, toggle_edit(inputs, SettingField::MuteOtherAudio), theme),
                                        slider_row(tr::pref_mute_fade(), tr::pref_ms(), global.audio_fade, 0, 2000, 100, inputs, SettingField::AudioFade, ready, slider_width, theme),
                                    }),
            theme,
            Some(exclusion_link(tr::pref_excluded_playback_streams(), ready && settings->playback_exclusions_supported, mat::ClickAction { [page, refresh = inputs.refresh_playback_streams] {
                                    (void)page.set(SettingsPage::Playback);
                                    refresh();
                                } },
                                theme)));

    constexpr Label modes[] { &tr::Messages::pref_sequential,
                              &tr::Messages::pref_shuffle,
                              &tr::Messages::pref_random };
    section(rows, tr::pref_rotation(), cx::elements({
                                           horizontal(cx::elements({ caption(tr::pref_queue_mode(), theme), combo(tr::pref_queue_mode(), slice<Label>::from_array(modes), global.queue_mode, 180, ready, SettingField::QueueMode, inputs) })),
                                           rotation_interval(global.rotation_interval, ready, inputs, theme),
                                       }),
            theme);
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
                       settings->ww_log_active ? tr::pref_disabled_because_ww_log_is_set()
                                               : tr::pref_debug_logging_hint()),
                horizontal(
                    cx::elements({ caption(tr::pref_log_folder(), theme),
                                   mat::button({
                                       .label = tr::pref_open(),
                                       .on_click = mat::ClickAction { [settings = settings.clone(),
                                                                       open = inputs.open_log] {
                                           open(settings->log_directory.as_str());
                                       } },
                                       .enabled = !settings->log_directory.is_empty(),
                                       .variant = mat::ButtonVariant::Text,
                                   }) })),
            }),
            theme);
    return cx::column(rstd::move(rows)).gap(2).style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).gap(2).build());
}

} // namespace

export [[vui::compose]] auto settings_overlay(Size viewport, const SettingsOverlayInputs &inputs,
                                              cx::Action<void()> close, bool standalone_about = false,
                                              ref<str> daemon_version = {}) -> cx::Element {
    if (standalone_about)
        return about_overlay(viewport, daemon_version, inputs.updates, inputs.check_for_updates, close);
    const auto theme = mat::current_theme();
    const auto compact = viewport.width < mat::adaptive::MediumWidthLowerBound;
    const auto reset_open = cx::state(false);
    const auto navigation = cx::state(SettingsPage::Main);
    const auto current = navigation.get();
    const auto page_key = cx::Key { current == SettingsPage::Windows ? "excluded-windows-scroll"_str : current == SettingsPage::Playback ? "excluded-playback-streams-scroll"_str
                                                                                                                                         : "settings-scroll"_str };
    const auto scrolled = cx::state(page_key, false);
    const auto title = current == SettingsPage::Windows ? tr::pref_excluded_windows() : current == SettingsPage::Playback ? tr::pref_excluded_playback_streams()
                                                                                                                          : tr::settings();
    const auto request_back = mat::ClickAction { [close, inputs, current, navigation] {
        inputs.flush();
        if (current != SettingsPage::Main)
            (void)navigation.set(SettingsPage::Main);
        else
            close();
    } };
    mat::TopAppBarArgs bar { .title = title.clone(),
                             .navigation = Some(
                                 mat::ButtonSlot { [request_back](const mat::ButtonContentScope &) {
                                     return mat::icon_button({
                                         .label = tr::back(),
                                         .on_click = request_back,
                                         .content = icons::slot(icons::arrow_back()),
                                     });
                                 } }) };
    auto prefs = cx::read(inputs.preferences);
    const auto settings = cx::read(inputs.global);
    auto error = cx::read(inputs.error);
    if (error.is_empty())
        error = settings->error.clone();
    if (current == SettingsPage::Main)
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
    auto body = mat::combo_box_host({
        .content = cx::Content { [inputs,
                                  settings = settings.clone(),
                                  prefs = rstd::move(prefs),
                                  theme,
                                  compact,
                                  viewport,
                                  current,
                                  navigation,
                                  error = rstd::move(error),
                                  page_key,
                                  scrolled] [[vui::compose]] {
            const auto page = cx::group(page_key);
            const auto scroll_ref = cx::node();
            const auto scroll = *cx::require(cx::remember_ref<mat::TopAppBarScrollState>([] {
                                                 return mat::TopAppBarScrollState {};
                                             }).get());
            cx::Element content;
            const bool narrow = viewport.width < 420;
            if (current == SettingsPage::Windows) {
                content = window_exclusions_content(inputs.global, inputs.exclusion_targets, inputs.edit, narrow);
            } else if (current == SettingsPage::Playback) {
                content = playback_exclusions_content(inputs.global, inputs.edit, inputs.refresh_playback_streams, narrow);
            } else {
                auto items = cx::elements({ settings_body(inputs, prefs, settings.clone(), theme, min(Scalar(480), viewport.width), navigation) });
                if (!error.is_empty())
                    items.push(label(error.clone(), Role::BodyMedium, theme, theme.colors.error));
                content = cx::column(rstd::move(items));
            }
            auto view = cx::scroll_view(cx::Row { gap(16, 0), rstd::move(content).weight(1), gap(16, 0) }
                                            .layout({ .horizontal = Alignment::Stretch }),
                                        { .motion = { .enabled = true, .synchronous_drag = true },
                                          .viewport_layout = { .fit_width = true, .fit_height = !compact && current == SettingsPage::Main } })
                            .reference(scroll_ref);
            return mat::with_top_app_bar_scroll(
                       {
                           .scroll_view = scroll_ref,
                           .state = scroll,
                           .on_change = mat::ClickAction { [scrolled, scroll] {
                               (void)scrolled.set(scroll.progress().overlap_fraction > 0);
                           } },
                           .options = { .overlap_distance = 0 },
                           .content = mat::interactive_scrollbar(
                               { .viewport = rstd::move(view), .scroll = scroll_ref }),
                       })
                .key(page_key);
        } },
    });
    bar.options = { .overlap_fraction = scrolled.get() ? Scalar(1) : Scalar(0),
                    .container_color = Some(Color(theme.colors.surface)) };
    auto header = mat::top_app_bar(rstd::move(bar));
    auto page = window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> {
                [request_back, inputs, close](vui::PopupCloseReason reason) {
                    if (reason == vui::PopupCloseReason::Escape)
                        request_back();
                    else {
                        inputs.flush();
                        close();
                    }
                } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .content_insets = { 0, 0, 0, 12 },
                     .width = compact ? None<Scalar>() : Some(Scalar(480)),
                     .max_height = compact ? None<Scalar>() : Some(viewport.height * .8f),
                     .scrim = compact ? Some(Color { 0, 0, 0, 0 }) : None<Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(title.clone()) },
        .app_bar =
            [item = rstd::move(header)] {
                return item;
            },
        .content =
            [item = rstd::move(body)] {
                return item;
            },
    });
    Vec<cx::Element> overlays;
    if (reset_open.get()) {
        const auto dismiss = mat::ClickAction { [reset_open] {
            (void)reset_open.set(false);
        } };
        overlays.push(mat::alert_dialog({
            .on_dismiss_request =
                cx::Action<void(vui::PopupCloseReason)> { [dismiss](vui::PopupCloseReason) {
                    dismiss();
                } },
            .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &ink) {
                return cx::text(tr::pref_reset_settings().as_str()).format(ink.text.view()).color(ink.color);
            } }),
            .text = Some(mat::DialogSlot { [](const mat::DialogContentStyle &ink) {
                return cx::text(tr::pref_reset_message().as_str()).format(ink.text.view()).color(ink.color);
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
                            inputs.set_image_cache(ImageCacheBudget::Decode, image_cache_default_mib);
                            inputs.set_image_cache(ImageCacheBudget::Texture, image_cache_default_mib);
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
