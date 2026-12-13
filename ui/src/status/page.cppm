export module waywallen.vui_ui:status.page;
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
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct StatusPageInputs {
    vui::state::Value<StatusSnapshot::Ptr> state;
    vui::state::Value<DaemonView> daemon;
    vui::state::Value<RendererPluginsSnapshot::Ptr> registry;
    vui::state::Value<PluginTranslations::Ptr> translations;
    mat::ClickAction refresh, log_refresh, open_logs, open_plugins, open_settings, open_about, quit_daemon;
    bool can_quit {};
    cx::Action<void(StatusGlobalAction, bool)> toggle;
    cx::Action<void(StatusKillTarget)> confirm_kill;
    cx::Action<void(ref<str>)> kill;
    mat::ClickAction copied;
    cx::Action<void(ref<str>)> open_component_settings;
    bool can_open_component_settings {}, show_window_actions {};
};

namespace {
namespace tr = l10n::status;
using Role = mat::TypographyRole;

auto status_text(String label, const mat::Theme &theme, Role role, Color color, bool wrap = true)
    -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = wrap ? vui::TextWrap::WordOrCharacter : vui::TextWrap::None;
    if (!wrap) {
        format.overflow = vui::TextOverflow::Ellipsis;
        format.max_lines = 1;
    }
    return cx::text(label.as_str()).format(format).color(color);
}

auto title_text(String text, const mat::Theme &theme) -> cx::Element {
    return status_text(rstd::move(text), theme, Role::TitleMedium, theme.colors.on_surface, false);
}

auto hint_text(String text, const mat::Theme &theme, Role role = Role::BodyMedium) -> cx::Element {
    return status_text(rstd::move(text), theme, role, theme.colors.on_surface_variant);
}

auto status_pane(String title, Vec<cx::Element> rows, const mat::Theme &theme,
                 Vec<cx::Element> actions = {}) -> cx::Element {
    const bool has_actions = !actions.is_empty();
    auto header = title_text(rstd::move(title), theme);
    if (has_actions) {
        auto controls = cx::flow_row(rstd::move(actions), { .column_spacing = 8, .row_alignment = Alignment::End });
        header = cx::Row { rstd::move(header), rstd::move(controls).weight(1) }
                     .gap(8)
                     .cross_axis_alignment(Alignment::Center);
    }
    return cx::Column { rstd::move(header), cx::column(rstd::move(rows)).gap(8) }
        .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).gap(has_actions ? 0 : 8).build())
        .modifier(cx::Modifier {}.background(theme.colors.surface, 16).padding(vui::Insets { 16, has_actions ? Scalar(8) : Scalar(16), 16, 16 }));
}

