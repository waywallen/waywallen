module waywallen.vui_ui;
import :presentation.error_text;
import :status.page;
import :backend.connection;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :icons.slots;
import :l10n.status;
import :status.feed;
import rstd;
import vui;
import vui.material3;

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
namespace {
namespace tr = l10n::status;
using Role = mat::TypographyRole;

auto status_text(String label, Role role, Color color, bool wrap = true, cx::Modifier modifier = {}) -> cx::Element {
    mat::TextArgs args { .value = rstd::move(label),
                         .role = role,
                         .color = Some(color),
                         .modifier = rstd::move(modifier),
                         .wrap = Some(wrap ? vui::TextWrap::WordOrCharacter : vui::TextWrap::None) };
    if (!wrap) {
        args.overflow = Some(vui::TextOverflow::Ellipsis);
        args.max_lines = Some(vui::Index(1));
    }
    return mat::text(rstd::move(args));
}

auto hint_text(String text, const mat::Theme &theme, Role role = Role::BodyMedium) -> cx::Element {
    return status_text(rstd::move(text), role, theme.colors.on_surface_variant);
}

auto status_pane(String title, Vec<cx::Element> rows, const mat::Theme &theme,
                 Vec<cx::Element> actions = {}) -> cx::Element {
    const bool has_actions = !actions.is_empty();
    auto header = status_text(rstd::move(title), Role::TitleMedium, theme.colors.on_surface, false);
    if (has_actions) {
        header = cx::row({ .gap = 8, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
            row.add(rstd::move(header));
            row.add(cx::flow_row(rstd::move(actions), { .column_spacing = 8, .row_alignment = Alignment::End })
                        .modifier(row.weight(1)));
        });
    }
    const vui::Insets padding { 16, has_actions ? Scalar(8) : Scalar(16), 16, 16 };
    return cx::column({ .modifier = cx::Modifier {}.background(theme.colors.surface, 16).padding(padding),
                        .gap = has_actions ? Scalar(0) : Scalar(8) },
                      { rstd::move(header), cx::column({ .gap = 8 }, rstd::move(rows)) })
        .align_x(Alignment::Stretch);
}

auto status_item_name(const mat::Theme &theme, bool monospace = false) -> mat::ListItemSlot {
    return mat::ListItemSlot { [style = theme.typography.get(Role::BodyMedium), monospace](const mat::ListItemScope &scope) {
        auto format = style.format();
        if (monospace)
            format.family = "monospace"_str;
        format.max_lines = 1;
        format.overflow = vui::TextOverflow::Ellipsis;
        return scope.text(scope.headline()).format(format);
    } };
}

auto status_item(mat::ListItemArgs args, const mat::Theme &theme) -> cx::Element {
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shapes = mat::list_item_shapes(theme);
    shapes.normal.radii = { 12, 12, 12, 12 };
    args.colors = Some(rstd::move(colors));
    args.shapes = Some(rstd::move(shapes));
    return mat::list_item(rstd::move(args));
}

[[vui::compose]] auto status_icon(String label, mat::VectorIcon glyph, mat::ClickAction action, bool enabled = true) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(label),
        .on_click = rstd::move(action),
        .enabled = enabled,
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(glyph),
    });
}

[[vui::compose]] auto tag_tooltip(String detail) -> cx::Modifier {
    return mat::tooltip_trigger([detail = rstd::move(detail)] {
        return mat::plain_tooltip({ .label = detail.clone() });
    });
}

auto status_tag(String content, Color bg, Color fg, cx::Modifier modifier = {}) -> cx::Element {
    return cx::row({ .modifier = rstd::move(modifier).background(bg, 48).padding(vui::Insets { 11, 3, 11, 3 }) },
                   { status_text(rstd::move(content), Role::LabelSmall, fg, false) })
        .align_y(Alignment::Center);
}

auto status_tag(String content, const mat::Theme &theme) -> cx::Element {
    return status_tag(rstd::move(content), theme.colors.primary_container, theme.colors.on_primary_container);
}

