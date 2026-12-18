module waywallen.vui_ui;
import :library.page;
import :icons.slots;
import :images.thumbnails;
import :l10n.library;
import :library.badge_settings;
import :library.card_badges;
import :library.model;
import :library.selection;
import :library.title_scrim;
import :library.view_options;
import :ui.pagination;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Index;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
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
constexpr Scalar masonry_cache_extent = 300;
} // namespace

struct [[pmacro::derive("rstd::PartialEq")]] CurrentWallpaperOutline {
    using Node = CurrentWallpaperOutline;
    vui::Color color;
    Scalar radius, outset;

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

namespace {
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
                    .align_x(Alignment::Center)
                    .align_y(Alignment::Center);
    auto core = cx::stack({ .modifier = cx::Modifier {}.size(26, 26).background(theme.colors.primary, 13) },
                          { rstd::move(icon) })
                    .align_x(Alignment::Center)
                    .align_y(Alignment::Center);
    return cx::stack({ .modifier = cx::Modifier {}.padding(vui::Insets { 8, 8, 0, 0 }).size(32, 32).background(theme.colors.primary_container, 16),
                       .hit_test_visible = false },
                     { rstd::move(core) })
        .align_x(Alignment::Start)
        .align_y(Alignment::Start);
}

struct CardLayout {
    Scalar aspect, spacing;
    Option<Scalar> fixed_width;
    bool masonry;

