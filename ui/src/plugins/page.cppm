export module waywallen.vui_ui:plugins.page;
import :backend.plugin_translation;
import :icons.slots;
import :l10n.plugins;
import :plugins.feed;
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
export struct PluginManageInputs {
    vui::state::Value<PluginManageSnapshot::Ptr> state;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<void()> check_updates, pick_zip, confirm_install, dismiss_inspect;
    cx::Action<void(ref<str>)> remove, install_update;
    cx::Action<void(ref<str>, bool)> set_enabled;
    bool can_pick_zip {};
};

namespace {
namespace tr = l10n::plugins;
using Role = mat::TypographyRole;

auto version_label(ref<str> value) -> String {
    return rstd::format("v{}", value->is_empty() ? "0.0.0"_str : value);
}

[[vui::compose]] auto toolbar_icon(String label, mat::VectorIcon glyph, mat::ClickAction click, bool enabled = true,
                                   mat::ButtonSize size = mat::ButtonSize::Small, Option<cx::NodeRef> reference = {}) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(label),
        .on_click = click,
        .enabled = enabled,
        .size = size,
        .reference = rstd::move(reference),
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(glyph),
    });
}

auto badge(String label, Color background, Color foreground) -> cx::Element {
    return cx::stack({ .modifier = cx::Modifier {}.background(background, 48).padding(vui::Insets { 8, 3, 8, 3 }) },
                     { wrapped_text(rstd::move(label), Role::LabelSmall, foreground) });
}

auto primary_badge(String label, const mat::Theme &theme) -> cx::Element {
    return badge(rstd::move(label), theme.colors.primary_container, theme.colors.on_primary_container);
}

auto badge_list(slice<String> values, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> chips;
    for (const auto &value : values)
        chips.push(primary_badge(value.clone(), theme));
    return cx::flow_row(rstd::move(chips), { .column_spacing = 6, .row_spacing = 6 });
}

[[vui::compose]] auto reason_badge(String label, ref<str> reason, const mat::Theme &theme) -> cx::Element {
    auto tag = badge(rstd::move(label), theme.colors.error_container, theme.colors.on_error_container);
    if (reason->is_empty())
        return tag;
    return rstd::move(tag).modifier(
        mat::tooltip_trigger(mat::TooltipContent { [reason = String::make(reason), theme](const mat::TooltipScope &) {
                                 auto content = wrapped_text(reason.clone(), Role::BodySmall, theme.colors.inverse_on_surface);
                                 return cx::stack({ .modifier = cx::Modifier {}.background(theme.colors.inverse_surface, 4).padding(8) },
                                                  { rstd::move(content) })
                                     .max_width(360);
                             } },
                             { .passive_hover = true }));
}

[[vui::compose]] auto update_badge(PluginPackage::Ptr row, const mat::Theme &theme) -> cx::Element {
    switch (row->update) {
    case PluginUpdateStatus::Checking:
        return badge(tr::checking(), theme.colors.secondary_container, theme.colors.on_secondary_container);
    case PluginUpdateStatus::Current:
        return badge(tr::current(), theme.colors.secondary_container, theme.colors.on_secondary_container);
    case PluginUpdateStatus::Available: {
        auto v = row->latest_version.as_str();
        auto caption = v->is_empty() ? tr::update_available() : (v->starts_with("v"_str) || v->starts_with("V"_str) ? tr::new_version(v) : tr::new_version_prefixed(v));
        return primary_badge(rstd::move(caption), theme);
    }
    case PluginUpdateStatus::Failed:
        return reason_badge(tr::check_failed(), row->update_error.as_str(), theme);
    case PluginUpdateStatus::Unsupported:
        return reason_badge(tr::unsupported(), row->update_error.as_str(), theme);
    default:
        return {};
    }
}