auto workspace_label(ref<str> name) -> String {
    auto value = name->trim();
    if (value == "cosmic"_str)
        return "COSMIC"_Str;
    if (value == "gnome"_str)
        return "GNOME"_Str;
    if (value == "kde"_str)
        return "KDE"_Str;
    if (value == "hyprland"_str)
        return "Hyprland"_Str;
    if (value == "niri"_str)
        return "Niri"_Str;
    if (value == "river"_str)
        return "River"_Str;
    if (value == "sway"_str)
        return "Sway"_Str;
    return String::make(value);
}

[[vui::compose]] auto daemon_pane(StatusSnapshot::Ptr status, const mat::Theme &theme, bool ready,
                                  const StatusPageInputs &inputs) -> cx::Element {
    const bool healthy = status->health.as_str() == "healthy"_str;
    auto service = cx::elements({ hint_text(tr::service(), theme, Role::LabelMedium),
                                  status_text(status->service.is_empty() ? "—"_Str : status->service.clone(), Role::BodyMedium, theme.colors.on_surface) });
    if (!status->os.is_empty())
        service.push(status_tag(status->os.clone(), theme));
    auto desktop = workspace_label(status->desktop.as_str());
    if (!desktop.is_empty())
        service.push(status_tag(rstd::move(desktop), theme.colors.secondary_container, theme.colors.on_secondary_container));
    if (status->flatpak)
        service.push(status_tag("Flatpak"_Str, theme.colors.tertiary_container, theme.colors.on_tertiary_container));
    auto health = healthy ? tr::healthy() : status->health.is_empty() ? tr::unknown()
                                                                      : status->health.clone();
    auto state = cx::row({ .gap = 8, .vertical = Some(Alignment::Center) }, {
                                                                                hint_text(tr::state(), theme, Role::LabelMedium),
                                                                                cx::stack({ .modifier = cx::Modifier {}.size(8, 8).background(healthy ? theme.colors.primary : theme.colors.error, 4) }, {}),
                                                                                status_text(rstd::move(health), Role::BodyMedium, theme.colors.on_surface),
                                                                            });
    return status_pane(tr::daemon(),
                       cx::elements({
                           cx::flow_row(rstd::move(service), { .column_spacing = 8, .row_spacing = 4 }),
                           rstd::move(state),
                       }),
                       theme,
                       cx::elements({
                           status_icon(tr::logs(), icons::receipt_long(), inputs.open_logs, ready),
                           status_icon(tr::exit(), icons::exit_to_app(), inputs.quit_daemon, inputs.can_quit),
                       }));
}

[[vui::compose]] auto renderer_label(StatusRendererState value) -> String {
    switch (value) {
    case StatusRendererState::Starting:
        return tr::starting();
    case StatusRendererState::Playing:
        return tr::playing();
    case StatusRendererState::Paused:
        return tr::paused();
    case StatusRendererState::Muted:
        return tr::muted();
    case StatusRendererState::Stopping:
        return tr::stopping();
    case StatusRendererState::Stopped:
        return tr::stopped();
    case StatusRendererState::Killed:
        return tr::killed();
    case StatusRendererState::Failed:
        return tr::failed();
    default:
        return {};
    }
}

[[vui::compose]] auto condition_description(const StatusCondition &condition) -> String {
    const auto why = condition.reason.as_str();
    auto text = why == "first_frame"_str           ? tr::waiting_for_the_first_frame()
                : why == "consumer_release"_str    ? tr::waiting_for_a_display_to_release_a_frame()
                : why == "frame_progress"_str      ? tr::renderer_stopped_producing_frames()
                : why == "generation_poisoned"_str ? tr::display_release_state_could_not_be_recovered()
                : why.is_empty()                   ? tr::runtime_issue()
                                                   : tr::runtime_detail(why);
    if (condition.display_id != u64(0))
        text.push_str(tr::related_display(rstd::format("{}", condition.display_id).as_str()).as_str());
    return text;
}