    auto size(Scalar cell, const WallpaperRecord &row, const ThumbnailPresentation &frame) const -> Size {
        auto ratio = aspect;
        if (masonry) {
            if (row.width != u32() && row.height != u32())
                ratio = Scalar(row.width.to_primitive()) / Scalar(row.height.to_primitive());
            else if (frame.intrinsic_width() != u32() && frame.intrinsic_height() != u32())
                ratio = Scalar(frame.intrinsic_width().to_primitive()) / Scalar(frame.intrinsic_height().to_primitive());
        }
        const auto width = fixed_width ? *fixed_width : cell;
        const auto height = width / ratio;
        return { rstd::cmp::min(cell, width), masonry ? rstd::cmp::max(Scalar(64), height) : height };
    }
};

struct WallpaperCard {
    LibrarySnapshot::Row row;
    CardLayout layout;
    String title;
    Vec<String> labels;
    Rc<const OpenWallpaper> open;
    Picks picks;
    cx::State<String> current;
    bool is_current, selecting, selected;
};

[[vui::compose]]
auto wallpaper_card_model(LibrarySnapshot::Row row, CardLayout layout, Rc<const OpenWallpaper> open,
                          Picks picks, cx::State<String> current, BadgeState badge_state,
                          const LibrarySelectionSnapshot &selection) -> Rc<const WallpaperCard> {
    const auto badges = cx::read(badge_state);
    auto labels = badges->labels_for(row->tags.as_slice(), row->content_rating.as_str(), row->wp_type.as_str(), row->width, row->height);
    auto title = row->name.is_empty() ? strings::untitled() : row->name.clone();
    const bool is_current = current.get().as_str() == row->id.as_str();
    const bool selected = selection.selected(row->id.as_str());
    return rstd::rc::make_rc<WallpaperCard>(WallpaperCard {
                                                rstd::move(row),
                                                layout,
                                                rstd::move(title),
                                                rstd::move(labels),
                                                open,
                                                picks,
                                                current,
                                                is_current,
                                                selection.active(),
                                                selected,
                                            })
        .to_const();
}

auto card_title(const WallpaperCard &card, Scalar width) -> cx::Element {
    auto modifier = cx::Modifier {}.width(rstd::cmp::max(Scalar(0), width - 16));
    if (card.open || card.picks)
        modifier = rstd::move(modifier).then(cx::clear_and_set_semantics());
    auto caption = mat::text({
        .value = card.title.clone(),
        .role = mat::TypographyRole::TitleSmall,
        .color = Some(vui::Color { 1, 1, 1, 1 }),
        .modifier = rstd::move(modifier),
        .alignment = Some(vui::TextAlignment::Center),
        .max_lines = Some(Index(2)),
        .overflow = Some(vui::TextOverflow::Ellipsis),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
    return cx::column(
               { .modifier = cx::Modifier {}.width(width).then(WallpaperTitleScrim {}).padding(vui::Insets { 0, 0, 0, 6 }),
                 .horizontal = Some(Alignment::Center),
                 .hit_test_visible = false },
               { rstd::move(caption) })
        .align_y(Alignment::End);
}

// The badges and markers on a card are drawn over the preview and hidden from the
// semantics tree, so screen readers get them as the card's value instead.
auto card_state(const WallpaperCard &card, const strings::Messages &words) -> String {
    String state;
    const auto add = [&state](ref<str> part) {
        if (part.is_empty())
            return;
        if (!state.is_empty())
            state.push_str(", "_str);
        state.push_str(part);
    };
    if (card.is_current)
        add(words.current_wallpaper().as_str());
    for (const auto &label : card.labels)
        add(label.as_str());
    if (card.row->update_available)
        add(words.info_update_available().as_str());
    if (card.row->hidden)
        add(words.card_hidden().as_str());
    return state;
}

auto card_actions(const WallpaperCard &card, cx::Element face, const strings::Messages &words) -> cx::Element {
    if (!card.open && !card.picks)
        return face;
    constexpr vui::Color clear { 0, 0, 0, 0 };
    auto semantics = vui::Button::default_semantics();
    semantics.label = card.title.clone();
    semantics.value = card_state(card, words);
    if (card.selecting)
        semantics.selected = Some(bool(card.selected));
    auto click = [row = card.row.clone(), open = card.open, current = card.current, picks = card.picks, selecting = card.selecting](cx::ActionContext &, const vui::ClickEvent &event) {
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
    };
    auto button = cx::button(rstd::move(face), rstd::move(click), { .normal = clear, .pressed = clear, .focused = clear });
    if (card.picks) {
        button = rstd::move(button).behavior(SelectionPointer { card.row.clone(), card.picks->pick });
        button = cx::on_long_press(rstd::move(button), [row = card.row.clone(), pick = card.picks->pick] {
            pick(row.clone(), LibraryPickGesture::Enter);
        });
    }
    return cx::with_semantics(rstd::move(button), rstd::move(semantics));
}

auto wallpaper_face(const WallpaperCard &card, Scalar cell, ThumbnailPresentation frame,
                    const mat::Theme &theme, const strings::Messages &words) -> cx::Element {
    const auto outer = card.layout.size(cell, *card.row, frame);
    const auto shape = card.selected ? theme.shapes.large : theme.shapes.extra_small;
    const auto radius = rstd::cmp::min(shape.radii.top_left, card.layout.spacing);
    const auto inset = card.selected ? radius : 0;
    const Size size { rstd::cmp::max(Scalar(1), outer.width - inset), rstd::cmp::max(Scalar(1), outer.height - inset) };
    auto preview = (frame.frame || frame.resident.valid())
                       ? thumbnail_artwork(rstd::move(frame), vui::ImageFit::Cover)
                             .modifier(cx::Modifier {}.size(size))
                             .hit_test_visible(false)
                       : cx::Element {};
    auto face = cx::stack(
        { .modifier = cx::Modifier {}.size(size).clip(radius).background(theme.colors.surface_container_highest),
          .hit_test_visible = false },
        { rstd::move(preview),
          wallpaper_badges(words, size, *card.row, card.labels.as_slice(), theme),
          card_title(card, size.width) });
    if (card.selected) {
        face = cx::stack(
            { .modifier = cx::Modifier {}.size(outer).background(theme.colors.primary_container, radius),
              .hit_test_visible = false },
            { rstd::move(face).align_x(Alignment::Center).align_y(Alignment::Center), selection_badge(theme) });
    }
    auto outline = CurrentWallpaperOutline {
        card.is_current && !card.selecting ? theme.colors.primary : vui::Color { 0, 0, 0, 0 },
        radius,
        rstd::cmp::min(Scalar(4), card.layout.spacing / 2),
    };
    auto framed = cx::stack({ .modifier = cx::Modifier {}.size(outer).then(outline), .hit_self = false },
                            { card_actions(card, rstd::move(face), words) })
                      .align_x(Alignment::Center);
    return cx::stack({ .modifier = cx::Modifier {}.size(cell, outer.height), .hit_self = false },
                     { rstd::move(framed) });
}

[[vui::compose]]
auto wallpaper_card(Rc<const WallpaperCard> card, ThumbnailStore *images, ThumbnailViewport viewport) -> cx::Element {
    return cx::with_constraints(
        cx::Key { "wallpaper-card-content"_str },
        [card, images, viewport](cx::CompositionContext &, vui::LayoutConstraints limits) {
            const auto cell = limits.max_width.unwrap_or(limits.min_width);
            auto content = ThumbnailContent { [card, cell] [[vui::compose]] (ThumbnailPresentation frame) {
                return wallpaper_face(*card, cell, rstd::move(frame), mat::current_theme(), strings::messages());
            } };
            return with_thumbnail(images, card->row->preview_request, content, Some(ThumbnailViewport(viewport)));
        });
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
    const CardLayout layout { aspect, spacing, fixed_width, masonry };
    cx::LazyContent items;
    cx::require(items.items(
        count,
        [data = data.clone(), open, images, layout, scroll, current, badges, picks, selection = selection.clone()] [[vui::compose]] (Index index) {
            auto card = wallpaper_card_model(data->rows[usize(index)].clone(), layout, open, picks, current, badges, *selection);
            return wallpaper_card(rstd::move(card), images, ThumbnailViewport { scroll, index });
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
        .masonry_estimate_aspect_ratio = masonry ? Some(Scalar(aspect)) : None<Scalar>(),
        .reference = viewport_ref,
    };
    auto grid = masonry ? cx::lazy_vertical_masonry_grid(cells, layout_options, rstd::move(items))
                        : cx::lazy_vertical_grid(cells, layout_options, rstd::move(items));
    if (data->has_more && !data->loading && data->error.is_empty())
        observe_page_end(scroll,
                         { .item_count = count, .viewport = Some(viewport), .masonry_ahead = masonry ? Some(Scalar(masonry_cache_extent)) : None<Scalar>() },
                         more);
    return mat::interactive_scrollbar({
        .viewport = rstd::move(grid),
        .scroll = viewport_ref,
        .modifier = cx::Modifier {}.size(viewport),
    });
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
                         .align_x(Alignment::Center));
    } else {
        auto message = failed                   ? data->error.clone()
                       : data && data->filtered ? strings::no_filter_results()
                       : filtered               ? strings::no_search_results()
                                                : strings::no_wallpapers();
        content.push(mat::text({
            .value = rstd::move(message),
            .role = mat::TypographyRole::BodyLarge,
            .color = Some(vui::Color(theme.colors.on_surface_variant)),
            .max_lines = Some(Index(failed ? 3 : 2)),
            .overflow = Some(vui::TextOverflow::Ellipsis),
            .wrap = Some(vui::TextWrap::WordOrCharacter),
        }));
        if (failed)
            content.push(mat::button({
                .label = strings::retry(),
                .on_click = refresh,
                .variant = mat::ButtonVariant::Text,
            }));
    }
    return cx::stack({ .modifier = cx::Modifier {}.size(size), .hit_self = false }, [&](cx::StackScope &box) {
        box.add(cx::column({ .modifier = box.align(Alignment::Center, Alignment::Center), .gap = 8 },
                           rstd::move(content))
                    .max_width(480));
    });
}
} // namespace

auto library_page(Size size, vui::state::Value<LibrarySnapshot::Ptr> source,
                  cx::Action<void(ref<str>)> search, cx::Action<void()> more,
                  cx::Action<void()> refresh, Rc<const OpenWallpaper> open,
                  BadgeState badges, ThumbnailStore *images, LibraryViewOptions options,
                  Option<cx::Action<void(ref<str>)>> search_edited,
                  LibraryToolbar toolbar, Option<LibrarySelectionCardActions> selection) -> cx::Element {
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
            .width(field_width);
    auto controls = cx::row(
        { .modifier = cx::Modifier {}.size(size.width, toolbar_row).padding(vui::Insets { toolbar_inset, 0, toolbar_inset, 0 }),
          .gap = toolbar_gap,
          .vertical = Some(Alignment::Center),
          .hit_self = false },
        [&](cx::RowScope &row) {
            if (toolbar.sort) {
                row.add(cx::stack({ .hit_self = false },
                                  { toolbar.sort->compose(cx::Key { "wallpaper-sort"_str }) })
                            .max_width(chip_space - field_width));
            }
            row.add(rstd::move(field));
            if (toolbar.actions) {
                row.add(cx::stack({ .modifier = row.weight(1), .hit_self = false },
                                  { toolbar.actions->compose(cx::Key { "wallpaper-toolbar-actions"_str }) }));
            }
        });
    auto header = cx::column(
        { .modifier = cx::Modifier {}.padding(vui::Insets { 0, toolbar_top, 0, 0 }),
          .gap = scan_gap,
          .hit_self = false },
        [&](cx::ColumnScope &column) {
            column.add(rstd::move(controls));
            if (toolbar.scanning) {
                auto progress = mat::linear_progress_indicator({
                    .extent = Some(Scalar(toolbar_width)),
                    .thickness = Some(Scalar(scan_indicator)),
                    .label = rstd::move(toolbar.scanning_label),
                });
                column.add(rstd::move(progress).modifier(column.align(Alignment::Center).size(toolbar_width, scan_indicator)));
            }
        });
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
        retry = cx::column({ .modifier = cx::Modifier {}.padding(vui::Insets { 0, 0, 0, bottom }), .hit_self = false },
                           { mat::button({ .label = strings::retry(), .on_click = refresh }) })
                    .align_x(Alignment::Center)
                    .align_y(Alignment::End);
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
        // The button shows only the count; give it a name that says what pressing it does.
        close = rstd::move(close).modifier(cx::Modifier {}.then(cx::semantics({
            .label = Some(strings::selection_clear()),
            .value = Some(rstd::format("{}", selection_state->count)),
        })));
        selected = cx::stack({ .modifier = cx::Modifier {}.padding(vui::Insets { 16, 12, 0, 0 }), .hit_self = false },
                             { rstd::move(close) })
                       .align_x(Alignment::Start)
                       .align_y(Alignment::Start);
    }
    auto modifier = cx::Modifier {}.size(size.width, body_height);
    if (picks)
        modifier = rstd::move(modifier).then(SelectionEscape { picks->cancel, selection_state->active() });
    auto body = cx::stack({ .modifier = rstd::move(modifier), .hit_self = false },
                          { rstd::move(gallery), rstd::move(retry), rstd::move(selected) });
    return cx::column({ .modifier = cx::Modifier {}.size(size), .hit_self = false },
                      { rstd::move(header), rstd::move(body) });
}
} // namespace waywallen::vui_ui
