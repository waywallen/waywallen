export module waywallen.vui_ui:library.page;
import :icons.slots;
import :images.thumbnails;
import :l10n.library;
import :library.badge_settings;
import :library.card_badges;
import :library.model;
import :library.selection;
import :library.title_scrim;
import :library.view_options;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Index;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using OpenWallpaper = cx::Action<void(LibrarySnapshot::Row)>;
export struct LibraryToolbar {
    Option<cx::Content> sort, actions;
    bool scanning {};
    String scanning_label;
};
export struct LibrarySelectionCardActions {
    vui::state::Value<LibrarySelectionSnapshot::Ptr> state;
    cx::Action<void(LibrarySnapshot::Row, LibraryPickGesture)> pick;
    mat::ClickAction cancel;
};

namespace {
namespace strings = l10n::library;
using BadgeState = vui::state::Value<rstd::sync::Arc<BadgeSettings>>;
using Picks = Rc<const LibrarySelectionCardActions>;

constexpr Scalar toolbar_inset = 16;
constexpr Scalar toolbar_top = 4;
constexpr Scalar toolbar_row = 48;
constexpr Scalar toolbar_gap = 8;
constexpr Scalar search_width = 120;
constexpr Scalar scan_gap = 4;
constexpr Scalar scan_indicator = 4;
constexpr Index prefetch_lines = 2;
constexpr Scalar masonry_cache_extent = 300;

struct CurrentWallpaperOutline {
    using Node = CurrentWallpaperOutline;
    vui::Color color;
    Scalar radius, outset;

    auto eq(const CurrentWallpaperOutline &other) const noexcept -> bool {
        return color == other.color && radius == other.radius && outset == other.outset;
    }
    auto ne(const CurrentWallpaperOutline &other) const noexcept -> bool { return !eq(other); }
    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto draw(vui::ModifierDrawContext &context) -> Result<empty, vui::UiError> {
        if (auto content = context.draw_content(); !content)
            return content;
        if (color.a == 0)
            return Ok(empty {});
        auto &paint = context.paint();
        const auto size = paint.size();
        paint.canvas().border(vui::Shape::rounded_rect(
                                  { -outset, -outset, size.width + 2 * outset, size.height + 2 * outset },
                                  radius + outset),
                              3,
                              color);
        return Ok(empty {});
    }
};

struct SelectionPointer {
    using Node = SelectionPointer;
    LibrarySnapshot::Row row;
    cx::Action<void(LibrarySnapshot::Row, LibraryPickGesture)> pick;

    auto create() const -> cx::ComposeResult<Node> { return Ok(Node { row.clone(), pick }); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state.row = row.clone();
        state.pick = pick;
        return Ok(empty {});
    }
    auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> receiver)
        -> cx::ComposeResult<cx::EffectLease> {
        auto binding = context.session().input().bind_on(context.target(), vui::EventType::PointerUp, rstd::move(receiver), [](Node &state, vui::EventContext &ctx, const vui::RoutedEvent &event) {
            if (event.input.button != vui::PointerButton::Secondary || ctx.default_prevented() || !ctx.hit_within())
                return;
            state.pick(state.row.clone(), LibraryPickGesture::Enter);
            ctx.prevent_default();
            ctx.stop_propagation();
        });
        if (!binding)
            return Err(cx::ComposeError(cx::ComposeStage::Effect));
        return Ok(cx::EffectLease([lease = rstd::move(binding).unwrap()]() mutable {
            lease.disconnect();
        }));
    }
};

