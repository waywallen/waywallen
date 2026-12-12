export module waywallen.vui_ui:playlists.sheet;
import :icons.slots;
import :images.thumbnails;
import :l10n.library;
import :l10n.playlists;
import :library.model;
import :playlists.feed;
import :presentation.targets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Index;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx    = vui::compose;
namespace mat   = vui::material3;
namespace words = waywallen::vui_ui::l10n::playlists;

namespace waywallen::vui_ui
{
export struct PlaylistActions {
    mat::ClickAction            close, open_hidden, back_to_list, choose_all;
    cx::Action<void(ref<str>)>  choose_target;
    cx::Action<void(i64)>       toggle;
    cx::Action<void(ref<str>)>  create;
    cx::Action<void(i64)>       remove;
    mat::ClickAction            refresh_hidden, more_hidden;
    cx::Action<void(ref<str>)>  unhide;
    cx::Action<void(i64, bool)> edit;
    cx::Action<void(i64)>       edit_wallpapers;
    cx::Action<void(ref<str>)>  create_smart;
};

export auto playlist_notice(PlaylistNotice notice, ref<str> locale) -> String {
    const auto messages = words::messages(locale);
    using Kind = PlaylistNoticeKind;
    switch (notice.kind) {
    case Kind::Created: return messages.created();
    case Kind::Deleted: return messages.deleted();
    case Kind::CreateFailed: return messages.create_failed();
    case Kind::DeleteFailed: return messages.delete_failed();
    case Kind::PlaybackFailed: return messages.playback_failed();
    case Kind::Unhidden: return messages.unhidden();
    case Kind::UnhideFailed:
        return notice.error.is_empty() ? messages.unhide_failed() : rstd::move(notice.error);
    }
    return {};
}

namespace
{
using Role = mat::TypographyRole;

auto width_at_least_one(Scalar maximum, Scalar space) -> Scalar {
    return min(maximum, max(Scalar(1), space));
}

auto center_text(String text, const mat::Theme& theme, Scalar width, bool error = false)
    -> cx::Element {
    auto format      = theme.typography.get(Role::BodyLarge).format();
    format.alignment = vui::TextAlignment::Center;
    format.wrap      = vui::TextWrap::Word;
    auto body        = cx::text(text.as_str())
                           .format(format)
                           .color(error ? theme.colors.error : theme.colors.on_surface_variant)
                           .style(NodeStyleBuilder {}
                                      .vertical(Alignment::Center)
                                      .horizontal(Alignment::Center)
                                      .max_width(max(Scalar(1), width))
                                      .build());
    return body;
}

[[vui::compose]]
auto icon(String caption, mat::VectorIcon glyph, mat::ClickAction action, bool enabled = true,
          bool busy = false, bool small = false) -> cx::Element {
    if (busy) {
        auto progress =
            mat::loading_indicator({ .size = Some(Scalar(24)), .label = Some(caption.clone()) });
        return cx::Stack { rstd::move(progress).style(NodeStyleBuilder {}
                                                          .horizontal(Alignment::Center)
                                                          .vertical(Alignment::Center)
                                                          .build()) }
            .style(NodeStyleBuilder {}.width(48).height(48).build());
    }
    auto button = mat::icon_button({
        .label    = caption.clone(),
        .on_click = action,
        .enabled  = enabled,
        .size     = small ? mat::ButtonSize::ExtraSmall : mat::ButtonSize::Small,
        .content  = icons::slot(glyph),
    });
    return mat::tooltip_box({
        .anchor  = rstd::move(button),
        .options = { .passive_hover = true },
        .content = mat::TooltipContent { [caption = rstd::move(caption)](const mat::TooltipScope&) {
            return mat::plain_tooltip({ .label = caption.clone() });
        } },
    });
}

[[vui::compose]] auto target_tip(const PlaylistSnapshot& state, const PresentationTarget& target) -> String {
    if (target.kind != TargetKind::Canvas) return {};
    const auto* canvas = state.targets->find_canvas(target.canvas_id.as_str());
    if (! canvas) return {};
    const auto online = rstd::format("{}", canvas->online_display_count());
    const auto count  = rstd::format("{}", canvas->members.len());
    return words::canvas_members(online.as_str(), count.as_str());
}

[[vui::compose]]
auto target_flow(PlaylistSnapshot::Ptr state, Scalar width, const PlaylistActions& actions)
    -> cx::Element {
    Vec<cx::Element> chips;
    const bool       enabled = state->ready && ! state->playback_busy;
    chips.push(mat::tooltip_box({
        .anchor  = mat::filter_chip({
            .label                    = words::all(),
            .selected                 = state->selection.all,
            .on_click                 = actions.choose_all,
            .enabled                  = enabled,
            .show_selection_indicator = true,
        }),
        .options = { .passive_hover = true },
        .content = mat::TooltipContent { [](const mat::TooltipScope&) {
            return mat::plain_tooltip({ .label = words::all_tip() });
        } },
    }));
    for (const auto& target : state->targets->targets) {
        const auto       key    = cx::group(cx::Key { target.key.as_str() });
        const bool       canvas = target.kind == TargetKind::Canvas;
        const auto       glyph  = canvas ? icons::dashboard() : icons::monitor();
        mat::ClickAction click { [choose = actions.choose_target, id = target.key.clone()] {
            choose(id.as_str());
        } };
        auto             chip =
            mat::filter_chip(
                {
                    .label = target.label.clone(),
                    .selected =
                        ! state->selection.all && state->selection.contains(target.key.as_str()),
                    .on_click                 = click,
                    .enabled                  = enabled,
                    .show_selection_indicator = true,
                    .leading = Some(mat::ChipSlot { [glyph](const mat::ChipContentScope& scope) {
                        return icons::render(glyph, scope.icon_size, scope.color);
                    } }),
                })
                .style(NodeStyleBuilder {}
                           .max_width(width_at_least_one(canvas ? 240 : 220, width))
                           .build());
        auto tip = target_tip(*state, target);
        if (! tip.is_empty())
            chip = mat::tooltip_box({
                .anchor  = rstd::move(chip),
                .options = { .passive_hover = true },
                .content = mat::TooltipContent { [tip = rstd::move(tip)](const mat::TooltipScope&) {
                    return mat::plain_tooltip({ .label = tip.clone() });
                } },
            });
        chips.push(rstd::move(chip));
    }
    return cx::flow_row(rstd::move(chips), { .column_spacing = 6, .row_spacing = 6 })
        .style(NodeStyleBuilder {}.width(width).build());
}

[[vui::compose]] auto supporting(const PlaylistSnapshot& state, const PlaylistRow& row) -> String {
    bool waiting = false;
    for (const auto& target : state.targets->targets)
        for (auto id : target.display_ids) {
            const auto* status = state.find_display(id);
            if (! status || status->active != row.id) continue;
            if (! status->error.is_empty()) return status->error.clone();
            waiting |= status->waiting;
        }
    if (waiting) return words::waiting();
    auto count = words::wallpaper_count(i64(row.count.to_primitive()));
    return row.smart ? rstd::format("{} · {}", words::smart(), count) : rstd::move(count);
}

auto playlist_tags(const PlaylistSnapshot& state, i64 id, const mat::Theme& theme)
    -> Vec<cx::Element> {
    Vec<cx::Element> tags;
    const auto       style = theme.typography.get(Role::LabelSmall);
    const auto       h     = style.line_height + 6;
    for (const auto& target : state.targets->targets) {
        if (! state.plays_on(target, id)) continue;
        auto       caption = cx::text(target.label.as_str())
                                 .format(style.format())
                                 .color(theme.colors.on_secondary_container)
                                 .style(NodeStyleBuilder {}.vertical(Alignment::Center).build());
        const auto inset   = [] {
            return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(8).build());
        };
        tags.push(cx::Row { inset(), rstd::move(caption), inset() }.style(
            NodeStyleBuilder {}
                .height(h)
                .background(theme.colors.secondary_container)
                .radius(h * .5)
                .hit_test_visible(false)
                .build()));
    }
    return tags;
}

auto playlist_item(mat::ListItemArgs args, const mat::Theme& theme, Scalar radius) -> cx::Element {
    auto colors             = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shapes =
        mat::list_item_shapes(theme, mat::ListItemSegment::None, mat::ListItemVariant::Baseline);
    shapes.normal = mat::ShapeSpec::rounded(radius);
    args.padding = Some(vui::Insets {16, 8, 12, 8});
    args.colors = Some(colors);
    args.shapes = Some(shapes);
    args.variant = mat::ListItemVariant::Baseline;
    return mat::list_item(rstd::move(args));
}

[[vui::compose]]
auto list_row(PlaylistSnapshot::Ptr state, PlaylistRow::Ptr row, Scalar width,
              const PlaylistActions& actions) -> cx::Element {
    const auto theme      = mat::current_theme();
    const auto id         = row->id;
    const auto has_target = state->has_play_target();
    const auto playing    = state->plays_on_selection(id);
    auto       tags       = playlist_tags(*state, id, theme);
    auto       footer = tags.is_empty()
                            ? None<mat::ListItemSlot>()
                            : Some(mat::ListItemSlot {
                                  [tags = cx::flow_row(rstd::move(tags),
                                                       { .column_spacing = 4, .row_spacing = 4 })](
                                      const mat::ListItemScope&) {
                                return tags;
                                  } });
    auto play_name = ! has_target ? words::no_targets() : playing ? words::pause() : words::play();
    const bool edit_items = ! row->smart;
    return playlist_item(
               { .headline   = row->name.is_empty() ? words::untitled() : row->name.clone(),
                 .supporting = supporting(*state, *row),
                 .trailing   = Some(mat::ListItemSlot {
                     [play_name = rstd::move(play_name),
                      playing,
                      edit_items,
                      play_enabled = state->ready && has_target && ! state->playback_busy,
                      busy         = state->playback_busy,
                      edit_enabled = state->ready && ! state->creating && ! state->deleting,
                      play         = actions.toggle,
                      remove       = actions.remove,
                      edit         = actions.edit,
                      smart        = row->smart,
                      select_items = actions.edit_wallpapers,
                      id] [[vui::compose]] (const mat::ListItemScope&) {
                         auto buttons =
                             cx::elements({ icon(play_name.clone(),
                                                 playing ? icons::pause() : icons::play_arrow(),
                                                 mat::ClickAction { [play, id] {
                                                     play(id);
                                                 } },
                                                 play_enabled,
                                                 busy),
                                            icon(words::edit(),
                                                 icons::edit(),
                                                 mat::ClickAction { [edit, id, smart] {
                                                     edit(id, smart);
                                                 } },
                                                 edit_enabled) });
                         if (edit_items)
                             buttons.push(icon(words::edit_wallpapers(),
                                               icons::edit_note(),
                                               mat::ClickAction { [select_items, id] {
                                                   select_items(id);
                                               } },
                                               edit_enabled));
                         buttons.push(icon(words::remove(),
                                           icons::icon_delete(),
                                           mat::ClickAction { [remove, id] {
                                               remove(id);
                                           } },
                                           edit_enabled));
                         return cx::row(rstd::move(buttons)).gap(4);
                     } }),
                 .footer     = rstd::move(footer) },
               theme,
               12)
        .style(NodeStyleBuilder {}.width(width).min_height(64).build());
}

[[vui::compose]]
auto sheet_content(PlaylistSnapshot::Ptr state, Scalar width, const PlaylistActions& actions)
    -> cx::Element {
    const auto theme       = mat::current_theme();
    auto       title       = theme.typography.get(Role::TitleMedium).format();
    const auto sheet_width = max(Scalar(1), width - 32);
    auto       bar =
        cx::Row {
            cx::text(words::title().as_str())
                .format(title)
                .color(theme.colors.on_surface)
                .style(NodeStyleBuilder {}.vertical(Alignment::Center).build())
                .weight(1),
            icon(words::hidden(), icons::visibility_off(), actions.open_hidden),
            icon(words::create(),
                 icons::playlist_add(),
                 mat::ClickAction { [create = actions.create, messages = words::messages()] {
                     create(messages.new_playlist().as_str());
                 } },
                 state->ready && ! state->creating && ! state->deleting,
                 state->creating),
            icon(words::create_smart(),
                 icons::filter_plus(),
                 mat::ClickAction { [create = actions.create_smart, messages = words::messages()] {
                     create(messages.smart().as_str());
                 } },
                 state->ready && ! state->creating && ! state->deleting),
        }
            .style(NodeStyleBuilder {}.width(sheet_width).horizontal(Alignment::Center).build());
    auto flow =
        target_flow(state.clone(), sheet_width, actions)
            .style(NodeStyleBuilder {}.width(sheet_width).horizontal(Alignment::Center).build());
    Vec<cx::Element> body = cx::elements({ rstd::move(bar), rstd::move(flow) });
    if (state->list_loading) {
        body.push(
            mat::linear_progress_indicator(
                { .extent        = Some(Scalar(sheet_width)),
                  .label         = words::title(),
                  .linear_motion = { .indeterminate = mat::LinearIndeterminateMotion::Disjoint } })
                .style(NodeStyleBuilder {}.horizontal(Alignment::Center).build()));
    } else if (state->playlists->is_empty()) {
        body.push(cx::Stack { center_text(words::empty(), theme, sheet_width) }.style(
            NodeStyleBuilder {}
                .width(sheet_width)
                .height(96)
                .horizontal(Alignment::Center)
                .build()));
    }
    if (! state->playlists->is_empty()) {
        const auto count            = Index(state->playlists->len().to_primitive());
        Scalar     preferred_height = 16;
        for (const auto& row : *state->playlists) {
            bool active = false;
            for (const auto& target : state->targets->targets)
                active |= state->plays_on(target, row->id);
            preferred_height += active ? 94 : 70;
        }
        preferred_height = min(Scalar(360), max(Scalar(120), preferred_height));
        cx::LazyContent rows;
        cx::require(rows.items(
            count,
            [state = state.clone(), sheet_width, actions] [[vui::compose]] (Index index) {
                return list_row(
                    state.clone(), (*state->playlists)[usize(index)].clone(), sheet_width, actions);
            },
            [state = state.clone()](Index index) -> cx::LazyItemInfo {
                return { .key = Some(cx::Key {
                             vui::Serial((*state->playlists)[usize(index)]->id.to_primitive()) }) };
            }));
        body.push(
            cx::lazy_column({ .padding = { 16, 0, 16, 16 }, .spacing = 6, .estimated_extent = 64 },
                            rstd::move(rows))
                .style(NodeStyleBuilder {}.width(width).height(preferred_height).build()));
    }
    return cx::column(rstd::move(body))
        .gap(8)
        .style(NodeStyleBuilder {}.width(width).gap(8).build());
}

[[vui::compose]]
auto hidden_row(LibrarySnapshot::Row row, PlaylistSnapshot::Ptr state, ThumbnailStore* images,
                Scalar scale, bool playing, const PlaylistActions& actions) -> cx::Element {
    const auto theme = mat::current_theme();
    auto preview = thumbnail(images,
                             row->preview.as_str(),
                             row->wp_type.as_str() == "image"_str ? row->resource.as_str() : ""_str,
                             72 * scale,
                             {},
                             vui::ImageFit::Cover,
                             Some(Size { 72, 48 }), {}, playing);
    auto leading =
        cx::Stack { rstd::move(preview) }.style(NodeStyleBuilder {}.width(72).height(48).build());
    return playlist_item(
        { .headline = row->name.is_empty() ? words::untitled() : row->name.clone(),
          .leading  = Some(mat::ListItemSlot { [leading](const mat::ListItemScope&) {
              return leading;
          } }),
          .trailing = Some(mat::ListItemSlot {
              [row       = row.clone(),
               available = state->ready && state->unhide_id.is_empty(),
               busy      = state->unhide_id == row->id,
               unhide    = actions.unhide] [[vui::compose]] (const mat::ListItemScope&) {
                  return icon(words::unhide(),
                              icons::visibility(),
                              mat::ClickAction { [row = row.clone(), unhide] {
                                  unhide(row->id.as_str());
                              } },
                              available,
                              busy,
                              true);
              } }) },
        theme,
        10);
}

[[vui::compose]]
auto hidden_feed_end(cx::LazyState scroll, Index count, mat::ClickAction more) -> cx::Element {
    const auto matches = [count](const cx::LazyLayoutInfo& layout) {
        return layout.item_count == count && layout.near_end(2);
    };
    if (matches(cx::read(scroll.layout_info_value().unwrap()))) {
        cx::on_commit([scroll, matches, more](cx::CommittedContext&) -> cx::ComposeResult<empty> {
            if (const auto layout = scroll.current_layout_info(); layout && matches(*layout))
                more();
            return Ok(empty {});
        });
    }
    return {};
}

[[vui::compose]]
auto hidden_list(PlaylistSnapshot::Ptr state, ThumbnailStore* images, Scalar scale,
                 Scalar body_width, const PlaylistActions& actions) -> cx::Element {
    const auto theme = mat::current_theme();
    if (! state->hidden_error.is_empty())
        return cx::Stack { center_text(state->hidden_error.clone(), theme, body_width - 48, true) };
    if (! state->hidden_loaded && state->hidden_loading)
        return cx::Stack { mat::loading_indicator({ .label = Some(words::hidden()) })
                               .style(NodeStyleBuilder {}
                                          .horizontal(Alignment::Center)
                                          .vertical(Alignment::Center)
                                          .build()) };
    if (state->hidden->is_empty())
        return cx::Stack { state->hidden_loaded
                               ? center_text(words::hidden_empty(), theme, body_width - 48)
                               : cx::Element {} };
    const auto count  = Index(state->hidden->len().to_primitive());
    const auto scroll = cx::remember_saveable_lazy_state(cx::Key { "hidden-wallpaper-scroll"_str });
    cx::LazyContent rows;
    cx::require(rows.items(
        count,
        [state = state.clone(), images, scale, actions, scroll] [[vui::compose]] (Index index) {
            const auto layout = cx::snapshot(scroll.layout_info_value().unwrap());
            return hidden_row(
                (*state->hidden)[usize(index)].clone(), state.clone(), images, scale,
                thumbnail_item_visible(layout.value(), index), actions);
        },
        [state = state.clone()](Index index) -> cx::LazyItemInfo {
            return { .key = Some(cx::Key { (*state->hidden)[usize(index)]->id.as_str() }) };
        }));
    const auto reference = cx::node();
    auto       column =
        cx::lazy_column(
            { .state = scroll, .padding = { 16, 8, 16, 16 }, .spacing = 6, .estimated_extent = 64 },
            rstd::move(rows))
            .reference(reference);
    return cx::Stack { mat::interactive_scrollbar({
                           .viewport = rstd::move(column),
                           .scroll   = reference,
                       }),
                       state->hidden_has_more && ! state->hidden_loading
                           ? hidden_feed_end(scroll, count, actions.more_hidden)
                           : cx::Element {} };
}
} // namespace

