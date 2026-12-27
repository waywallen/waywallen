export module waywallen.vui_ui:settings.exclusions;
import :presentation.error_text;
import :icons.slots;
import :l10n.settings_exclusions;
import :presentation.targets;
import :settings.exclusions_model;
import :settings.page_feed;
import :ui.text;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Color;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace words = l10n::settings_exclusions;
using Role = mat::TypographyRole;
using EditAction = cx::Action<void(SettingsEdit)>;
constexpr WindowExclusionType window_fields[] {
    WindowExclusionType::ApplicationId, WindowExclusionType::WindowTitle
};

auto inset(Scalar width, Scalar height) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf).modifier(cx::Modifier {}.size(width, height)).hit_test_visible(false);
}

[[vui::compose]] auto type_label(WindowExclusionType type) -> String {
    return type == WindowExclusionType::ApplicationId ? words::application_id() : words::window_title();
}

[[vui::compose]] auto type_label(PlaybackField field) -> String {
    switch (field) {
    case PlaybackField::ApplicationId:
        return words::application_id();
    case PlaybackField::ApplicationName:
        return words::application_name();
    case PlaybackField::ProcessBinary:
        return words::process_binary();
    case PlaybackField::NodeName:
        return words::node_name();
    case PlaybackField::MediaName:
        return words::media_name();
    }
    return {};
}

[[vui::compose]]
auto exclusion_item(mat::ListItemArgs args, bool first, bool last, const mat::Theme &theme) -> cx::Element {
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = colors.disabled.container = theme.colors.surface_container;
    auto shape = mat::ShapeSpec::rounded(0);
    const Scalar top = first ? 16 : 0;
    const Scalar bottom = last ? 16 : 0;
    shape.radii = { top, top, bottom, bottom };
    args.state_description = args.overline.clone();
    args.colors = Some(colors);
    args.shapes = Some(mat::ListItemShapes { shape, shape, shape, shape, Some(shape) });
    args.variant = mat::ListItemVariant::Baseline;
    return mat::list_item(rstd::move(args)).align_x(Alignment::Stretch);
}

auto value_slot() -> mat::ListItemSlot {
    return mat::ListItemSlot { [](const mat::ListItemScope &scope) {
        return mat::text({
            .value = String::make(scope.headline()),
            .color = Some(vui::Color(scope.color)),
            .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
            .max_lines = Some(vui::Index(3)),
            .overflow = Some(vui::TextOverflow::Ellipsis),
            .wrap = Some(vui::TextWrap::WordOrCharacter),
            .style = Some(vui::TextFormatValue(scope.text_style)),
        });
    } };
}

auto can_insert(const SettingsSnapshot &view, WindowExclusionBucket bucket, ref<str> text) -> bool {
    return view.loaded && view.exclusions.can_add(bucket, text);
}

auto can_insert(const SettingsSnapshot &view, PlaybackExclusionBucket bucket, ref<str> text) -> bool {
    return view.loaded && view.playback_exclusions_supported && view.playback_exclusions.can_add(bucket, text);
}

auto rule_edit(bool add, WindowExclusionBucket bucket, String text) -> SettingsEdit {
    return window_exclusion_edit(add, bucket, rstd::move(text));
}

auto rule_edit(bool add, PlaybackExclusionBucket bucket, String text) -> SettingsEdit {
    return playback_exclusion_edit(add, bucket, rstd::move(text));
}

template <class Bucket>
[[vui::compose]]
auto exclusion_row(const String &value, String description, Bucket bucket, bool enabled, bool first, bool last,
                   EditAction edit, const mat::Theme &theme) -> cx::Element {
    return exclusion_item({
                              .headline = value.clone(),
                              .overline = rstd::move(description),
                              .enabled = enabled,
                              .trailing = Some(mat::ListItemSlot {
                                  [pattern = make_rc<String>(value.clone()), bucket, edit, enabled] [[vui::compose]] (const mat::ListItemScope &) {
                                      return mat::icon_button({
                                          .label = words::remove(),
                                          .on_click = mat::ClickAction { [pattern, bucket, edit] {
                                              edit(rule_edit(false, bucket, pattern->clone()));
                                          } },
                                          .enabled = enabled,
                                          .content = icons::slot(icons::icon_delete()),
                                      });
                                  } }),
                              .content = Some(value_slot()),
                          },
                          first,
                          last,
                          theme);
}