struct SelectionEscape {
    using Node = SelectionEscape;
    mat::ClickAction cancel;
    bool enabled;
    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> receiver)
        -> cx::ComposeResult<cx::EffectLease> {
        auto binding = context.session().input().bind_on(context.target(), vui::EventType::KeyDown, rstd::move(receiver), [](Node &state, vui::EventContext &ctx, const vui::RoutedEvent &event) {
            if (!state.enabled || event.input.key != vui::Key::Escape || ctx.default_prevented())
                return;
            state.cancel();
            ctx.prevent_default();
            ctx.stop_propagation();
        },
                                                         vui::RoutePhase::Bubble);
        if (!binding)
            return Err(cx::ComposeError(cx::ComposeStage::Effect));
        return Ok(cx::EffectLease([lease = rstd::move(binding).unwrap()]() mutable {
            lease.disconnect();
        }));
    }
};

auto selection_badge(const mat::Theme &theme) -> cx::Element {
    auto icon = icons::render(icons::check(), 20, theme.colors.on_primary)
                    .style(NodeStyleBuilder {}.horizontal(Alignment::Center).vertical(Alignment::Center).build());
    auto core = cx::Stack { rstd::move(icon) }.style(NodeStyleBuilder {}.width(26).height(26).radius(13).horizontal(Alignment::Center).vertical(Alignment::Center).background(theme.colors.primary).build());
    auto badge = cx::Stack { rstd::move(core) }.style(NodeStyleBuilder {}.width(32).height(32).radius(16).background(theme.colors.primary_container).build());
    return cx::Column { cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.height(8).build()),
                        cx::Row { cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(8).build()), rstd::move(badge) } }
        .style(NodeStyleBuilder {}.horizontal(Alignment::Start).vertical(Alignment::Start).hit_test_visible(false).build());
}

auto label(ref<str> text, const mat::Theme &theme, mat::TypographyRole role, bool secondary,
           Index max_lines = 0) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.max_lines = max_lines;
    format.overflow = vui::TextOverflow::Ellipsis;
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(text)
        .format(format)
        .color(secondary ? theme.colors.on_surface_variant : theme.colors.on_surface)
        .style(NodeStyleBuilder {}.hit_test_visible(false).build());
}