auto status_item_name(const mat::Theme &theme, bool monospace = false) -> mat::ListItemSlot {
    return mat::ListItemSlot { [style = theme.typography.get(Role::BodyMedium), monospace](const mat::ListItemScope &scope) {
        auto format = style.format();
        if (monospace)
            format.family = "monospace"_str;
        format.max_lines = 1;
        format.overflow = vui::TextOverflow::Ellipsis;
        return cx::text(scope.headline()).format(format).color(scope.color);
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

[[vui::compose]] auto status_tooltip(cx::Element button, String label) -> cx::Element {
    return mat::tooltip_box({
        .anchor = rstd::move(button),
        .content = mat::TooltipContent { [label = rstd::move(label)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = label.clone() });
        } },
    });
}

[[vui::compose]] auto status_icon(String label, mat::VectorIcon glyph, mat::ClickAction action, bool enabled = true) -> cx::Element {
    auto button = mat::icon_button({
        .label = label.clone(),
        .on_click = action,
        .enabled = enabled,
        .content = icons::slot(glyph),
    });
    return status_tooltip(rstd::move(button), rstd::move(label));
}

auto status_tag(String content, const mat::Theme &theme, Color bg, Color fg, Scalar max_width = 0) -> cx::Element {
    auto style = NodeStyleBuilder {}.radius(48).background(bg).vertical(Alignment::Center);
    if (max_width > 0)
        style.max_width(max_width);
    auto text = status_text(rstd::move(content), theme, Role::LabelSmall, fg, false);
    return cx::Row { cx::Stack {}.style(NodeStyleBuilder {}.width(8).build()),
                     rstd::move(text).style(NodeStyleBuilder {}.padding(3).vertical(Alignment::Center).build()),
                     cx::Stack {}.style(NodeStyleBuilder {}.width(8).build()) }
        .style(rstd::move(style).build());
}

auto status_tag(String content, const mat::Theme &theme) -> cx::Element {
    return status_tag(rstd::move(content), theme, theme.colors.primary_container, theme.colors.on_primary_container);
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
                                  status_text(status->service.is_empty() ? "—"_Str : status->service.clone(), theme, Role::BodyMedium, theme.colors.on_surface) });
    if (!status->os.is_empty())
        service.push(status_tag(status->os.clone(), theme));
    auto desktop = workspace_label(status->desktop.as_str());
    if (!desktop.is_empty())
        service.push(status_tag(rstd::move(desktop), theme, theme.colors.secondary_container, theme.colors.on_secondary_container));
    if (status->flatpak)
        service.push(status_tag("Flatpak"_Str, theme, theme.colors.tertiary_container, theme.colors.on_tertiary_container));
    return status_pane(tr::daemon(), cx::elements({
                                         cx::flow_row(rstd::move(service), { .column_spacing = 8, .row_spacing = 4 }),
                                         cx::Row { hint_text(tr::state(), theme, Role::LabelMedium), cx::Stack {}.style(NodeStyleBuilder {}.width(8).height(8).radius(4).background(healthy ? theme.colors.primary : theme.colors.error).vertical(Alignment::Center).build()), status_text(healthy ? tr::healthy() : status->health.is_empty() ? tr::unknown()
                                                                                                                                                                                                                                                                                                                                               : status->health.clone(),
                                                                                                                                                                                                                                                                                           theme,
                                                                                                                                                                                                                                                                                           Role::BodyMedium,
                                                                                                                                                                                                                                                                                           theme.colors.on_surface) }
                                             .gap(8)
                                             .cross_axis_alignment(Alignment::Center),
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
    auto chip = cx::Row { icons::render(glyph, 13, fg), status_text(rstd::move(label), theme, Role::LabelSmall, fg, false) }
                    .style(NodeStyleBuilder {}.gap(4).padding(5).vertical(Alignment::Center).radius(48).background(bg).build());
    return mat::tooltip_box({
        .anchor = rstd::move(chip),
        .content = mat::TooltipContent { [detail = condition_description(condition)](
                                             const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = detail.clone() });
        } },
    });
}

[[vui::compose]] auto runtime_tag(String detail, const mat::Theme &theme) -> cx::Element {
    auto badge = status_tag(detail.clone(), theme, theme.colors.secondary_container, theme.colors.on_secondary_container, 160);
    return mat::tooltip_box({
        .anchor = rstd::move(badge),
        .content = mat::TooltipContent { [detail = rstd::move(detail)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = detail.clone() });
        } },
    });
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
    auto chip = status_tag(rstd::move(label), theme, palette ? palette->primary_container : theme.colors.surface_container_high, palette ? palette->on_primary_container : theme.colors.on_surface);
    return mat::tooltip_box({
        .anchor = rstd::move(chip),
        .content = mat::TooltipContent { [tooltip = rstd::move(tooltip)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = tooltip.clone() });
        } },
    });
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
                  return cx::row(rstd::move(items)).gap(6);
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
        rows.push(cx::column(rstd::move(components)).gap(4));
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
                  return cx::Row { rstd::move(tag),
                                   status_icon(tr::settings(),
                                               icons::settings(),
                                               mat::ClickAction { [name = name.clone(), open] {
                                                   open(name.as_str());
                                               } },
                                               can_open) }
                      .gap(4);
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
        rows.push(cx::column(rstd::move(components)).gap(4));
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
                                        .read_only = true,
                                        .min_lines = 1,
                                        .max_lines = 0,
                                        .propagate_escape = true })
                     .style(NodeStyleBuilder {}.padding(12).build());
    auto scroll = cx::scroll_view(rstd::move(field), { .axes = { .horizontal = true, .vertical = true }, .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = false, .fit_height = false } })
                      .reference(viewport)
                      .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).vertical(Alignment::Stretch).build());
    auto vertical =
        mat::interactive_scrollbar({ .viewport = rstd::move(scroll), .scroll = viewport });
    return mat::interactive_scrollbar({
        .viewport = rstd::move(vertical),
        .scroll = viewport,
        .options = { .axis = vui::ScrollbarAxis::Horizontal },
    });
}
} // namespace

