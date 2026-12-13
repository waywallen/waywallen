export module waywallen.vui_ui:settings.exclusions;
import :icons.slots;
import :l10n.settings_exclusions;
import :presentation.targets;
import :settings.exclusions_model;
import :settings.page_feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Color;
using vui::NodeStyleBuilder;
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

auto label(String text, Role role, const mat::Theme &theme, Color color) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(text.as_str()).format(format).color(color);
}

auto inset(Scalar width, Scalar height) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(width).height(height).hit_test_visible(false).build());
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
    return mat::list_item(rstd::move(args)).layout({ .horizontal = Alignment::Stretch });
}

auto value_slot() -> mat::ListItemSlot {
    return mat::ListItemSlot { [](const mat::ListItemScope &scope) {
        auto format = scope.text_style.view();
        format.wrap = vui::TextWrap::WordOrCharacter;
        format.max_lines = 3;
        format.overflow = vui::TextOverflow::Ellipsis;
        return cx::text(scope.headline()).format(format).color(scope.color);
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
    auto input =
        mat::text_field(
            {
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
                .trailing = Some(mat::TextFieldContent {
                    [enabled, add] [[vui::compose]] (const mat::TextFieldContentScope &) {
                        return mat::tooltip_box({
                            .anchor = mat::icon_button({
                                                           .label = words::add(),
                                                           .on_click = add,
                                                           .enabled = enabled,
                                                           .size = mat::ButtonSize::ExtraSmall,
                                                           .content = icons::slot(icons::check()),
                                                       })
                                          .height(40),
                            .content = mat::TooltipContent { [](const mat::TooltipScope &) {
                                return mat::plain_tooltip({ .label = words::add() });
                            } },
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
        return cx::Column {
            rstd::move(picker).layout({ .horizontal = Alignment::Stretch }),
            rstd::move(input).layout({ .horizontal = Alignment::Stretch }),
        }
            .layout({ .gap = 8, .horizontal = Alignment::Stretch });
    return cx::Row {
        rstd::move(input).weight(1),
        rstd::move(picker).layout({ .width = Some(Scalar(180)), .vertical = Alignment::Center }),
    }
        .layout({ .gap = 8, .horizontal = Alignment::Stretch });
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
        return label(words::no_properties(), Role::BodyMedium, theme, theme.colors.on_surface_variant);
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
    return cx::column(rstd::move(properties)).layout({ .gap = 2, .horizontal = Alignment::Stretch });
}
}

export [[vui::compose]]
auto exclusion_link(String title, bool enabled, mat::ClickAction open, const mat::Theme &theme) -> cx::Element {
    return exclusion_item({
                              .headline = rstd::move(title),
                              .on_click = open,
                              .enabled = enabled,
                              .trailing = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
                                  return icons::render(icons::chevron_right(), scope.icon_size, scope.color);
                              } }),
                              .content = Some(mat::ListItemSlot { [ink = theme.typography.get(Role::LabelLarge)](const mat::ListItemScope &scope) {
                                  auto format = ink.format();
                                  format.wrap = vui::TextWrap::WordOrCharacter;
                                  return cx::text(scope.headline()).format(format).color(scope.color);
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
        entries.push(label(words::empty(), Role::BodyMedium, theme, theme.colors.on_surface_variant));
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
    rows.push(label(words::help(), Role::BodySmall, theme, theme.colors.on_surface_variant).layout({ .horizontal = Alignment::Stretch }));
    rows.push(insert_exclusion(settings, edit, slice<WindowExclusionType>::from_array(window_fields), view->loaded, narrow));
    rows.push(cx::Column { inset(0, 8), label(words::exclusions(), Role::TitleSmall, theme, theme.colors.on_surface_variant) });
    rows.push(cx::column(rstd::move(entries)).layout({ .gap = 2, .horizontal = Alignment::Stretch }));
    for (const auto &display : topology->displays) {
        if (display->unsupported_window_exclusions == u32 {})
            continue;
        const auto name = display->display_label();
        rows.push(label(words::unsupported(name.as_str()), Role::BodySmall, theme, theme.colors.error)
                      .layout({ .horizontal = Alignment::Stretch }));
    }
    if (!view->error.is_empty())
        rows.push(label(view->error.clone(), Role::BodyMedium, theme, theme.colors.error));
    return cx::column(rstd::move(rows)).layout({ .gap = 16, .horizontal = Alignment::Stretch });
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
    rows.push(label(words::playback_help(), Role::BodyMedium, theme, theme.colors.on_surface));
    rows.push(label(words::help(), Role::BodySmall, theme, ink));
    rows.push(insert_exclusion(settings, edit, slice<PlaybackField>::from_array(playback_fields), ready, narrow));
    rows.push(label(words::exclusions(), Role::TitleSmall, theme, ink));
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
        rows.push(label(words::playback_empty(), Role::BodyMedium, theme, ink));
    else
        rows.push(cx::column(rstd::move(entries)).layout({ .gap = 2, .horizontal = Alignment::Stretch }));
    if (!view->error.is_empty())
        rows.push(label(view->error.clone(), Role::BodyMedium, theme, theme.colors.error));

    rows.push(cx::Row {
        label(words::current_streams(), Role::TitleSmall, theme, ink).weight(1).align_y(Alignment::Center),
        mat::icon_button({
            .label = words::refresh(),
            .on_click = refresh,
            .enabled = ready && !view->playback_streams_loading,
            .content = icons::slot(icons::refresh()),
        }),
    }
                  .layout({ .horizontal = Alignment::Stretch }));
    if (view->playback_streams_loading) {
        rows.push(label(words::loading(), Role::BodyMedium, theme, ink));
    } else if (!view->playback_streams_available) {
        rows.push(label(words::streams_unavailable(), Role::BodyMedium, theme, ink));
        if (!view->playback_streams_error.is_empty())
            rows.push(label(view->playback_streams_error.clone(), Role::BodySmall, theme, theme.colors.error));
    } else if (view->playback_streams->is_empty()) {
        rows.push(label(words::no_streams(), Role::BodyMedium, theme, ink));
    } else {
        rows.push(label(words::select_property(), Role::BodySmall, theme, ink));
        for (usize index {}; index < view->playback_streams->len(); ++index) {
            const auto stream = cx::group(cx::Key { index.to_primitive() });
            rows.push(stream_properties(view, index, edit, theme));
        }
    }
    return cx::column(rstd::move(rows)).layout({ .gap = 16, .horizontal = Alignment::Stretch });
}
}
