export module waywallen.vui_ui:library.detail_page;
import :presentation.error_text;
import :backend.renderer_plugins;
import :desktop.external_link;
import :images.thumbnails;
import :l10n.library;
import :library.artwork;
import :library.detail_chrome;
import :library.detail_description;
import :library.detail_feed;
import :library.detail_info;
import :library.detail_labels;
import :library.detail_layout;
import :library.detail_properties;
import :library.detail_properties_model;
import :library.model;
import :l10n.library_selection;
import :icons.slots;
import :presentation.apply;
import :presentation.targets;
import :ui.sheet;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct DetailPageInputs {
    vui::state::Value<DetailSnapshot::Ptr> detail;
    vui::state::Value<TargetSnapshot::Ptr> targets;
    vui::state::Value<TargetSelection> target_selection;
    vui::state::Value<RendererPluginsSnapshot::Ptr> renderer_plugins;
    vui::state::Value<ApplyView> application;
    WallpaperLabelInputs labels;
    cx::Action<void()> close;
    cx::Action<void()> refresh;
    mat::ClickAction open_plugins;
    cx::Action<void()> select_all_targets;
    cx::Action<void(ref<str>)> toggle_target;
    cx::Action<void(ApplyIntent)> apply;
    cx::Action<void(WallpaperDetailOperation, ref<str>)> mutate;
    cx::Action<void(ref<str>)> open_web;
    cx::Action<void(String)> open_folder;
    cx::Action<void(ref<str>, WallpaperLayoutEdit)> edit_layout;
    cx::Action<void(ref<str>, WallpaperPropertyEdit)> edit_property;
    PickSceneTexture pick_texture;
    vui::state::Value<bool> can_pick_texture;
    cx::Action<void(ref<str>, WallpaperPresetCommand)> edit_preset;
    cx::Action<void(WallpaperPresetNotice)> preset_notice;
};

export struct DetailDialogs {
    cx::Action<void(DetailSnapshot::Ptr)> open_info;
    cx::Action<void(u64)> request_remove;
};