[[vui::compose]] auto package_actions(PluginPackage::Ptr row, PluginManageSnapshot::Ptr state,
                                      const PluginManageInputs &inputs) -> cx::Element {
    const auto xs = mat::ButtonSize::ExtraSmall;
    const bool enabled = state->connected && state->updating.is_empty() && state->deleting.is_empty();
    const bool updating = state->updating.as_str() == row->id.as_str();
    const auto update = mat::ClickAction { [action = inputs.install_update, row = row.clone()] {
        action(row->id.as_str());
    } };
    const auto remove = mat::ClickAction { [action = inputs.remove, row = row.clone()] {
        action(row->id.as_str());
    } };
    if (!row->can_update && !updating) {
        if (row->system)
            return {};
        return toolbar_icon(tr::remove(), icons::icon_delete(), remove, enabled, xs);
    }
    auto button = updating ? mat::icon_button({
                                 .label = tr::updating(),
                                 .on_click = update,
                                 .enabled = false,
                                 .size = xs,
                                 .tooltip = mat::label_tooltip(),
                                 .content = mat::ButtonSlot { [progress = state->update_progress] [[vui::compose]] (
                                                                  const mat::ButtonContentScope &scope) {
                                     return mat::circular_progress_indicator({ .progress = progress,
                                                                               .extent = Some(Scalar(scope.icon_size)),
                                                                               .thickness = Some(Scalar(2)),
                                                                               .color = Some(Color(scope.color)),
                                                                               .label = tr::updating() });
                                 } },
                             })
                           : toolbar_icon(tr::update(), icons::download(), update, enabled, xs);
    if (row->system)
        return button;
    const auto open = cx::state(false);
    const bool shown = open.get();
    const auto anchor = cx::node();
    auto more = toolbar_icon(tr::more(),
                             icons::more_vert(),
                             mat::ClickAction { [open, shown] {
                                 (void)open.set(!shown);
                             } },
                             true,
                             xs,
                             Some(cx::NodeRef(anchor)));
    auto menu =
        mat::dropdown_menu(
            {
                .expanded = shown,
                .anchor = anchor,
                .on_dismiss_request =
                    cx::Action<void(vui::PopupCloseReason)> { [open](vui::PopupCloseReason) {
                        (void)open.set(false);
                    } },
                .options = { .outside_press_anchor_inside = true },
                .content =
                    [items = cx::column(cx::elements({ mat::dropdown_menu_item({
                         .label = tr::remove(),
                         .on_click = mat::ClickAction { [remove, open] {
                             (void)open.set(false);
                             remove();
                         } },
                         .enabled = enabled,
                         .leading = Some(icons::slot(icons::icon_delete())),
                     }) }))] {
                        return items;
                    },
            });
    return cx::window_popup_host(cx::row({ rstd::move(button), rstd::move(more) }), cx::elements({ rstd::move(menu) }));
}

[[vui::compose]] auto enabled_switch(PluginPackage::Ptr row, PluginManageSnapshot::Ptr state,
                                     const PluginManageInputs &inputs) -> cx::Element {
    const bool idle = state->connected && state->toggling.is_empty() && state->updating.as_str() != row->id.as_str() && state->deleting.as_str() != row->id.as_str();
    return mat::switch_control({
        .label = tr::enabled(),
        .checked = !row->disabled,
        .on_change = cx::Action<void(bool)> { [action = inputs.set_enabled, row = row.clone()](bool enabled) {
            action(row->id.as_str(), enabled);
        } },
        .enabled = idle,
    });
}