export [[vui::compose]]
auto playlist_sheet(Size window, PlaylistSnapshot::Ptr state, PlaylistActions actions)
    -> cx::Element {
    using Sheet      = mat::BottomSheetValue;
    const bool open  = state->pane == PlaylistPane::List;
    const auto width = width_at_least_one(560, window.width);
    return mat::modal_bottom_sheet({
        .value           = open ? Sheet::Expanded : Sheet::Hidden,
        .on_value_change = cx::Action<void(Sheet)> { [close = actions.close](Sheet value) {
            if (value == Sheet::Hidden) close();
        } },
        .options         = { .max_width     = 560,
                             .allow_partial = false,
                             .top_margin    = 48,
                             .nested_drag   = true },
        .sheet           = cx::Content { [state = state.clone(), width, actions] [[vui::compose]] {
            return mat::tooltip_host({
                .content = cx::Content { [state = state.clone(), width, actions] [[vui::compose]] {
                    return sheet_content(state.clone(), width, actions);
                } },
            });
        } },
    });
}

export [[vui::compose]]
auto hidden_wallpapers(Size window, PlaylistSnapshot::Ptr state, ThumbnailStore* images,
                       Scalar scale, PlaylistActions actions) -> cx::Element {
    if (state->pane != PlaylistPane::Hidden) return {};
    const auto theme   = mat::current_theme();
    const bool compact = window.width < mat::adaptive::MediumWidthLowerBound;
    const auto width   = compact ? window.width : width_at_least_one(448, window.width);
    auto       header  = mat::top_app_bar({
        .title      = words::hidden(),
        .options    = { .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot {
            [back = actions.back_to_list] [[vui::compose]] (const mat::ButtonContentScope&) {
                return mat::icon_button({
                    .label    = l10n::library::back(),
                    .on_click = back,
                    .content  = icons::slot(icons::arrow_back()),
                });
            } }),
        .actions    = Some(
            mat::ButtonSlot { [refresh = actions.refresh_hidden,
                               enabled = state->ready && ! state->hidden_loading] [[vui::compose]] (
                                  const mat::ButtonContentScope&) {
                return icon(words::refresh(), icons::refresh(), refresh, enabled);
            } }),
    });
    auto       body    = mat::tooltip_host({
        .content =
            cx::Content { [state = state.clone(), images, scale, width, actions] [[vui::compose]] {
                return hidden_list(state.clone(), images, scale, width, actions);
            } },
    });
    return mat::page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> {
                [back = actions.back_to_list](vui::PopupCloseReason) {
                    back();
                } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .width        = compact ? None<Scalar>() : Some(Scalar(width)),
                     .height       = compact ? None<Scalar>() : Some(Scalar(600)),
                     .max_height   = compact ? None<Scalar>() : Some(window.height * .8),
                     .scrim        = compact ? Some(vui::Color { 0, 0, 0, 0 }) : None<vui::Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(words::hidden()) },
        .app_bar =
            [item = rstd::move(header)] {
                return item;
            },
        .content =
            [item = rstd::move(body)] {
                return item;
            },
    });
}
} // namespace waywallen::vui_ui