[[vui::compose]] auto condition_tag(StatusRenderer::Ptr renderer, usize index, const mat::Theme &theme) -> cx::Element {
    const auto &condition = renderer->conditions[index];
    const auto kind = condition.kind;
    const auto &colors = theme.colors;
    const auto bg = kind == StatusConditionKind::Hang      ? colors.error_container
                    : kind == StatusConditionKind::Waiting ? colors.tertiary_container
                                                           : colors.secondary_container;
    const auto fg = kind == StatusConditionKind::Hang      ? colors.on_error_container
                    : kind == StatusConditionKind::Waiting ? colors.on_tertiary_container
                                                           : colors.on_secondary_container;
    auto glyph = kind == StatusConditionKind::Loading   ? icons::sync()
                 : kind == StatusConditionKind::Waiting ? icons::schedule()
                                                        : icons::warning();
    auto label = kind == StatusConditionKind::Loading   ? tr::loading()
                 : kind == StatusConditionKind::Waiting ? tr::waiting()
                 : kind == StatusConditionKind::Hang    ? tr::hang()
                                                        : tr::issue();
    return cx::row({ .modifier = tag_tooltip(condition_description(condition)).background(bg, 48).padding(5),
                     .gap = 4 },
                   { icons::render(glyph, 13, fg), status_text(rstd::move(label), Role::LabelSmall, fg, false) })
        .align_y(Alignment::Center);
}

[[vui::compose]] auto runtime_tag(String detail, const mat::Theme &theme) -> cx::Element {
    auto tooltip = tag_tooltip(detail.clone());
    return status_tag(rstd::move(detail), theme.colors.secondary_container, theme.colors.on_secondary_container, rstd::move(tooltip))
        .max_width(160);
}

[[vui::compose]] auto gpu_tag(StatusGpu::Ptr gpu, const mat::Theme &theme) -> cx::Element {
    auto label = gpu->driver.is_empty() ? rstd::format("drm:{}:{}", gpu->major, gpu->minor) : gpu->driver.clone();
    auto tooltip = gpu->description.clone();
    const auto append = [&tooltip](ref<str> line) {
        if (line.is_empty())
            return;
        if (!tooltip.is_empty())
            tooltip.push_str("\n"_str);
        tooltip.push_str(line);
    };
    if (!gpu->driver.is_empty())
        append(tr::gpu_driver(gpu->driver.as_str()).as_str());
    auto pci = gpu->pci.clone();
    if (gpu->vendor != u32(0) || gpu->device != u32(0)) {
        if (!pci.is_empty())
            pci.push_str(" · "_str);
        pci.push_str(rstd::format("{:04x}:{:04x}", gpu->vendor, gpu->device).as_str());
    }
    if (!pci.is_empty())
        append(tr::gpu_pci(pci.as_str()).as_str());
    if (!gpu->render_node.is_empty())
        append(tr::gpu_node(gpu->render_node.as_str()).as_str());
    const auto &surface = theme.colors.surface;
    const auto &on_surface = theme.colors.on_surface;
    const bool dark = surface.r + surface.g + surface.b < on_surface.r + on_surface.g + on_surface.b;
    const auto colors = cx::remember_ref<Option<mat::ColorScheme>>(
        { cx::Key { gpu->vendor.to_primitive() }, cx::Key { vui::Serial(dark) } },
        [vendor = gpu->vendor, dark] {
            auto seed = vendor == u32(0x1002)   ? Color::from_srgba8(219, 51, 51).ok()
                        : vendor == u32(0x10de) ? Color::from_srgba8(69, 168, 51).ok()
                        : vendor == u32(0x8086) ? Color::from_srgba8(51, 115, 217).ok()
                                                : None<Color>();
            return seed ? mat::color_scheme_from_seed(*seed, { .dark = dark }).ok() : None<mat::ColorScheme>();
        });
    const auto &palette = *cx::require(colors.get());
    return status_tag(rstd::move(label),
                      palette ? palette->primary_container : theme.colors.surface_container_high,
                      palette ? palette->on_primary_container : theme.colors.on_surface,
                      tag_tooltip(rstd::move(tooltip)));
}