[[vui::compose]]
auto wallpaper_card(LibrarySnapshot::Row row, Rc<const OpenWallpaper> open,
                    ThumbnailStore *images, Scalar aspect, Scalar spacing,
                    Option<Scalar> fixed_width, bool masonry, ThumbnailViewport viewport, cx::State<String> current,
                    BadgeState badge_state, Picks picks, LibrarySelectionSnapshot::Ptr selection) -> cx::Element {
    const auto theme = mat::current_theme();
    auto title = row->name.is_empty() ? strings::untitled() : row->name.clone();
    const bool is_current = current.get().as_str() == row->id.as_str();
    const bool retained = selection->selected(row->id.as_str());
    const auto radius = rstd::cmp::min(retained ? theme.shapes.large.radii.top_left : theme.shapes.extra_small.radii.top_left, spacing);
    const auto badges = cx::read(badge_state);
    auto labels = badges->labels_for(row->tags.as_slice(), row->content_rating.as_str(), row->wp_type.as_str(), row->width, row->height);
    return cx::with_constraints(
        cx::Key { "wallpaper-card-content"_str },
        [row = rstd::move(row), theme, images, title = rstd::move(title), open, picks, retained, selecting = selection->active(), aspect, spacing, fixed_width, radius, is_current, masonry, viewport, current, labels = rstd::move(labels)](
            cx::CompositionContext &,
            vui::LayoutConstraints limits) -> cx::Element {
            const auto cell = limits.max_width.unwrap_or(limits.min_width);
            const auto item_width = fixed_width ? *fixed_width : cell;
            return with_thumbnail(images, row->preview_request, ThumbnailContent { [row = row.clone(), title = title.clone(), theme, open, picks, retained, selecting, aspect, spacing, radius, is_current, masonry, current, cell, item_width, labels = labels.clone()](auto frame) -> cx::Element {
                                      auto ratio = aspect;
                                      if (masonry) {
                                          if (row->width != u32() && row->height != u32())
                                              ratio = Scalar(row->width.to_primitive()) / Scalar(row->height.to_primitive());
                                          else if (frame.intrinsic_width() != u32() && frame.intrinsic_height() != u32())
                                              ratio = Scalar(frame.intrinsic_width().to_primitive()) / Scalar(frame.intrinsic_height().to_primitive());
                                      }
                                      const auto height = item_width / ratio;
                                      const Size outer { rstd::cmp::min(cell, item_width), masonry ? rstd::cmp::max(Scalar(64), height) : height };
                                      const Size size { rstd::cmp::max(Scalar(1), outer.width - (retained ? radius : 0)),
                                                        rstd::cmp::max(Scalar(1), outer.height - (retained ? radius : 0)) };
                                      auto preview = (frame.frame || frame.resident.valid()) ? thumbnail_artwork(rstd::move(frame), vui::ImageFit::Cover)
                                                                                                   .style(NodeStyleBuilder {}.width(size.width).height(size.height).hit_test_visible(false).build())
                                                                                             : cx::Element {};
                                      auto format = theme.typography.get(mat::TypographyRole::TitleSmall).format();
                                      format.alignment = vui::TextAlignment::Center;
                                      format.max_lines = 2;
                                      format.overflow = vui::TextOverflow::Ellipsis;
                                      format.wrap = vui::TextWrap::WordOrCharacter;
                                      auto caption = cx::text(title.as_str()).format(format).color({ 1, 1, 1, 1 }).style(NodeStyleBuilder {}.width(rstd::cmp::max(Scalar(0), size.width - 16)).horizontal(Alignment::Center).hit_test_visible(false).build());
                                      auto scrim = cx::Column { rstd::move(caption),
                                                                cx::Stack {}.style(NodeStyleBuilder {}.height(6).hit_test_visible(false).build()) }
                                                       .style(NodeStyleBuilder {}.width(size.width).vertical(Alignment::End).hit_test_visible(false).build())
                                                       .behavior(WallpaperTitleScrim {});
                                      auto face =
                                          cx::Stack { rstd::move(preview),
                                                      wallpaper_badges(
                                                          strings::messages(),
                                                          size,
                                                          *row,
                                                          labels.as_slice(),
                                                          theme),
                                                      rstd::move(scrim) }
                                              .style(NodeStyleBuilder {}
                                                         .width(size.width)
                                                         .height(size.height)
                                                         .clip({ true, { 0, 0, size.width, size.height }, radius })
                                                         .background(theme.colors.surface_container_highest)
                                                         .hit_test_visible(false)
                                                         .build());
                                      if (retained)
                                          face = cx::Stack { rstd::move(face).style(NodeStyleBuilder {}.width(size.width).height(size.height).horizontal(Alignment::Center).vertical(Alignment::Center).clip({ true, { 0, 0, size.width, size.height }, radius }).background(theme.colors.surface_container_highest).build()),
                                                             selection_badge(theme) }
                                                     .style(NodeStyleBuilder {}.width(outer.width).height(outer.height).radius(radius).background(theme.colors.primary_container).hit_test_visible(false).build());
                                      if (open || picks) {
                                          constexpr vui::Color clear { 0, 0, 0, 0 };
                                          auto semantics = vui::Button::default_semantics();
                                          semantics.label = title.clone();
                                          face = cx::button(rstd::move(face), [row = row.clone(), open, current, picks, selecting](cx::ActionContext &, const vui::ClickEvent &event) {
                                              if (picks) {
                                                  const auto how = event.input.modifiers.shift     ? LibraryPickGesture::Range
                                                                   : event.input.modifiers.control ? LibraryPickGesture::Toggle
                                                                                                   : LibraryPickGesture::Primary;
                                                  picks->pick(row.clone(), how);
                                                  if (selecting || how != LibraryPickGesture::Primary)
                                                      return;
                                              }
                                              if (!open)
                                                  return;
                                              (void)current.set(row->id.clone());
                                              (*open.get())(row.clone());
                                          },
                                                            { .normal = clear, .pressed = clear, .focused = clear });
                                          if (picks) {
                                              face = rstd::move(face).behavior(SelectionPointer { row.clone(), picks->pick });
                                              face = cx::on_long_press(rstd::move(face), [row = row.clone(), pick = picks->pick] {
                                                  pick(row.clone(), LibraryPickGesture::Enter);
                                              });
                                          }
                                          face = cx::with_semantics(rstd::move(face), rstd::move(semantics));
                                      }
                                      auto framed = cx::Stack { rstd::move(face) }
                                                        .style(NodeStyleBuilder {}.width(outer.width).height(outer.height).horizontal(Alignment::Center).hit_self(false).build())
                                                        .behavior(CurrentWallpaperOutline { is_current && !selecting ? theme.colors.primary : vui::Color { 0, 0, 0, 0 },
                                                                                            radius,
                                                                                            rstd::cmp::min(Scalar(4), spacing / 2) });
                                      return cx::Stack { rstd::move(framed) }
                                          .style(NodeStyleBuilder {}.width(cell).height(outer.height).hit_self(false).build());
                                  } },
                                  Some(ThumbnailViewport(viewport)));
        });
}

