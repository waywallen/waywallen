export module waywallen.vui_ui:library.selection_sheet;
import :icons.slots;
import :l10n.library_selection;
import :l10n.playlists;
import :library.selection;
import :library.model;
import :playlists.feed;
import :ui.sheet;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace words = waywallen::vui_ui::l10n::library_selection;
namespace playlist_words = waywallen::vui_ui::l10n::playlists;

namespace waywallen::vui_ui {
export struct LibrarySelectionSheetActions {
    cx::Action<void(LibrarySelectionPanel)> show;
    mat::ClickAction hide;
    cx::Action<void(u64)> remove;
    mat::ClickAction apply;
    cx::Action<void(ref<str>)> create;
    cx::Action<void(i64)> add;
};

export auto library_selection_notice(LibrarySelectionNotice notice, ref<str> locale) -> String {
    const auto messages = words::messages(locale);
    using Kind = LibrarySelectionNoticeKind;
    switch (notice.kind) {
    case Kind::Hidden:
        return messages.hidden(i64(notice.count.to_primitive()));
    case Kind::Unhidden:
        return messages.unhidden(i64(notice.count.to_primitive()));
    case Kind::Removed:
        return messages.removed(i64(notice.count.to_primitive()));
    case Kind::PartlyRemoved:
        return messages.partly_removed(i64(notice.count.to_primitive()), i64(notice.failed.to_primitive()));
    case Kind::Created:
        return messages.created();
    case Kind::Added:
        return messages.added();
    case Kind::PlaylistApplied:
        return messages.playlist_updated();
    case Kind::HideFailed:
        return notice.error.is_empty() ? messages.hide_failed() : rstd::move(notice.error);
    case Kind::RemoveFailed:
        return notice.error.is_empty() ? messages.remove_failed() : rstd::move(notice.error);
    case Kind::CreateFailed:
        return notice.error.is_empty() ? messages.create_failed() : rstd::move(notice.error);
    case Kind::AddFailed:
    case Kind::ApplyFailed:
        return notice.error.is_empty() ? messages.playlist_update_failed()
                                       : rstd::move(notice.error);
    case Kind::PlaylistLoadFailed:
        return notice.error.is_empty() ? messages.playlist_unavailable() : rstd::move(notice.error);
    }
    return {};
}

namespace {
using Owner = LibrarySelectionOwner;
using Panel = LibrarySelectionPanel;
using Role = mat::TypographyRole;
using Value = mat::BottomSheetValue;

auto heading(ref<str> text, const mat::Theme &theme) -> cx::Element {
    return mat::text(
        { .value = String::make(text), .role = Role::TitleMedium, .color = Some(vui::Color(theme.colors.on_surface)) });
}

[[vui::compose]]
auto tile(String label, mat::VectorIcon glyph, mat::ClickAction action, const mat::Theme &theme,
          bool enabled, bool selected = false) -> cx::Element {
    const auto variant = selected ? mat::ButtonVariant::FilledTonal : mat::ButtonVariant::Text;
    auto style = mat::button_style(theme, variant);
    style.container_height = 80;
    style.minimum_width = 88;
    style.radius = 28;
    style.content_padding = { 8, 0, 8, 0 };
    if (selected) {
        style.container = theme.colors.primary_container;
        style.content = theme.colors.on_primary_container;
    }
    return mat::button({
        .label = label.clone(),
        .on_click = rstd::move(action),
        .enabled = enabled,
        .variant = variant,
        .style = Some(style),
        .content = mat::ButtonSlot { [label = rstd::move(label), glyph](const mat::ButtonContentScope &scope) {
            return cx::column({ .gap = 8 },
                              {
                                  icons::render(glyph, 24, scope.color),
                                  mat::text({
                                      .value = label.clone(),
                                      .role = Role::LabelMedium,
                                      .color = Some(vui::Color(scope.color)),
                                      .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
                                  }),
                              })
                .align_x(Alignment::Center)
                .align_y(Alignment::Center);
        } },
    });
}

[[vui::compose]]
auto new_playlist(LibrarySelectionSnapshot::Ptr state, const LibrarySelectionSheetActions &actions,
                  const mat::Theme &theme) -> cx::Element {
    const auto editor = cx::require(cx::remember_ref<vui::TextEdit>([] {
                                        return vui::TextEdit::create(""_str).unwrap();
                                    }).get());
    const bool enabled = state->ready && state->count != u32() && !state->busy;
    const auto submit = mat::ClickAction {
        [view = editor->value(), create = actions.create, enabled, messages = words::messages()] {
            if (!enabled)
                return;
            const auto draft = vui::state::read(view);
            if (!draft || draft->value().composing)
                return;
            const auto text = draft->value().text.text().trim();
            if (!text.is_empty())
                create(text);
            else
                create(messages.new_playlist().as_str());
        }
    };
    return cx::column({ .modifier = cx::Modifier {}.padding(16), .gap = 8 },
                      {
                          heading(words::new_playlist().as_str(), theme),
                          mat::text_field({
                              .model = editor->clone(),
                              .placeholder = words::name(),
                              .on_submit = Some(cx::TextFieldSubmitAction { [submit](const vui::TextEditState &) {
                                  submit();
                              } }),
                              .variant = mat::TextFieldVariant::Outlined,
                              .enabled = enabled,
                              .input = { .propagate_escape = true },
                              .size = mat::TextFieldSize::ExtraSmall,
                          }),
                          mat::busy_button({
                              .label = words::create(),
                              .on_click = submit,
                              .state = { .busy = state->busy },
                              .enabled = enabled,
                              .size = Some(mat::ButtonSize::Small),
                              .leading = Some(icons::slot(icons::playlist_add())),
                          }),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto add_playlist(LibrarySelectionSnapshot::Ptr state, PlaylistSnapshot::Ptr playlists,
                  const LibrarySelectionSheetActions &actions, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> content;
    content.push(heading(words::add_playlist().as_str(), theme));
    if (playlists && playlists->list_loading)
        content.push(mat::linear_progress_indicator());
    Vec<cx::Element> rows;
    const bool enabled = state->ready && state->count != u32() && !state->busy;
    if (playlists) {
        for (const auto &entry : *playlists->playlists) {
            if (entry->smart)
                continue;
            const auto key = rstd::format("{}", entry->id);
            const auto group = cx::group(cx::Key { key.as_str() });
            auto shape = mat::ShapeSpec::rounded(12);
            rows.push(mat::list_item({
                .headline = entry->name.is_empty() ? words::untitled() : entry->name.clone(),
                .supporting = playlist_words::wallpaper_count(i64(entry->count.to_primitive())),
                .on_click = mat::ClickAction { [add = actions.add, id = entry->id] {
                    add(id);
                } },
                .enabled = enabled,
                .shapes = Some(mat::ListItemShapes { shape, shape, shape, shape }),
                .trailing = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
                    return icons::render(icons::add(), 24, scope.color);
                } }),
            }));
        }
    }
    if (!rows.is_empty()) {
        const auto height = min(Scalar(260), max(Scalar(88), Scalar(rows.len().to_primitive()) * 78 - 6));
        content.push(cx::scroll_view(
                         cx::column({ .gap = 6 }, rstd::move(rows)),
                         { .motion = { .enabled = true, .synchronous_drag = true } })
                         .modifier(cx::Modifier {}.height(height))
                         .align_x(Alignment::Stretch));
    } else if (!playlists || !playlists->list_loading) {
        content.push(cx::stack({ .modifier = cx::Modifier {}.height(56) },
                               {
                                   mat::text({
                                                 .value = words::no_manual(),
                                                 .role = Role::BodyMedium,
                                                 .color = Some(vui::Color(theme.colors.on_surface_variant)),
                                                 .alignment = Some(vui::TextAlignment::Center),
                                             })
                                       .align_x(Alignment::Center)
                                       .align_y(Alignment::Center),
                               })
                         .align_x(Alignment::Stretch));
    }
    return cx::column({ .modifier = cx::Modifier {}.padding(16), .gap = 8 }, rstd::move(content))
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto sheet_body(Scalar width, LibrarySelectionSnapshot::Ptr state, PlaylistSnapshot::Ptr playlists,
                LibrarySelectionSheetActions actions, cx::State<bool> partial) -> cx::Element {
    const auto theme = mat::current_theme();
    Vec<cx::Element> buttons;
    const bool ready = state->ready && !state->busy;
    if (state->owner == Owner::Playlist) {
        buttons.push(tile(words::apply(), icons::check(), actions.apply, theme, ready));
    } else {
        const auto n = i64(state->count.to_primitive());
        const bool selected = ready && state->count != u32();
        buttons.push(tile(state->all_hidden ? words::unhide(n) : words::hide(n),
                          state->all_hidden ? icons::visibility() : icons::visibility_off(),
                          actions.hide,
                          theme,
                          selected));
        const auto total = state->removals.total();
        const auto count = i64(total.to_primitive());
        auto remove_label = total != u32() && total == state->removals.trash ? words::trash_count(count) : total != u32() && total == state->removals.downloads ? words::download_count(count)
                                                                                                                                                                : words::remove(count);
        buttons.push(tile(rstd::move(remove_label), icons::icon_delete(), mat::ClickAction { [request = actions.remove, serial = state->serial] {
                              request(serial);
                          } },
                          theme,
                          ready && total != u32()));
        buttons.push(tile(words::new_playlist(), icons::playlist_add(), mat::ClickAction { [show = actions.show, partial] {
                              (void)partial.set(false);
                              show(Panel::Create);
                          } },
                          theme,
                          selected,
                          state->panel == Panel::Create));
        buttons.push(tile(words::add_playlist(), icons::playlist_add(), mat::ClickAction { [show = actions.show, partial] {
                              (void)partial.set(false);
                              show(Panel::Add);
                          } },
                          theme,
                          selected && playlists && !playlists->playlists->is_empty(),
                          state->panel == Panel::Add));
    }
    auto side_padding = [] {
        return cx::native(vui::LayoutKind::Leaf).modifier(cx::Modifier {}.width(16)).hit_test_visible(false);
    };
    auto action_bar = cx::scroll_view(cx::row({ .modifier = cx::Modifier {}.height(96) },
                                              {
                                                  side_padding(),
                                                  cx::row({ .gap = 8 }, rstd::move(buttons)),
                                                  side_padding(),
                                              })
                                          .align_y(Alignment::Center),
                                      { .axes = { .horizontal = true, .vertical = false }, .motion = { .enabled = true, .synchronous_drag = true } })
                          .modifier(cx::Modifier {}.size(width, 96));
    if (state->panel == Panel::Actions)
        return action_bar;
    auto divider =
        cx::native(vui::LayoutKind::Leaf)
            .modifier(cx::Modifier {}.size(max(Scalar(1), width - 32), 1).background(theme.colors.outline_variant))
            .align_x(Alignment::Center)
            .hit_test_visible(false);
    return cx::column({ .modifier = cx::Modifier {}.width(width) },
                      {
                          rstd::move(action_bar),
                          rstd::move(divider),
                          state->panel == Panel::Create ? new_playlist(state.clone(), actions, theme)
                                                        : add_playlist(state.clone(), playlists.clone(), actions, theme),
                      })
        .align_x(Alignment::Stretch);
}
}

export [[vui::compose]]
auto library_selection_sheet(Size window, cx::Element body, LibrarySelectionSnapshot::Ptr state,
                             PlaylistSnapshot::Ptr playlists, LibrarySelectionSheetActions actions) -> cx::Element {
    const auto partial = cx::state(false);
    const bool active = state && state->active();
    const bool collapsed = partial.get();
    if (!active && collapsed)
        cx::on_commit([partial](cx::CommittedContext &) {
            return partial.set(false);
        });
    const auto width = max(Scalar(1), window.width >= 752 ? Scalar(640) : window.width);
    return mat::bottom_sheet_scaffold({
        .value = !active     ? Value::Hidden
                 : collapsed ? Value::PartiallyExpanded
                             : Value::Expanded,
        .on_value_change = cx::Action<void(Value)> { [partial](Value value) {
            (void)partial.set(value == Value::PartiallyExpanded);
        } },
        .options = { .max_width = 640,
                     .peek_height = 48,
                     .wide_side_margin = Some(Scalar(56)),
                     .top_margin = 72,
                     .hide_motion = mat::MotionRole::DefaultSpatial },
        .sheet = cx::Content { [width, active, state = rstd::move(state), playlists = rstd::move(playlists), actions, partial] [[vui::compose]] {
            return sheet_body(width, sheet_snapshot(state, active), playlists.clone(), actions, partial);
        } },
        .body = rstd::move(body),
    });
}
}