namespace {
namespace strings = l10n::library;

auto label(ref<str> label, const mat::Theme &theme, mat::TypographyRole role, bool contrast = true,
           vui::Index max_lines = 0, Option<vui::Color> color = {}) -> cx::Element {
    return mat::text({
        .value = String::make(label),
        .role = role,
        .color =
            Some(vui::Color(color.unwrap_or(contrast ? theme.colors.on_surface : theme.colors.on_surface_variant))),
        .max_lines = Some(vui::Index(max_lines)),
        .overflow = max_lines ? Some(vui::TextOverflow::Ellipsis) : None<vui::TextOverflow>(),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
}

auto short_resource(ref<str> resource) -> String {
    const auto path = rstd::path::PathBuf::from(resource);
    const auto basename = path.as_path().file_name();
    if (!basename)
        return String::make(resource);
    const auto name = basename->to_str();
    if (!name)
        return String::make(resource);
    if (auto parent = path.as_path().parent())
        if (auto folder = parent->file_name())
            if (auto directory = folder->to_str())
                return rstd::format("{}/{}", *directory, *name);
    return String::make(*name);
}

[[vui::compose]]
auto target_choices(TargetSnapshot::Ptr snapshot, bool enabled, const DetailPageInputs &inputs) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto selection = cx::snapshot(inputs.target_selection);
    const auto &selected_targets = selection.value();
    auto items = cx::elements({
        mat::filter_chip({
            .label = strings::all_targets(),
            .selected = selected_targets.all,
            .on_click = inputs.select_all_targets,
            .enabled = enabled,
            .show_selection_indicator = true,
        }),
    });
    for (const auto &target : snapshot->targets) {
        const auto key = cx::Key { target.key.as_str() };
        auto group = cx::group(key);
        const bool canvas = target.kind == TargetKind::Canvas;
        const bool selected = !selected_targets.all && selected_targets.contains(target.key.as_str());
        auto trailing = mat::ChipSlot { [canvas](const mat::ChipContentScope &scope) {
            return icons::render(canvas ? icons::dashboard() : icons::monitor(), scope.icon_size, scope.color);
        } };
        auto chip = mat::filter_chip({
            .label = target.label.clone(),
            .selected = selected,
            .on_click =
                mat::ClickAction { [toggle = inputs.toggle_target, key = target.key.clone()] {
                    toggle(key.as_str());
                } },
            .enabled = enabled,
            .show_selection_indicator = true,
            .trailing = Some(rstd::move(trailing)),
        });
        if (canvas) {
            if (const auto *info = snapshot->find_canvas(target.canvas_id.as_str())) {
                auto tooltip = strings::canvas_targets_online(i64(info->online_display_count().to_primitive()),
                                                              i64(info->members.len().to_primitive()));
                chip = rstd::move(chip).modifier(mat::tooltip_trigger(
                    mat::TooltipContent { [tooltip = rstd::move(tooltip)](const mat::TooltipScope &) {
                        return mat::plain_tooltip({ .label = tooltip.clone() });
                    } },
                    { .enabled = enabled }));
            }
        }
        items.push(rstd::move(chip).max_width(Some(Scalar(canvas ? 240 : 220))).key(key));
    }
    return cx::column({ .gap = 4 },
                      {
                          label(strings::apply_to().as_str(), theme, mat::TypographyRole::LabelMedium, false),
                          cx::flow_row(rstd::move(items), { .column_spacing = 6, .row_spacing = 6 }).align_x(Alignment::Stretch),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto renderer_choices(RendererPluginsSnapshot::Ptr plugins, ref<str> type, cx::State<String> choice) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto chosen = cx::snapshot(choice.value());
    const auto current = selected_apply_renderer(*plugins, type, chosen.value().as_str());
    Vec<cx::Element> items;
    for (const auto &candidate : plugins->candidates(type)) {
        const auto key = cx::Key { candidate.name.as_str() };
        auto group = cx::group(key);
        items.push(mat::filter_chip(
                       {
                           .label = candidate.name.clone(),
                           .selected = candidate.name.as_str() == current,
                           .on_click = mat::ClickAction { [choice, name = candidate.name.clone()] {
                               (void)choice.set(name.clone());
                           } },
                           .show_selection_indicator = true,
                       })
                       .key(key));
    }
    return cx::column({ .gap = 4 },
                      {
                          label(strings::renderer_choice().as_str(), theme, mat::TypographyRole::LabelMedium, false),
                          cx::flow_row(rstd::move(items), { .column_spacing = 6, .row_spacing = 6 }).align_x(Alignment::Stretch),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto renderer_missing_notice(String type, const mat::Theme &theme, mat::ClickAction open_plugins)
    -> cx::Element {
    auto caption = strings::renderer_missing(type.as_str());
    return cx::column(
               { .modifier = cx::Modifier {}.background(theme.colors.surface_container_high, 12).padding(12), .gap = 4 },
               {
                   cx::row({ .gap = 8 },
                           [&](cx::RowScope &row) {
                               row.add(icons::render(icons::warning(), 18, theme.colors.primary));
                               row.add(
                                   label(caption.as_str(), theme, mat::TypographyRole::BodySmall, false).modifier(row.weight(1)));
                           })
                       .align_x(Alignment::Stretch)
                       .align_y(Alignment::Center),
                   mat::button({
                       .label = strings::renderer_missing_action(),
                       .on_click = rstd::move(open_plugins),
                       .variant = mat::ButtonVariant::Text,
                   }),
               })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto detail_panel(Size size, Scalar scale, ThumbnailStore *images, DetailSnapshot::Ptr detail,
                  TargetSnapshot::Ptr targets, bool connected, const DetailPageInputs &inputs,
                  DetailDialogs dialogs)
    -> cx::Element {
    if (!detail->row)
        return {};
    const auto theme = mat::current_theme();
    const auto row = detail->row->clone();
    constexpr Scalar inset = 16;
    const auto panel_w = rstd::cmp::max(Scalar(1), size.width - inset * 2);
    constexpr Scalar hero_h = 200;
    const auto active = cx::snapshot(inputs.application);
    const bool pending = active.value().phase == ApplyPhase::Pending;
    const auto selection = cx::snapshot(inputs.target_selection);
    const auto registry = cx::snapshot(inputs.renderer_plugins);
    const auto plugins = registry.value().clone();
    const bool renderers_known = plugins->phase == RendererPluginsPhase::Loaded;
    const auto wp_type = row->wp_type.as_str();
    const bool has_targets = !targets->targets.is_empty();
    const bool has_display_snapshot = targets->displays_known;
    const bool portal = has_display_snapshot && !has_targets && targets->displays.is_empty() &&
                        row->wp_type.as_str() == "image"_str;
    const bool missing_renderer = renderers_known && !portal && plugins->candidates(wp_type).is_empty();
    bool explicit_valid = false;
    for (const auto &target : targets->targets)
        explicit_valid = explicit_valid || selection.value().contains(target.key.as_str());
    const bool selectable = has_targets && (selection.value().all || explicit_valid);

    auto preview =
        wallpaper_artwork(images, row.clone(), { panel_w, hero_h }, scale, vui::ImageFit::Contain);
    const auto untitled = row->name.is_empty() ? strings::untitled() : String {};
    const auto name = row->name.is_empty() ? untitled.as_str() : row->name.as_str();
    auto title = label(name, theme, mat::TypographyRole::TitleLarge, true, 2);
    auto body = cx::elements({
        cx::column({
            cx::native(vui::LayoutKind::Leaf).modifier(cx::Modifier {}.height(4)).hit_test_visible(false),
            cx::stack({ .modifier = cx::Modifier {}.size(panel_w, hero_h) }, { rstd::move(preview) }),
        }),
        rstd::move(title),
    });

    Vec<mat::ButtonGroupItem> actions;
    if (row->supports_item_unsubscribe)
        actions.push(detail_action("unsubscribe"_str, icons::unsubscribe(), detail->unsubscribed ? strings::detail_unsubscribed() : strings::detail_unsubscribe(), mat::ClickAction { [mutate = inputs.mutate, id = row->id.clone()] {
                                       mutate(WallpaperDetailOperation::Unsubscribe, id.as_str());
                                   } },
                                   connected && !detail->unsubscribed));
    else if (row->removal != WallpaperRemoval::None) {
        auto label = row->removal == WallpaperRemoval::Trash ? l10n::library_selection::trash_action() : row->removal == WallpaperRemoval::Download ? l10n::library_selection::download_action()
                                                                                                                                                    : strings::detail_remove();
        actions.push(detail_action("remove"_str, icons::icon_delete(), rstd::move(label), mat::ClickAction { [request = dialogs.request_remove, serial = detail->selection] {
                                       request(serial);
                                   } },
                                   connected && !detail->removing));
    }
    if (is_external_web_url(detail->web_url.as_str()))
        actions.push(detail_action("web"_str, icons::web(), strings::detail_web(), mat::ClickAction { [open = inputs.open_web, url = detail->web_url.clone()] {
                                       open(url.as_str());
                                   } }));
    const auto folder = containing_folder_path(row->resource.as_str(), row->wp_type.as_str() == "web"_str);
    actions.push(detail_action("folder"_str, icons::folder_open(), strings::detail_folder(), mat::ClickAction { [open = inputs.open_folder, path = folder ? folder->clone() : String {}] {
                                   if (!path.is_empty())
                                       open(path.clone());
                               } },
                               bool(folder)));
    actions.push(detail_action("info"_str, icons::info(), strings::info_action(), mat::ClickAction { [open_info = dialogs.open_info, detail = detail.clone()] {
                                   open_info(detail.clone());
                               } }));
    body.push(cx::row([&](cx::RowScope &bar) {
        bar.add(mat::text({
            .value = detail_type_label(row->wp_type.as_str()),
            .role = mat::TypographyRole::LabelLarge,
            .color = Some(vui::Color(theme.colors.on_surface_variant)),
            .modifier = bar.align(Alignment::Center),
            .wrap = Some(vui::TextWrap::None),
        }));
        bar.add(cx::stack({ .modifier = bar.weight(1) }, { detail_action_bar(rstd::move(actions)) }));
        bar.add(detail_icon(icons::close(), strings::browse_close(), inputs.close));
    }));
    Vec<cx::Element> captions, values;
    auto metadata = [&](String caption, String value, Option<vui::Color> color = {}) {
        captions.push(label(caption.as_str(), theme, mat::TypographyRole::LabelMedium, false, 1)
                          .modifier(cx::Modifier {}.height(20)));
        values.push(label(value.as_str(), theme, mat::TypographyRole::BodyMedium, true, 1, color)
                        .modifier(cx::Modifier {}.height(20)));
    };
    if (!row->resource.is_empty())
        metadata(strings::detail_path(), short_resource(row->resource.as_str()));
    if (row->width != u32() && row->height != u32()) {
        metadata(strings::detail_resolution(), rstd::format("{}×{}", row->width, row->height));
    }
    if (detail->size > i64())
        metadata(strings::browse_size(), bytes_label(detail->size));
    if (row->update_available)
        metadata(strings::info_update(), strings::info_update_available(), Some<vui::Color>(theme.colors.tertiary));
    if (!captions.is_empty())
        body.push(cx::row({ .gap = 12 }, [&](cx::RowScope &line) {
            line.add(cx::column({ .gap = 4 }, rstd::move(captions)));
            line.add(cx::column({ .modifier = line.weight(1), .gap = 4 }, rstd::move(values)));
        }));
    if (!row->tags.is_empty()) {
        const auto labels = WallpaperLabels { cx::read(inputs.labels.source),
                                              cx::read(inputs.labels.translations),
                                              cx::current_locale().message_locale };
        Vec<cx::Element> tags;
        for (const auto &value : row->tags)
            tags.push(detail_tag(labels.value(value.as_str()).as_str(), theme));
        body.push(cx::flow_row(rstd::move(tags), { .column_spacing = 6, .row_spacing = 6 }));
    }
    if (detail->description_markup)
        body.push(detail_description(detail->description_markup->clone(), images, panel_w, inputs.open_web));
    if (detail->loading && !detail->loaded) {
        body.push(mat::circular_progress_indicator(
            { .extent = Some(Scalar(20)), .label = strings::loading_details() }));
    } else if (!detail->error.is_empty()) {
        body.push(label(error_text(detail->error.as_str()).as_str(), theme, mat::TypographyRole::BodyMedium));
        if (connected)
            body.push(mat::button({
                .label = strings::retry_details(),
                .on_click = inputs.refresh,
                .variant = mat::ButtonVariant::Text,
            }));
    }
    if (!row->id.is_empty())
        body.push(wallpaper_detail_layout(detail.clone(), panel_w, connected, inputs.edit_layout));
    if (!detail->property_schema.is_empty()) {
        auto edit = cx::Action<void(WallpaperPropertyEdit)> { [send = inputs.edit_property, row = row.clone()](WallpaperPropertyEdit value) {
            send(row->id.as_str(), rstd::move(value));
        } };
        body.push(detail_properties(detail.clone(), cx::read(inputs.labels.translations), rstd::move(edit), inputs.pick_texture, cx::read(inputs.can_pick_texture), connected, images, panel_w, scale));
    }

    auto content = cx::stack({ .modifier = cx::Modifier {}.width(size.width) },
                             { cx::column({ .modifier = cx::Modifier {}.width(panel_w), .gap = 12 }, rstd::move(body))
                                   .align_x(Alignment::Center) });
    const auto scroll_ref = cx::node();
    auto scroll = cx::scroll_view(rstd::move(content),
                                  { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } })
                      .reference(scroll_ref);

    auto choice_slot = None<cx::State<String>>();
    {
        auto wallpaper_key = cx::group(cx::Key { row->id.as_str() });
        auto type_key = cx::group(cx::Key { wp_type });
        auto registry_key = cx::group(cx::Key { vui::Serial(reinterpret_cast<rstd::uintptr_t>(&*plugins)) });
        choice_slot.insert(cx::state(String {}));
    }
    const auto choice = *choice_slot;
    auto submit = mat::ClickAction {
        [state = inputs.target_selection, id = row->id.clone(), type = row->wp_type.clone(), plugins = plugins.clone(), choice, portal, apply = inputs.apply] {
            auto current = vui::state::read(state);
            if (current.is_err())
                return;
            const auto snapshot = current.unwrap();
            const auto &value = snapshot.value();
            auto picked = vui::state::read(choice.value());
            if (!portal && picked.is_err())
                return;
            apply(ApplyIntent {
                .wallpaper_id = id.clone(),
                .all = value.all,
                .portal = portal,
                .target_keys = value.keys.clone(),
                .renderer_name = portal ? String {} : String::make(selected_apply_renderer(*plugins, type.as_str(), picked->value().as_str())),
                .wallpaper_type = type.clone(),
                .renderer_plugins = plugins.clone(),
            });
        }
    };
    auto style = mat::button_style(theme);
    style.minimum_interactive_size = style.container_height;
    auto apply =
        mat::busy_button({
                             .label = portal ? strings::apply_desktop() : strings::apply(),
                             .on_click = rstd::move(submit),
                             .state = { .busy = pending },
                             .enabled = connected && detail->loaded && (portal || (selectable && renderers_known)),
                             .style = Some(style),
                         })
            .align_x(Alignment::Stretch);
    Vec<cx::Element> footer_contents;
    if (has_targets)
        footer_contents.push(target_choices(targets.clone(), connected && !pending, inputs));
    if (renderers_known && plugins->candidates(wp_type).len() >= usize(2))
        footer_contents.push(renderer_choices(plugins.clone(), wp_type, choice));
    if (missing_renderer)
        footer_contents.push(renderer_missing_notice(detail_type_label(wp_type), theme, inputs.open_plugins));
    else
        footer_contents.push(rstd::move(apply));
    auto footer = cx::stack({ .modifier = cx::Modifier {}.width(size.width).padding(8) },
                            { cx::column({ .modifier = cx::Modifier {}.width(panel_w), .gap = 8 }, rstd::move(footer_contents))
                                  .align_x(Alignment::Center) });
    return cx::column({ .modifier = cx::Modifier {}.size(size) }, [&](cx::ColumnScope &column) {
        column.add(mat::interactive_scrollbar({
            .viewport = rstd::move(scroll),
            .scroll = scroll_ref,
            .modifier = column.weight(1).width(size.width),
        }));
        column.add(rstd::move(footer));
    });
}
} // namespace

export [[vui::compose]]
auto wallpaper_detail_content(Scalar scale, ThumbnailStore *images, bool connected, DetailPageInputs inputs,
                              DetailDialogs dialogs)
    -> cx::Element {
    const auto current = cx::read(inputs.detail);
    const auto detail = sheet_snapshot(current, current->row.is_some());
    if (!detail->row)
        return {};
    auto detail_key = cx::group(cx::Key { (*detail->row)->id.as_str() });
    const auto &targets = cx::read(inputs.targets);
    return cx::with_constraints(cx::Key { "wallpaper-detail-viewport"_str },
                                [scale, images, connected, inputs, dialogs, detail = detail.clone(), targets = targets.clone()](
                                    cx::CompositionContext &,
                                    vui::LayoutConstraints limits) -> cx::Element {
                                    const Size viewport { limits.max_width.unwrap_or(limits.min_width),
                                                          limits.max_height.unwrap_or(limits.min_height) };
                                    if (viewport.width <= 0 || viewport.height <= 0)
                                        return {};
                                    return mat::combo_box_host({
                                        .content = cx::Content { [viewport,
                                                                  scale,
                                                                  images,
                                                                  detail = detail.clone(),
                                                                  targets = targets.clone(),
                                                                  connected,
                                                                  inputs,
                                                                  dialogs] [[vui::compose]] {
                                            return detail_panel(
                                                viewport,
                                                scale,
                                                images,
                                                detail.clone(),
                                                targets.clone(),
                                                connected,
                                                inputs,
                                                dialogs);
                                        } },
                                    });
                                })
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