[[vui::compose]] auto renderer_item(StatusRenderer::Ptr row, StatusSnapshot::Ptr status, const mat::Theme &theme,
                                    cx::Action<void(StatusKillTarget)> confirm_kill) -> cx::Element {
    const bool paused = row->state == StatusRendererState::Paused;
    const auto icon = !row->running() ? icons::stop() : paused ? icons::pause()
                                                               : icons::play_arrow();
    const auto color = row->running() && !paused ? theme.colors.primary : theme.colors.on_surface_variant;
    return status_item(
        { .headline = row->label.clone(),
          .leading = Some(mat::ListItemSlot { [icon, color](const mat::ListItemScope &) {
              return icons::render(icon, 24, color);
          } }),
          .trailing =
              Some(mat::ListItemSlot { [row = row.clone(), theme, confirm_kill] [[vui::compose]] (
                                           const mat::ListItemScope &) {
                  Vec<cx::Element> items;
                  for (usize i; i < row->conditions.len(); ++i)
                      items.push(condition_tag(row.clone(), i, theme));
                  items.push(status_icon(tr::kill_renderer(),
                                         icons::close(),
                                         mat::ClickAction { [row = row.clone(), confirm_kill] {
                                             confirm_kill({ row->id.clone(), row->label.clone() });
                                         } }));
                  return cx::row({ .gap = 6 }, rstd::move(items));
              } }),
          .supporting_content = Some(mat::ListItemSlot {
              [row = row.clone(), status = status.clone(), theme] [[vui::compose]] (
                  const mat::ListItemScope &) {
                  Vec<cx::Element> tags;
                  if (row->state != StatusRendererState::Unknown)
                      tags.push(status_tag(renderer_label(row->state), theme));
                  if (row->keep)
                      tags.push(status_tag(tr::keep(), theme));
                  if (row->running())
                      tags.push(status_tag(rstd::format("{} fps", row->fps), theme));
                  if (row->width != u32(0) && row->height != u32(0))
                      tags.push(status_tag(rstd::format("{}×{}", row->width, row->height), theme));
                  for (const auto &runtime : row->tags)
                      tags.push(
                          runtime_tag(rstd::format("{}: {}", runtime.key, runtime.value), theme));
                  if (auto gpu = status->gpu(row->drm_major, row->drm_minor))
                      tags.push(gpu_tag(gpu->clone(), theme));
                  if (tags.is_empty())
                      return cx::Element {};
                  return cx::flow_row(rstd::move(tags), { .column_spacing = 6, .row_spacing = 6 })
                      .modifier(cx::Modifier {}.padding(vui::Insets { 0, 4, 0, 0 }));
              } }),
          .content = status_item_name(theme, true) },
        theme);
}

[[vui::compose]] auto global_status_chip(String label, StatusGlobalAction action, bool checked, bool enabled,
                                         const StatusPageInputs &inputs) -> cx::Element {
    return mat::filter_chip({
        .label = rstd::move(label),
        .selected = checked,
        .on_click = mat::ClickAction { [toggle = inputs.toggle, action, checked] {
            toggle(action, !checked);
        } },
        .enabled = enabled,
        .show_selection_indicator = true,
    });
}

[[vui::compose]] auto renderer_pane(StatusSnapshot::Ptr status, bool ready, bool muted, bool paused, bool stopped,
                                    const mat::Theme &theme, const StatusPageInputs &inputs) -> cx::Element {
    auto controls = cx::elements({ global_status_chip(tr::mute_all(), StatusGlobalAction::Mute, muted, ready && !status->busy[0], inputs),
                                   global_status_chip(tr::pause_all(), StatusGlobalAction::Pause, paused, ready && !status->busy[1], inputs),
                                   global_status_chip(tr::stop_all(), StatusGlobalAction::Stop, stopped, ready && !status->busy[2], inputs) });
    Vec<cx::Element> rows;
    if (status->renderers.is_empty())
        rows.push(hint_text(tr::no_renderers(), theme));
    else {
        Vec<cx::Element> components;
        for (const auto &row : status->renderers) {
            const auto group = cx::group(cx::Key { row->id.as_str() });
            components.push(renderer_item(row.clone(), status.clone(), theme, inputs.confirm_kill).key(cx::Key { row->id.as_str() }));
        }
        rows.push(cx::column({ .gap = 4 }, rstd::move(components)));
    }
    return status_pane(tr::renderers(), rstd::move(rows), theme, rstd::move(controls));
}