[[vui::compose]]
auto observe_end(cx::LazyState scroll, Size viewport, Index expected, bool enabled, bool masonry,
                 cx::Action<void()> more) -> cx::Element {
    if (!enabled)
        return {};
    const auto layout = cx::snapshot(scroll.layout_info_value().unwrap());
    const auto at_end = [expected, viewport, masonry](const cx::LazyLayoutInfo &info) {
        if (info.item_count != expected || info.viewport_size != viewport ||
            info.distance_to_shortest_lane_end.is_some() != masonry)
            return false;
        if (masonry)
            return *info.distance_to_shortest_lane_end <= masonry_cache_extent;
        return info.near_end(prefetch_lines);
    };
    if (at_end(layout.value())) {
        cx::on_commit([scroll, more, at_end](cx::CommittedContext &) -> cx::ComposeResult<empty> {
            if (const auto current = scroll.current_layout_info(); current && at_end(*current))
                more();
            return Ok(empty {});
        });
    }
    return {};
}

[[vui::compose]]
auto wallpaper_gallery(Size viewport, LibrarySnapshot::Ptr data, cx::LazyState scroll,
                       cx::Action<void()> more, Rc<const OpenWallpaper> open,
                       ThumbnailStore *images, LibraryViewOptions options,
                       cx::State<String> current, BadgeState badges, Picks picks,
                       LibrarySelectionSnapshot::Ptr selection) -> cx::Element {
    const auto size = data->rows.len();
    cx::require(size <= usize(~Index {}), "Too many wallpapers for the viewport"_str);
    const auto count = Index(size.to_primitive());
    const auto masonry = options.layout == LibraryLayout::Masonry;
    const auto fixed = !masonry && options.sizing == LibraryGridSizing::Fixed;
    const auto cell_size = Scalar(options.item_size.to_primitive());
    const auto spacing = Scalar(options.spacing.to_primitive());
    const auto aspect = library_grid_aspect(options.ratio);
    const auto cells = cx::GridCells::adaptive(cell_size);
    const auto margin = spacing / 2;
    const auto fixed_width = fixed ? Some(Scalar(cell_size)) : None<Scalar>();
    cx::LazyContent items;
    cx::require(items.items(
        count,
        [data = data.clone(), open, images, aspect, spacing, scroll, fixed_width, masonry, current, badges, picks, selection = selection.clone()] [[vui::compose]] (Index index) -> cx::Element {
            auto row = data->rows[usize(index)].clone();
            return wallpaper_card(rstd::move(row), open, images, aspect, spacing, fixed_width, masonry, ThumbnailViewport { scroll, index }, current, badges, picks, selection.clone());
        },
        [data = data.clone()](Index index) -> cx::LazyItemInfo {
            const auto &row = *data->rows[usize(index)];
            const auto dimensions = (vui::Serial(row.width.to_primitive()) << 32) | row.height.to_primitive();
            return { .key = Some(cx::Key { row.id.as_str() }), .content_type = Some(cx::Key { "wallpaper-card"_str }), .measurement_revision = Some(vui::Serial(dimensions)) };
        }));
    const auto viewport_ref = cx::node();
    const auto reserve = !selection->active() ? margin : selection->panel == LibrarySelectionPanel::Actions ? Scalar(160)
                                                                                                            : Scalar(360);
    const cx::LazyOptions layout_options {
        .state = scroll,
        .padding = { margin, margin, margin, reserve },
        .spacing = spacing,
        .cross_spacing = spacing,
        .estimated_extent = cell_size / aspect,
        .overscan = masonry ? Index(0) : Index(2),
        .max_materialized = 256,
        .retained_slots_per_type = 4,
        .cache_window = masonry ? Some(cx::LazyCacheWindow { .ahead = masonry_cache_extent,
                                                             .behind = masonry_cache_extent })
                                : None<cx::LazyCacheWindow>(),
        .masonry_estimate_aspect_ratio = masonry ? Some(Scalar(aspect)) : None<Scalar>()
    };
    auto grid = (masonry ? cx::lazy_vertical_masonry_grid(cells, layout_options, rstd::move(items))
                         : cx::lazy_vertical_grid(cells, layout_options, rstd::move(items)))
                    .reference(viewport_ref)
                    .style(NodeStyleBuilder {}.width(viewport.width).height(viewport.height).build());
    return cx::Stack {
        mat::interactive_scrollbar({
            .viewport = rstd::move(grid),
            .scroll = viewport_ref,
        }),
        observe_end(scroll,
                    viewport,
                    count,
                    data->has_more && !data->loading && data->error.is_empty(),
                    masonry,
                    more),
    }
        .style(NodeStyleBuilder {}
                   .width(viewport.width)
                   .height(viewport.height)
                   .hit_self(false)
                   .build());
}