export [[vui::compose]] auto status_page(Size size, bool compact, const StatusPageInputs &inputs) -> cx::Element {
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
        rows.push(status_text(snapshot->error.clone(), theme, Role::BodyMedium, theme.colors.error));
    const auto header = compact ? mat::top_app_bar_collapsed_height() : Scalar(0);
    const auto scroll_ref = cx::node();
    auto viewport = cx::scroll_view(cx::column(rstd::move(rows)).style(NodeStyleBuilder {}.padding(12).gap(12).horizontal(Alignment::Stretch).build()), { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } }).reference(scroll_ref);
    auto scroll = mat::interactive_scrollbar({
                                                 .viewport = rstd::move(viewport),
                                                 .scroll = scroll_ref,
                                             })
                      .style(NodeStyleBuilder {}
                                 .width(size.width)
                                 .height(max(Scalar(0), size.height - header))
                                 .build())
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
    return cx::Column { rstd::move(bar), rstd::move(scroll) }.style(NodeStyleBuilder {}.width(size.width).height(size.height).build());
}

export [[vui::compose]] auto status_log_dialog(Size viewport, const StatusPageInputs &inputs,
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
        .content = icons::slot(icons::content_copy()),
    });
    if (!log->content.is_empty())
        copy = cx::with_clipboard_write(rstd::move(copy), log->content.clone(), cx::ClipboardWriteCompletion { [copied = inputs.copied](Result<empty, vui::ClipboardError> result) {
                                            if (result.is_ok())
                                                copied();
                                        } });
    auto header = cx::Row { status_text(log->path.clone(), theme, Role::BodySmall, theme.colors.on_surface_variant, false).weight(1),
                            rstd::move(refresh),
                            status_tooltip(rstd::move(copy), tr::copy()) }
                      .gap(8);
    auto fields = cx::elements({ log_text_view(log.clone(), theme).style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).vertical(Alignment::Stretch).build()) });
    if (!log->error.is_empty() || (!log->loading && log->content.is_empty())) {
        fields.push(status_text(log->error.is_empty() ? tr::the_log_is_empty() : log->error.clone(), theme, Role::BodyMedium, log->error.is_empty() ? theme.colors.on_surface_variant : theme.colors.error)
                        .style(NodeStyleBuilder {}.padding(16).horizontal(Alignment::Center).vertical(Alignment::Center).build()));
    }
    auto pane = cx::stack(rstd::move(fields)).style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).radius(12).background(theme.colors.surface_container_low).build()).weight(1);
    auto footer = cx::Row { cx::Stack {}.weight(1),
                            mat::button({
                                .label = tr::close(),
                                .on_click = close,
                                .variant = mat::ButtonVariant::Text,
                            }) };
    const auto title = status_text(tr::daemon_log(), theme, Role::HeadlineSmall, theme.colors.on_surface)
                           .style(NodeStyleBuilder {}.padding(16).horizontal(Alignment::Stretch).build());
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
        .app_bar =
            [item = cx::Element(title)] {
                return item;
            },
        .content =
            [item =
                 cx::Column { rstd::move(header), rstd::move(pane), rstd::move(footer) }.gap(8)] {
                return item;
            },
    });
}

export [[vui::compose]] auto status_kill_dialog(const StatusKillTarget &target, const StatusPageInputs &inputs,
                                                cx::Action<void()> close) -> cx::Element {
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &ink) {
            return cx::text(tr::kill_renderer().as_str()).format(ink.text.view()).color(ink.color);
        } }),
        .text = Some(mat::DialogSlot { [label = target.label.clone()](
                                           const mat::DialogContentStyle &ink) {
            return cx::text(tr::kill_message(label.as_str()).as_str()).format(ink.text.view()).color(ink.color);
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