auto translated_type_list(slice<String> types, const RendererPluginsSnapshot &registry,
                          const PluginTranslations &translations, ref<str> locale) -> String {
    String result;
    for (const auto &type : types) {
        if (!result.is_empty())
            result.push_str(", "_str);
        result.push_str(registry.type_label(type.as_str(), translations, locale).as_str());
    }
    return result;
}

[[vui::compose]] auto component_item(String name, String version, String types, bool has_settings,
                                     const mat::Theme &theme, const StatusPageInputs &inputs) -> cx::Element {
    return status_item(
        { .headline = name.clone(),
          .supporting = rstd::move(types),
          .leading = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
              return icons::render(icons::widgets(), 24, scope.color);
          } }),
          .trailing = Some(
              mat::ListItemSlot { [name = rstd::move(name),
                                   version = rstd::move(version),
                                   has_settings,
                                   theme,
                                   open = inputs.open_component_settings,
                                   can_open = inputs.can_open_component_settings] [[vui::compose]] (
                                      const mat::ListItemScope &) -> cx::Element {
                  auto tag = status_tag(
                      rstd::format("v{}", version.is_empty() ? "0.0.0"_str : version.as_str()),
                      theme);
                  if (!has_settings)
                      return tag;
                  return cx::row({ .gap = 4 }, {
                                                   rstd::move(tag),
                                                   status_icon(tr::settings(), icons::settings(), mat::ClickAction { [name = name.clone(), open] {
                                                                   open(name.as_str());
                                                               } },
                                                               can_open),
                                               });
              } }),
          .content = status_item_name(theme) },
        theme);
}

[[vui::compose]] auto components_pane(RendererPluginsSnapshot::Ptr registry, PluginTranslations::Ptr translations,
                                      ref<str> locale, const mat::Theme &theme, const StatusPageInputs &inputs) -> cx::Element {
    Vec<cx::Element> rows;
    if (!registry->supported_types.is_empty())
        rows.push(hint_text(tr::supported_types(translated_type_list(
                                                    registry->supported_types.as_slice(),
                                                    *registry,
                                                    *translations,
                                                    locale)
                                                    .as_str()),
                            theme,
                            Role::LabelMedium));
    if (registry->components.is_empty())
        rows.push(hint_text(tr::no_components(), theme));
    else {
        Vec<cx::Element> components;
        for (const auto &item : registry->components) {
            const auto group = cx::group(cx::Key { item.name.as_str() });
            components.push(component_item(item.name.clone(), item.version.clone(), translated_type_list(item.types.as_slice(), *registry, *translations, locale), item.settings.is_some(), theme, inputs)
                                .key(cx::Key { item.name.as_str() }));
        }
        rows.push(cx::column({ .gap = 4 }, rstd::move(components)));
    }
    return status_pane(tr::components(), rstd::move(rows), theme);
}