[[vui::compose]]
auto library_status(const LibrarySnapshot::Ptr &data, bool filtered, Size size,
                    cx::Action<void()> refresh) -> cx::Element {
    const auto theme = mat::current_theme();
    const bool failed = data && !data->error.is_empty();
    const bool loading = !data || data->loading || (!data->loaded && !failed);
    Vec<cx::Element> content;
    if (loading) {
        content.push(mat::circular_progress_indicator(
                         { .extent = Some(Scalar(24)), .label = strings::loading_wallpapers() })
                         .style(NodeStyleBuilder {}.horizontal(Alignment::Center).build()));
    } else if (failed) {
        content.push(label(data->error.as_str(), theme, mat::TypographyRole::BodyLarge, true, 3));
        content.push(mat::button({
            .label = strings::retry(),
            .on_click = refresh,
            .variant = mat::ButtonVariant::Text,
        }));
    } else {
        const auto message = data && data->filtered ? strings::no_filter_results()
                             : filtered             ? strings::no_search_results()
                                                    : strings::no_wallpapers();
        content.push(label(message.as_str(), theme, mat::TypographyRole::BodyLarge, true, 2));
    }
    auto parts = cx::column(rstd::move(content));
    return cx::Stack { rstd::move(parts).style(NodeStyleBuilder {}
                                                   .gap(8)
                                                   .max_width(480)
                                                   .horizontal(Alignment::Center)
                                                   .vertical(Alignment::Center)
                                                   .build()) }
        .style(NodeStyleBuilder {}.width(size.width).height(size.height).hit_self(false).build());
}
} // namespace