template <class Field>
[[vui::compose]]
auto insert_exclusion(vui::state::Value<SettingsSnapshot::Ptr> settings, EditAction edit, slice<Field> fields,
                      bool ready, bool narrow) -> cx::Element {
    const auto selected = cx::state(fields[usize {}]);
    const auto current = selected.get();
    const auto remembered = cx::remember_ref<vui::TextEdit>([] {
        return vui::TextEdit::create(""_str).unwrap();
    });
    const auto model = cx::require(remembered.get());
    const auto model_value = model->value();
    const auto editor = cx::snapshot(model_value);
    const auto &state = editor.value();
    const auto current_settings = cx::snapshot(settings);
    const auto &snapshot = current_settings.value();
    const auto text = state.text.text();
    const auto bucket = exclusion_bucket(current, text);
    const bool enabled = !state.composing && can_insert(*snapshot, bucket, text);
    const auto add = mat::ClickAction { [settings, remembered, selected, edit] {
        const auto current_type = vui::state::read(selected.value());
        const auto model = remembered.get();
        if (!model || !current_type)
            return;
        const auto current_text = vui::state::read((*model)->value());
        const auto rules = vui::state::read(settings);
        if (!current_text || current_text->value().composing || !rules)
            return;
        const auto text = current_text->value().text.text();
        const auto bucket = exclusion_bucket(current_type->value(), text);
        if (!can_insert(*rules->value(), bucket, text))
            return;
        edit(rule_edit(true, bucket, String::make(text)));
        (void)(*model)->set_text(""_str);
    } };
    auto input = mat::text_field({
        .model = model->clone(),
        .placeholder = words::new_exclusion(),
        .semantic_label = words::new_exclusion(),
        .on_submit = Some(cx::TextFieldSubmitAction { [add](const vui::TextEditState &) {
            add();
        } }),
        .variant = mat::TextFieldVariant::Outlined,
        .enabled = ready,
        .input = { .propagate_escape = true },
        .size = mat::TextFieldSize::ExtraSmall,
        .trailing = Some(mat::TextFieldContent { [enabled, add] [[vui::compose]] (const mat::TextFieldContentScope &) {
            return mat::icon_button({
                .label = words::add(),
                .on_click = add,
                .enabled = enabled,
                .size = mat::ButtonSize::ExtraSmall,
                .modifier = cx::Modifier {}.height(40),
                .tooltip = mat::label_tooltip(),
                .content = icons::slot(icons::check()),
            });
        } }),
    });
    Vec<mat::ComboBoxItem> types;
    for (auto field : fields)
        types.push({ cx::Key { vui::Serial(field) }, type_label(field) });
    auto picker = mat::combo_box({
        .label = words::type(),
        .items = rstd::move(types),
        .selected = Some(cx::Key { vui::Serial(current) }),
        .on_selected = cx::Action<void(cx::Key)> { [selected, fields](cx::Key key) {
            for (auto field : fields)
                if (key == cx::Key { vui::Serial(field) }) {
                    (void)selected.set(field);
                    return;
                }
        } },
        .enabled = ready,
    });
    if (narrow)
        return cx::column({ .gap = 8 },
                          {
                              rstd::move(picker).align_x(Alignment::Stretch),
                              rstd::move(input).align_x(Alignment::Stretch),
                          })
            .align_x(Alignment::Stretch);
    return cx::row({ .gap = 8 }, [&](cx::RowScope &row) {
               row.add(rstd::move(input).modifier(row.weight(1)));
               row.add(rstd::move(picker).modifier(cx::Modifier {}.width(180)).align_y(Alignment::Center));
           })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto stream_properties(const SettingsSnapshot::Ptr &view, usize index,
                       EditAction edit, const mat::Theme &theme) -> cx::Element {
    const auto &stream = (*view->playback_streams)[index];
    usize count {};
    for (auto field : playback_fields)
        if (!stream.value(field).is_empty())
            ++count;
    if (count == usize {})
        return wrapped_text(words::no_properties(), Role::BodyMedium, theme.colors.on_surface_variant);
    Vec<cx::Element> properties;
    for (auto field : playback_fields) {
        const auto value = stream.value(field);
        if (value.is_empty())
            continue;
        const auto property = cx::group(cx::Key { vui::Serial(field) });
        const PlaybackExclusionBucket bucket { field, false };
        const bool added = view->playback_exclusions.contains(bucket, value);
        const auto at = properties.len();
        properties.push(exclusion_item({
                                           .headline = String::make(value),
                                           .overline = type_label(field),
                                           .on_click = mat::ClickAction { [edit, bucket, text = make_rc<String>(String::make(value))] {
                                               edit(playback_exclusion_edit(true, bucket, text->clone()));
                                           } },
                                           .enabled = can_insert(*view, bucket, value),
                                           .trailing = Some(mat::ListItemSlot { [added](const mat::ListItemScope &scope) {
                                               return icons::render(added ? icons::check() : icons::add(), scope.icon_size, scope.color);
                                           } }),
                                           .content = Some(value_slot()),
                                       },
                                       at == usize {},
                                       at + usize(1) == count,
                                       theme));
    }
    return cx::column({ .gap = 2 }, rstd::move(properties)).align_x(Alignment::Stretch);
}
}