[[vui::compose]] auto log_text_view(StatusLog::Ptr log, const mat::Theme &theme) -> cx::Element {
    const auto viewport = cx::node();
    cx::effect({ cx::Key { log->revision.to_primitive() } }, [viewport](cx::CommittedContext &context) -> cx::ComposeResult<cx::EffectLease> {
        auto id = context.resolve(viewport);
        if (!id)
            return Err(rstd::move(id).unwrap_err());
        auto &doc = context.session().document();
        auto placed = rstd::rc::make_rc<bool>(false);
        auto binding = vui::ScrollView::on_metrics_changed(doc, *id, [placed, &doc, view = *id](vui::ViewportMetrics metrics) mutable {
            if (*placed.get() || metrics.maximum.y <= 0 || metrics.viewport.height <= 0)
                return;
            *placed.get() = true;
            (void)vui::ScrollView::set_offset(doc, view, { 0, metrics.maximum.y });
        });
        if (!binding)
            return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(binding.unwrap_err())));
        return Ok(cx::EffectLease { [binding = rstd::move(binding).unwrap()]() mutable {
            binding.disconnect();
        } });
    });
    const auto editor = cx::remember_ref<vui::TextEdit>(
        { cx::Key { log->revision.to_primitive() } },
        [log = log.clone()] {
            return vui::TextEdit::create(log->content.as_str(), { .single_line = false }).unwrap();
        });
    auto text = theme.typography.get(Role::BodySmall).format();
    text.family = "monospace"_str;
    text.wrap = vui::TextWrap::None;
    auto field = cx::basic_text_field(*cx::require(editor.get()),
                                      { .appearance = { .format = text, .text = theme.colors.on_surface, .selection = theme.colors.primary_container, .caret = theme.colors.on_surface },
                                        .semantic_label = tr::daemon_log(),
                                        .read_only = true,
                                        .min_lines = 1,
                                        .max_lines = 0,
                                        .propagate_escape = true })
                     .modifier(cx::Modifier {}.padding(12));
    auto scroll = cx::scroll_view(rstd::move(field), { .axes = { .horizontal = true, .vertical = true }, .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = false, .fit_height = false } })
                      .reference(viewport);
    auto vertical =
        mat::interactive_scrollbar({ .viewport = rstd::move(scroll), .scroll = viewport });
    return mat::interactive_scrollbar({
        .viewport = rstd::move(vertical),
        .scroll = viewport,
        .options = { .axis = vui::ScrollbarAxis::Horizontal },
    });
}
} // namespace

auto status_page(Size size, bool compact, const StatusPageInputs &inputs) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto snapshot = cx::read(inputs.state);
    auto registry = cx::read(inputs.registry);
    auto translations = cx::read(inputs.translations);
    const auto daemon = cx::snapshot(inputs.daemon);
    const auto locale = cx::current_locale().message_locale;
    const bool ready = daemon.value().phase == DaemonPhase::Ready;
    cx::effect({}, [refresh = inputs.refresh] {
        refresh();
        return cx::EffectLease {};
    });
    auto rows = cx::elements({ daemon_pane(snapshot.clone(), theme, ready, inputs),
                               renderer_pane(snapshot.clone(), ready, daemon.value().muted, daemon.value().paused, daemon.value().stopped, theme, inputs),
                               components_pane(rstd::move(registry), rstd::move(translations), locale.as_str(), theme, inputs) });
    if (!snapshot->error.is_empty())
        rows.push(status_text(error_text(snapshot->error.as_str()), Role::BodyMedium, theme.colors.error));
    const auto header = compact ? mat::top_app_bar_collapsed_height() : Scalar(0);
    const auto scroll_ref = cx::node();
    auto content = cx::column({ .modifier = cx::Modifier {}.padding(12), .gap = 12 }, rstd::move(rows))
                       .align_x(Alignment::Stretch);
    auto viewport = cx::scroll_view(rstd::move(content), { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } })
                        .reference(scroll_ref);
    auto scroll = mat::interactive_scrollbar({
                                                 .viewport = rstd::move(viewport),
                                                 .scroll = scroll_ref,
                                                 .modifier = cx::Modifier {}.size(size.width, max(Scalar(0), size.height - header)),
                                             })
                      .key(cx::Key { "status-scroll"_str });
    cx::Element bar;
    if (compact)
        bar = mat::top_app_bar({
            .title = tr::status(),
            .actions = Some(mat::ButtonSlot { [inputs] [[vui::compose]] (
                                                  const mat::ButtonContentScope &) {
                Vec<cx::Element> actions;
                if (inputs.show_window_actions) {
                    actions.push(status_icon(tr::plugins(), icons::extension(), inputs.open_plugins));
                    actions.push(status_icon(tr::settings(), icons::settings(), inputs.open_settings));
                }
                actions.push(status_icon(tr::about(), icons::info(), inputs.open_about));
                return cx::row(rstd::move(actions));
            } }),
        });
    return cx::column({ .modifier = cx::Modifier {}.size(size) }, { rstd::move(bar), rstd::move(scroll) });
}