export [[vui::compose]]
auto library_page(Size size, vui::state::Value<LibrarySnapshot::Ptr> source,
                  cx::Action<void(ref<str>)> search, cx::Action<void()> more,
                  cx::Action<void()> refresh, Rc<const OpenWallpaper> open,
                  BadgeState badges, ThumbnailStore *images = nullptr, LibraryViewOptions options = {},
                  Option<cx::Action<void(ref<str>)>> search_edited = {},
                  LibraryToolbar toolbar = {}, Option<LibrarySelectionCardActions> selection = {}) -> cx::Element {
    const auto bar_height = toolbar_top + toolbar_row + (toolbar.scanning ? scan_gap + scan_indicator : 0);
    if (size.width <= 2 * toolbar_inset || size.height <= bar_height)
        return {};
    const auto observed = cx::snapshot(source);
    const auto &data = observed.value();
    auto selection_state = selection ? cx::read(selection->state) : LibrarySelectionSnapshot::Ptr::make();
    auto picks = selection ? rstd::rc::make_rc<LibrarySelectionCardActions>(rstd::move(selection).unwrap()).to_const()
                           : Picks {};
    options = normalize_library_view(options);
    auto scroll = cx::remember_saveable_lazy_state(cx::Key { "wallpaper-scroll"_str });
    auto filter_revision = cx::state(data ? data->filter_revision : u64());
    auto current = cx::state(String {});
    const bool query_changed =
        data && filter_revision.get() != data->filter_revision;
    if (query_changed) {
        cx::on_commit([filter_revision, next = data->filter_revision, scroll](
                          cx::CommittedContext &) mutable -> cx::ComposeResult<empty> {
            (void)scroll.request_scroll_to_item(0);
            return filter_revision.set(next);
        });
    }
    const auto edit = cx::remember_ref<vui::TextEdit>([data = data.clone()] {
        return vui::TextEdit::create(data ? data->search_text.as_str() : ""_str).unwrap();
    });
    const auto model = cx::require(edit.get());
    if (search_edited) {
        const auto snapshot = cx::snapshot(model->value());
        auto previous = cx::state(String::make(snapshot.value().text.text()));
        if (!snapshot.value().composing &&
            previous.get().as_str() != snapshot.value().text.text()) {
            cx::on_commit([previous, publish = *search_edited, query = String::make(snapshot.value().text.text())](
                              cx::CommittedContext &) -> cx::ComposeResult<empty> {
                publish(query.as_str());
                return previous.set(query.clone());
            });
        }
    }
    const bool is_filtered = data && !data->search_text.is_empty();
    const auto toolbar_width = size.width - 2 * toolbar_inset;
    const auto gaps = toolbar_gap * (bool(toolbar.sort) + bool(toolbar.actions));
    const auto chip_space = rstd::cmp::max(Scalar(0), toolbar_width - gaps - (toolbar.actions ? toolbar_row : 0));
    const auto field_width = rstd::cmp::min(search_width, toolbar.sort ? chip_space / 2 : chip_space);
    auto field =
        mat::search_chip({
                             .query = model->clone(),
                             .placeholder = strings::search_placeholder(),
                             .semantic_label = strings::search_wallpapers(),
                             .on_clear = Some(mat::ClickAction { [search] {
                                 search(""_str);
                             } }),
                         })
            .style(NodeStyleBuilder {}.width(field_width).vertical(Alignment::Center).build());
    const auto spacer = [](Scalar w, Scalar h) {
        return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(w).height(h).hit_test_visible(false).build());
    };
    Vec<cx::Element> entries;
    entries.push(spacer(toolbar_inset, 0));
    if (toolbar.sort) {
        entries.push(cx::Stack { toolbar.sort->compose(cx::Key { "wallpaper-sort"_str }) }
                         .style(NodeStyleBuilder {}.max_width(chip_space - field_width).vertical(Alignment::Center).hit_self(false).build()));
        entries.push(spacer(toolbar_gap, 0));
    }
    entries.push(rstd::move(field));
    if (toolbar.actions) {
        entries.push(spacer(toolbar_gap, 0));
        entries.push(cx::Stack { toolbar.actions->compose(cx::Key { "wallpaper-toolbar-actions"_str }) }
                         .style(NodeStyleBuilder {}.hit_self(false).build())
                         .weight(1));
    } else {
        entries.push(spacer(0, 0).weight(1));
    }
    entries.push(spacer(toolbar_inset, 0));
    auto header = cx::elements({ spacer(0, toolbar_top), cx::row(rstd::move(entries)).style(NodeStyleBuilder {}.width(size.width).height(toolbar_row).hit_self(false).build()) });
    if (toolbar.scanning) {
        header.push(spacer(0, scan_gap));
        auto progress = mat::linear_progress_indicator({ .extent = Some(Scalar(size.width - 2 * toolbar_inset)),
                                                         .thickness = Some(Scalar(scan_indicator)),
                                                         .label = rstd::move(toolbar.scanning_label) });
        header.push(rstd::move(progress).style(NodeStyleBuilder {}.height(scan_indicator).width(size.width - 2 * toolbar_inset).horizontal(Alignment::Center).build()));
    }
    const auto body_height = size.height - bar_height;
    const bool has_rows = data && !data->rows.is_empty();
    auto gallery = has_rows
                       ? wallpaper_gallery({ size.width, body_height }, data.clone(), scroll, more, open, images, options, current, badges, picks, selection_state.clone())
                       : library_status(data, is_filtered, { size.width, body_height }, refresh);
    cx::Element retry;
    if (has_rows && !data->error.is_empty()) {
        const auto bottom = !selection_state->active()                                 ? Scalar(16)
                            : selection_state->panel == LibrarySelectionPanel::Actions ? Scalar(160)
                                                                                       : Scalar(360);
        retry = cx::Column { mat::button({ .label = strings::retry(), .on_click = refresh }),
                             spacer(0, bottom) }
                    .style(NodeStyleBuilder {}
                               .horizontal(Alignment::Center)
                               .vertical(Alignment::End)
                               .hit_self(false)
                               .build());
    }
    cx::Element selected;
    if (picks && selection_state->active()) {
        const auto theme = mat::current_theme();
        auto style = mat::button_style(theme, mat::ButtonVariant::Elevated);
        style.container = theme.colors.primary_container;
        style.content = theme.colors.on_primary_container;
        auto close = mat::button({
            .label = rstd::format("{}", selection_state->count),
            .on_click = picks->cancel,
            .variant = mat::ButtonVariant::Elevated,
            .style = Some(style),
            .leading = Some(icons::slot(icons::close())),
        });
        selected = cx::Column { spacer(0, 12), cx::Row { spacer(16, 0), rstd::move(close) } }
                       .style(NodeStyleBuilder {}.horizontal(Alignment::Start).vertical(Alignment::Start).hit_self(false).build());
    }
    auto body = cx::Stack { rstd::move(gallery), rstd::move(retry), rstd::move(selected) }
                    .style(NodeStyleBuilder {}.width(size.width).height(body_height).hit_self(false).build());
    if (picks)
        body = rstd::move(body).behavior(SelectionEscape { picks->cancel, selection_state->active() });
    return cx::Column { cx::column(rstd::move(header)).hit_self(false), rstd::move(body) }
        .style(NodeStyleBuilder {}.width(size.width).height(size.height).hit_self(false).build());
}
} // namespace waywallen::vui_ui

export template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::LibraryToolbar>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::LibraryToolbar> {
    auto clone() const -> waywallen::vui_ui::LibraryToolbar {
        const auto &toolbar = this->self();
        return { toolbar.sort ? Some(vui::compose::Content(*toolbar.sort)) : None<vui::compose::Content>(),
                 toolbar.actions ? Some(vui::compose::Content(*toolbar.actions)) : None<vui::compose::Content>(),
                 toolbar.scanning,
                 toolbar.scanning_label.clone() };
    }
};