export [[vui::compose]]
auto exclusion_link(String title, bool enabled, mat::ClickAction open, const mat::Theme &theme) -> cx::Element {
    return exclusion_item(
        {
            .headline = rstd::move(title),
            .on_click = open,
            .enabled = enabled,
            .trailing = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
                return icons::render(icons::chevron_right(), scope.icon_size, scope.color);
            } }),
            .content = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
                return mat::text({
                    .value = String::make(scope.headline()),
                    .role = Role::LabelLarge,
                    .color = Some(vui::Color(scope.color)),
                    .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
                    .wrap = Some(vui::TextWrap::WordOrCharacter),
                });
            } }),
        },
        false,
        true,
        theme);
}

export [[vui::compose]]
auto window_exclusions_content(vui::state::Value<SettingsSnapshot::Ptr> settings,
                               vui::state::Value<TargetSnapshot::Ptr> targets,
                               EditAction edit, bool narrow) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto current_settings = cx::snapshot(settings);
    const auto current_targets = cx::snapshot(targets);
    const auto &view = current_settings.value();
    const auto &topology = current_targets.value();
    Vec<cx::Element> entries;
    const auto count = view->exclusions.count();
    if (count == usize {}) {
        entries.push(wrapped_text(words::empty(), Role::BodyMedium, theme.colors.on_surface_variant));
    } else {
        for (unsigned index {}; index < 4; ++index) {
            const auto bucket = WindowExclusionBucket(index);
            for (const auto &value : view->exclusions.rules(bucket)) {
                const auto entry = cx::group(cx::Key { rstd::format("{}:{}", index, value).as_str() });
                const auto at = entries.len();
                entries.push(exclusion_row(value, type_label(exclusion_type(bucket)), bucket, view->loaded, at == usize {}, at + usize(1) == count, edit, theme));
            }
        }
    }
    Vec<cx::Element> rows;
    rows.push(
        wrapped_text(words::help(), Role::BodySmall, theme.colors.on_surface_variant).align_x(Alignment::Stretch));
    rows.push(insert_exclusion(settings, edit, slice<WindowExclusionType>::from_array(window_fields), view->loaded, narrow));
    rows.push(cx::column(
        { inset(0, 8), wrapped_text(words::exclusions(), Role::TitleSmall, theme.colors.on_surface_variant) }));
    rows.push(cx::column({ .gap = 2 }, rstd::move(entries)).align_x(Alignment::Stretch));
    for (const auto &display : topology->displays) {
        if (display->unsupported_window_exclusions == u32 {})
            continue;
        const auto name = display->display_label();
        rows.push(wrapped_text(words::unsupported(name.as_str()), Role::BodySmall, theme.colors.error)
                      .align_x(Alignment::Stretch));
    }
    if (!view->error.is_empty())
        rows.push(wrapped_text(error_text(view->error.as_str()), Role::BodyMedium, theme.colors.error));
    return cx::column({ .gap = 16 }, rstd::move(rows)).align_x(Alignment::Stretch);
}