auto status_log_dialog(Size viewport, const StatusPageInputs &inputs,
                       cx::Action<void()> close) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto log = cx::read(inputs.state)->log.clone();
    cx::effect({}, [refresh = inputs.log_refresh] {
        refresh();
        return cx::EffectLease {};
    });
    auto refresh = status_icon(tr::refresh(), icons::refresh(), inputs.log_refresh, !log->loading);
    auto copy = mat::icon_button({
        .label = tr::copy(),
        .on_click = mat::ClickAction { [] {
        } },
        .enabled = !log->content.is_empty(),
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(icons::content_copy()),
    });
    if (!log->content.is_empty())
        copy = cx::with_clipboard_write(rstd::move(copy), log->content.clone(), cx::ClipboardWriteCompletion { [copied = inputs.copied](Result<empty, vui::ClipboardError> result) {
                                            if (result.is_ok())
                                                copied();
                                        } });
    auto header = cx::row({ .gap = 8 }, [&](cx::RowScope &row) {
        row.add(status_text(log->path.clone(), Role::BodySmall, theme.colors.on_surface_variant, false, row.weight(1)));
        row.add(rstd::move(refresh));
        row.add(rstd::move(copy));
    });
    auto content = cx::column({ .gap = 8 }, [&](cx::ColumnScope &column) {
        column.add(rstd::move(header));
        column.add(cx::stack({ .modifier = column.weight(1).then(column.align(Alignment::Stretch)).background(theme.colors.surface_container_low, 12) },
                             [&](cx::StackScope &pane) {
                                 pane.add(log_text_view(log.clone(), theme)
                                              .modifier(pane.align(Alignment::Stretch, Alignment::Stretch)));
                                 if (!log->error.is_empty() || (!log->loading && log->content.is_empty())) {
                                     pane.add(status_text(log->error.is_empty() ? tr::the_log_is_empty() : log->error.clone(),
                                                          Role::BodyMedium,
                                                          log->error.is_empty() ? theme.colors.on_surface_variant : theme.colors.error,
                                                          true,
                                                          pane.align(Alignment::Center, Alignment::Center).padding(16)));
                                 }
                             }));
        column.add(mat::button({
            .label = tr::close(),
            .on_click = close,
            .variant = mat::ButtonVariant::Text,
            .modifier = column.align(Alignment::End),
        }));
    });
    auto title = status_text(tr::daemon_log(), Role::HeadlineSmall, theme.colors.on_surface, true, cx::Modifier {}.padding(16).then(cx::clear_and_set_semantics()))
                     .align_x(Alignment::Stretch);
    return mat::page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .content_insets = { 16, 0, 16, 8 },
                     .width = Some(min(Scalar(720), max(Scalar(0), viewport.width - 48))),
                     .height = Some(min(Scalar(520), max(Scalar(0), viewport.height - 48))),
                     .container_color = Some(Color(theme.colors.surface_container_high)),
                     .label = Some(tr::daemon_log()) },
        .app_bar = [title = rstd::move(title)] {
            return title;
        },
        .content = [content = rstd::move(content)] {
            return content;
        },
    });
}

auto status_kill_dialog(const StatusKillTarget &target, const StatusPageInputs &inputs,
                        cx::Action<void()> close) -> cx::Element {
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
            return mat::text({ .value = tr::kill_renderer() });
        } }),
        .text = Some(mat::DialogSlot { [label = target.label.clone()](const mat::DialogContentStyle &) {
            return mat::text({ .value = tr::kill_message(label.as_str()) });
        } }),
        .dismiss_button =
            [close] {
                return mat::button({
                    .label = tr::cancel(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [id = target.id.clone(), kill = inputs.kill, close] {
                return mat::button({
                    .label = tr::ok(),
                    .on_click = mat::ClickAction { [id = id.clone(), kill, close] {
                        kill(id.as_str());
                        close();
                    } },
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}
} // namespace waywallen::vui_ui