[[vui::compose]] auto package_row(PluginPackage::Ptr row, PluginManageSnapshot::Ptr state, String label,
                                  Scalar tag_width, const PluginManageInputs &inputs, const mat::Theme &theme) -> cx::Element {
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shape = mat::list_item_shapes(theme);
    shape.normal.radii = { 12, 12, 12, 12 };
    return mat::list_item({
        .headline = rstd::move(label),
        .supporting = row->id.clone(),
        .vertical_alignment = mat::ListItemAlignment::Center,
        .padding = Some(vui::Insets { 16, 8, 16, 8 }),
        .colors = Some(rstd::move(colors)),
        .shapes = Some(rstd::move(shape)),
        .variant = mat::ListItemVariant::Baseline,
        .leading = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
            return icons::render(icons::extension(), 24, scope.color);
        } }),
        .trailing = Some(mat::ListItemSlot {
            [row = row.clone(), state = state.clone(), tag_width, theme, inputs] [[vui::compose]] (
                const mat::ListItemScope &) {
                Vec<cx::Element> tags;
                if (row->disabled)
                    tags.push(badge(tr::disabled(), theme.colors.surface_container_highest, theme.colors.on_surface_variant));
                if (row->incompatible)
                    tags.push(
                        reason_badge(tr::incompatible(), row->incompatibility.as_str(), theme));
                if (row->update != PluginUpdateStatus::Unknown && row->update != PluginUpdateStatus::NoUrl)
                    tags.push(update_badge(row.clone(), theme));
                tags.push(primary_badge(version_label(row->version.as_str()), theme));
                auto info = cx::flow_row(
                                rstd::move(tags),
                                { .column_spacing = 6, .row_spacing = 6, .row_alignment = Alignment::End })
                                .max_width(tag_width)
                                .align_x(Alignment::End);
                const bool no_actions = row->system && !row->can_update && state->updating.as_str() != row->id.as_str();
                auto controls = cx::row({ .gap = 4, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &line) {
                    line.add(enabled_switch(row.clone(), state.clone(), inputs));
                    if (!no_actions)
                        line.add(package_actions(row.clone(), state.clone(), inputs));
                });
                return cx::column({ .gap = 4 }, { rstd::move(info), rstd::move(controls).align_x(Alignment::End) })
                    .align_x(Alignment::End)
                    .align_y(Alignment::Start);
            } }),
        .footer =
            row->renderers.is_empty()
                ? None<mat::ListItemSlot>()
                : Some(mat::ListItemSlot { [row = row.clone(), theme](const mat::ListItemScope &) {
                      return badge_list(row->renderers.as_slice(), theme);
                  } }),
    });
}

[[vui::compose]] auto section_header(bool system, const mat::Theme &theme) -> cx::Element {
    return cx::stack({ .modifier = cx::Modifier {}.padding(4) },
                     { wrapped_text(system ? tr::system() : tr::user(), Role::TitleSmall, theme.colors.on_surface_variant) });
}

[[vui::compose]] auto packages(PluginManageSnapshot::Ptr current, PluginTranslations::Ptr translations,
                               ref<str> locale, Scalar width, const PluginManageInputs &inputs, const mat::Theme &theme)
    -> cx::Element {
    Vec<cx::Element> rows;
    if (current->packages.is_empty()) {
        rows.push(wrapped_text(tr::empty(), Role::BodyMedium, theme.colors.on_surface_variant));
    } else {
        Option<bool> previous;
        for (const auto &row : current->packages) {
            const bool system = row->system;
            if (!previous || *previous != system)
                rows.push(section_header(system, theme));
            previous = Some<bool>(system);
            const auto identity = cx::group(cx::Key { row->id.as_str() });
            auto name = translations->translate(row->name, locale);
            rows.push(package_row(row.clone(), current.clone(), name.is_empty() ? row->id.clone() : rstd::move(name), min(Scalar(220), width * .52f), inputs, theme).key(cx::Key { row->id.as_str() }));
        }
    }
    return cx::column({ .modifier = cx::Modifier {}.padding(vui::Insets { 12, 0, 12, 0 }), .gap = 4 }, rstd::move(rows))
        .align_x(Alignment::Stretch);
}

auto dialog_title(String value) -> mat::DialogSlot {
    return mat::DialogSlot { [value = rstd::move(value)](const mat::DialogContentStyle &) {
        return mat::text({ .value = value.clone() });
    } };
}

auto popup_options(Size viewport) -> mat::DialogOptions {
    return { .width = Some(min(Scalar(440), max(Scalar(1), viewport.width - 48))),
             .layout = { .padding = { 16, 24, 16, 24 }, .body_spacing = 12, .center_title = true } };
}