export [[vui::compose]]
auto playback_exclusions_content(vui::state::Value<SettingsSnapshot::Ptr> settings, EditAction edit,
                                 mat::ClickAction refresh, bool narrow) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto current = cx::snapshot(settings);
    const auto &view = current.value();
    const bool ready = view->loaded && view->playback_exclusions_supported;
    const auto ink = theme.colors.on_surface_variant;
    Vec<cx::Element> rows;
    rows.push(wrapped_text(words::playback_help(), Role::BodyMedium, theme.colors.on_surface));
    rows.push(wrapped_text(words::help(), Role::BodySmall, ink));
    rows.push(insert_exclusion(settings, edit, slice<PlaybackField>::from_array(playback_fields), ready, narrow));
    rows.push(wrapped_text(words::exclusions(), Role::TitleSmall, ink));
    Vec<cx::Element> entries;
    const auto count = view->playback_exclusions.count();
    for (auto field : playback_fields) {
        for (bool pattern : { false, true }) {
            const PlaybackExclusionBucket bucket { field, pattern };
            for (const auto &value : view->playback_exclusions.rules(bucket)) {
                const auto key = rstd::format("{}:{}:{}", unsigned(field), unsigned(pattern), value);
                const auto entry = cx::group(cx::Key { key.as_str() });
                auto description = rstd::format("{} · {}", type_label(field), pattern ? words::wildcard() : words::exact());
                const auto at = entries.len();
                entries.push(exclusion_row(value, rstd::move(description), bucket, ready, at == usize {}, at + usize(1) == count, edit, theme));
            }
        }
    }
    if (entries.is_empty())
        rows.push(wrapped_text(words::playback_empty(), Role::BodyMedium, ink));
    else
        rows.push(cx::column({ .gap = 2 }, rstd::move(entries)).align_x(Alignment::Stretch));
    if (!view->error.is_empty())
        rows.push(wrapped_text(error_text(view->error.as_str()), Role::BodyMedium, theme.colors.error));

    rows.push(cx::row([&](cx::RowScope &row) {
                  row.add(wrapped_text(
                      words::current_streams(),
                      Role::TitleSmall,
                      ink,
                      row.weight(1).then(row.align(Alignment::Center))));
                  row.add(mat::icon_button({
                      .label = words::refresh(),
                      .on_click = refresh,
                      .enabled = ready && !view->playback_streams_loading,
                      .content = icons::slot(icons::refresh()),
                  }));
              }).align_x(Alignment::Stretch));
    if (view->playback_streams_loading) {
        rows.push(wrapped_text(words::loading(), Role::BodyMedium, ink));
    } else if (!view->playback_streams_available) {
        rows.push(wrapped_text(words::streams_unavailable(), Role::BodyMedium, ink));
        if (!view->playback_streams_error.is_empty())
            rows.push(wrapped_text(view->playback_streams_error.clone(), Role::BodySmall, theme.colors.error));
    } else if (view->playback_streams->is_empty()) {
        rows.push(wrapped_text(words::no_streams(), Role::BodyMedium, ink));
    } else {
        rows.push(wrapped_text(words::select_property(), Role::BodySmall, ink));
        for (usize index {}; index < view->playback_streams->len(); ++index) {
            const auto stream = cx::group(cx::Key { index.to_primitive() });
            rows.push(stream_properties(view, index, edit, theme));
        }
    }
    return cx::column({ .gap = 16 }, rstd::move(rows)).align_x(Alignment::Stretch);
}
}