[[vui::compose]] auto inactive_dialog(Size viewport, PluginManageSnapshot::Ptr snapshot,
                                      mat::ClickAction close, const mat::Theme &theme) -> cx::Element {
    return mat::alert_dialog({
        .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
            close();
        } },
        .options = popup_options(viewport),
        .title = Some(dialog_title(tr::inactive())),
        .content = Some(mat::DialogSlot { [snapshot = rstd::move(snapshot), theme](const mat::DialogContentStyle &) {
            auto contents = cx::elements(
                { wrapped_text(tr::inactive_explanation(), Role::BodyMedium, theme.colors.on_surface_variant) });
            if (!snapshot->inactive_user.is_empty())
                contents.push(cx::column({ .gap = 6 },
                                         { wrapped_text(tr::user(), Role::TitleSmall, theme.colors.on_surface),
                                           badge_list(snapshot->inactive_user.as_slice(), theme) }));
            if (!snapshot->inactive_system.is_empty())
                contents.push(cx::column({ .gap = 6 },
                                         { wrapped_text(tr::system(), Role::TitleSmall, theme.colors.on_surface),
                                           badge_list(snapshot->inactive_system.as_slice(), theme) }));
            return cx::column({ .gap = 12 }, rstd::move(contents));
        } }),
        .confirm_button =
            [close] {
                return mat::button({
                    .label = tr::close(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}

auto field(String name, String value, const mat::Theme &theme, Color ink, bool anywhere = false) -> cx::Element {
    return cx::row([&](cx::RowScope &row) {
               row.add(wrapped_text(rstd::move(name), Role::BodyMedium, theme.colors.on_surface_variant)
                           .modifier(cx::Modifier {}.width(56)));
               row.add(mat::text({
                   .value = rstd::move(value),
                   .role = Role::BodyMedium,
                   .color = Some(vui::Color(ink)),
                   .modifier = row.weight(1),
                   .wrap = Some(anywhere ? vui::TextWrap::WordOrCharacter : vui::TextWrap::Word),
               }));
           })
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto install_dialog(Size viewport, PluginPackagePreview::Ptr preview, const PluginManageInputs &inputs,
                                     const mat::Theme &theme) -> cx::Element {
    const bool overwrite = preview->overwrite;
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> {
                [dismiss = inputs.dismiss_inspect](vui::PopupCloseReason) {
                    dismiss();
                } },
        .options = popup_options(viewport),
        .title = Some(dialog_title(overwrite ? tr::update_plugin() : tr::install_plugin())),
        .content = Some(mat::DialogSlot { [preview = rstd::move(preview), theme, overwrite](
                                              const mat::DialogContentStyle &) {
            const auto normal = theme.colors.on_surface;
            auto version = preview->version.is_empty() ? tr::unknown() : preview->version.clone();
            auto previous = preview->existing_version.is_empty() ? tr::unknown() : preview->existing_version.clone();
            auto fields = cx::column({ .gap = 8 },
                                     { field(tr::name(), preview->name.clone(), theme, normal),
                                       field(tr::id(), preview->id.clone(), theme, normal, true),
                                       field(tr::version(),
                                             overwrite ? tr::version_change(previous.as_str(), version.as_str())
                                                       : version_label(preview->version.as_str()),
                                             theme,
                                             overwrite ? theme.colors.primary : normal),
                                       field(tr::source(), preview->source ? tr::yes() : tr::no(), theme, normal) });
            auto body = cx::elements({ rstd::move(fields) });
            if (!preview->renderers.is_empty())
                body.push(badge_list(preview->renderers.as_slice(), theme));
            if (!overwrite && preview->existing_system && !preview->existing_version.is_empty())
                body.push(wrapped_text(
                    tr::system_replacement(version.as_str()),
                    Role::BodyMedium,
                    theme.colors.on_surface_variant));
            return cx::column({ .gap = 12 }, rstd::move(body));
        } }),
        .dismiss_button =
            [click = inputs.dismiss_inspect] {
                return mat::button({
                    .label = tr::cancel(),
                    .on_click = click,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [click = inputs.confirm_install] {
                return mat::button({
                    .label = tr::ok(),
                    .on_click = click,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}
} // namespace

export auto plugin_manage_notice_text(const PluginManageNotice &notice, ref<str> locale) -> String {
    const auto messages = tr::messages(locale);
    using Op = PluginManageOperation;
    if (!notice.succeeded) {
        if (!notice.error.is_empty())
            return notice.error.clone();
        switch (notice.operation) {
        case Op::Inspect:
            return messages.inspect_failed();
        case Op::Install:
            return messages.install_failed();
        case Op::InstallUpdate:
            return messages.update_failed();
        case Op::SetEnabled:
            return messages.toggle_failed();
        default:
            return {};
        }
    }
    auto id = notice.plugin_id.as_str();
    switch (notice.operation) {
    case Op::Install:
        return notice.needs_restart ? messages.installed_restart(id) : messages.installed(id);
    case Op::Delete:
        return notice.needs_restart ? messages.deleted_restart(id) : messages.deleted(id);
    case Op::InstallUpdate:
        return messages.updated(id);
    default:
        return {};
    }
}

export [[vui::compose]] auto plugin_manage_overlay(Size viewport, const PluginManageInputs &inputs, mat::ClickAction close) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto locale = cx::current_locale().message_locale;
    auto current = cx::read(inputs.state);
    auto translations = cx::read(inputs.translations);
    const auto inactive_open = cx::state(false);
    const auto open_inactive = mat::ClickAction { [inactive_open] {
        (void)inactive_open.set(true);
    } };
    const auto close_inactive = mat::ClickAction { [inactive_open] {
        (void)inactive_open.set(false);
    } };
    const auto back = mat::ClickAction { [dismiss = inputs.dismiss_inspect, close] {
        dismiss();
        close();
    } };
    const auto scroll_ref = cx::node();
    const auto overlap = cx::state(false);
    auto scroll_state = *cx::require(cx::remember_ref<mat::TopAppBarScrollState>([] {
                                         return mat::TopAppBarScrollState {};
                                     }).get());
    const bool compact = viewport.width < mat::adaptive::MediumWidthLowerBound;
    const auto width = compact ? viewport.width : min(Scalar(400), viewport.width);
    auto page_title = tr::title();
    auto bar = mat::top_app_bar({
        .title = page_title.clone(),
        .options = mat::TopAppBarOptions { .overlap_fraction =
                                               overlap.get() ? Scalar(1) : Scalar(0),
                                           .container_color = Some(Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [back](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = tr::back(),
                .on_click = back,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
        .actions = Some(
            mat::ButtonSlot { [inputs, open_inactive, current = current.clone()] [[vui::compose]] (
                                  const mat::ButtonContentScope &) {
                Vec<cx::Element> actions;
                if (current->has_inactive())
                    actions.push(toolbar_icon(tr::inactive(), icons::warning(), open_inactive));
                actions.push(toolbar_icon(tr::check_updates(), icons::update(), inputs.check_updates, current->can_check()));
                actions.push(toolbar_icon(tr::install_zip(), icons::add(), inputs.pick_zip, inputs.can_pick_zip && current->can_inspect()));
                return cx::row(rstd::move(actions));
            } }),
    });
    auto list = cx::scroll_view(packages(current.clone(), rstd::move(translations), locale.as_str(), width, inputs, theme),
                                { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true, .fit_height = !compact } })
                    .reference(scroll_ref);
    list = mat::interactive_scrollbar({ .viewport = rstd::move(list), .scroll = scroll_ref });
    list = mat::with_top_app_bar_scroll({
        .scroll_view = scroll_ref,
        .state = scroll_state,
        .on_change = mat::ClickAction { [overlap, scroll_state] {
            (void)overlap.set(scroll_state.progress().overlap_fraction > 0);
        } },
        .content = rstd::move(list),
    });
    auto page = window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [back](vui::PopupCloseReason) {
                back();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .content_insets = { 0, 0, 0, 12 },
                     .width = compact ? None<Scalar>() : Some(Scalar(width)),
                     .max_height = compact ? None<Scalar>() : Some(Scalar(viewport.height * .8f)),
                     .scrim = compact ? Some(Color { 0, 0, 0, 0 }) : None<Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(page_title)),
                     .size_motion = mat::DialogSizeMotion::Height },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(list)] {
                return item;
            },
    });
    Vec<cx::Element> overlays;
    if (current->preview)
        overlays.push(install_dialog(viewport, current->preview->clone(), inputs, theme));
    else if (inactive_open.get())
        overlays.push(inactive_dialog(viewport, current.clone(), close_inactive, theme));
    return cx::window_popup_host(rstd::move(page), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
