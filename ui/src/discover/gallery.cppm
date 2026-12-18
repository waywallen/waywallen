export module waywallen.vui_ui:discover.gallery;
import :discover.acquisition;
import :discover.model;
import :discover.tweak_state;
import :images.thumbnails;
import :l10n.discover;
import :library.title_scrim;
import :library.view_options;
import :ui.pagination;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::sync::Arc;
using vui::Alignment;
using vui::Index;
using vui::LayoutArrangeContext;
using vui::LayoutConstraints;
using vui::LayoutMeasureContext;
using vui::Scalar;
using vui::Size;
using vui::UiError;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
using OpenRemote = cx::Action<void(DiscoverSnapshot::Row)>;
namespace tr = l10n::discover;

constexpr Scalar cache_window = 300;
constexpr Scalar badge_gap = 4;

struct GalleryLayout {
    Scalar item_size, spacing, aspect;
    bool masonry, fixed;

    explicit GalleryLayout(LibraryViewOptions options)
        : item_size(options.item_size.to_primitive()), spacing(options.spacing.to_primitive()),
          aspect(library_grid_aspect(options.ratio)), masonry(options.layout == LibraryLayout::Masonry),
          fixed(!masonry && options.sizing == LibraryGridSizing::Fixed) {}

    auto card_size(Scalar cell, const DiscoverRow &row, const ThumbnailPresentation &preview) const -> Size {
        auto ratio = aspect;
        if (masonry) {
            if (row.width != u32() && row.height != u32())
                ratio = Scalar(row.width.to_primitive()) / Scalar(row.height.to_primitive());
            else if (preview.intrinsic_width() != u32() && preview.intrinsic_height() != u32())
                ratio = Scalar(preview.intrinsic_width().to_primitive()) / Scalar(preview.intrinsic_height().to_primitive());
        }
        const auto width = fixed ? min(item_size, cell) : cell;
        auto height = width / ratio;
        return { width, masonry ? max(Scalar(64), height) : height };
    }
};

auto row_identity(const DiscoverRow &row) -> String {
    return rstd::format("{}:{}{}", row.source_id.len(), row.source_id.as_str(), row.id.as_str());
}
} // namespace

struct [[pmacro::derive("rstd::PartialEq")]] RemoteCurrentOutline {
    using Node = RemoteCurrentOutline;
    vui::Color color;
    Scalar radius, outset;

    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto draw(vui::ModifierDrawContext &context) -> Result<empty, UiError> {
        if (auto result = context.draw_content(); !result)
            return result;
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
template <class T>
auto prepare_layout(const T &layout, cx::PrepareContext &context, Option<vui::UiId> previous, vui::NodeStyle style)
    -> cx::ComposeResult<vui::UiNodeRef> {
    const auto node = previous ? context.edit().existing(*previous) : context.edit().create(vui::LayoutKind::Custom, style);
    context.style(node, style);
    context.edit().layout(node, layout);
    return Ok(node);
}

struct MarkerLayout {
    Size size;
    bool acquisition;

    auto measure(LayoutMeasureContext &context, LayoutConstraints) -> Result<Size, UiError> {
        Scalar reserved = 10;
        if (acquisition) {
            auto pill = context.measure_child(usize(), { Some(max(Scalar(0), size.width - 12)), Some(size.height) });
            if (!pill)
                return Err(pill.unwrap_err());
            reserved = pill->width + 15;
        }
        if (const auto index = usize(acquisition ? 1 : 0); index < context.child_count()) {
            auto strip = context.measure_child(index, { Some(max(Scalar(0), size.width - reserved)), Some(size.height) });
            if (!strip)
                return Err(strip.unwrap_err());
        }
        return Ok(size);
    }
    auto arrange(LayoutArrangeContext &context, Size) -> Result<empty, UiError> {
        Scalar edge = 5;
        if (acquisition) {
            auto pill = context.desired_child(usize());
            if (!pill)
                return Err(pill.unwrap_err());
            if (auto placed = context.place_child(usize(), { { size.width - pill->width - 6, 6, pill->width, pill->height }, *pill, {} });
                !placed)
                return placed;
            edge = pill->width + 10;
        }
        if (const auto index = usize(acquisition ? 1 : 0); index < context.child_count()) {
            auto strip = context.desired_child(index);
            if (!strip)
                return Err(strip.unwrap_err());
            return context.place_child(index, { { size.width - edge - strip->width, 5, strip->width, strip->height }, *strip, {} });
        }
        return Ok(empty {});
    }
    auto prepare(cx::PrepareContext &context, Option<vui::UiId> previous, vui::NodeStyle style)
        -> cx::ComposeResult<vui::UiNodeRef> { return prepare_layout(*this, context, previous, style); }
};

auto badge_pill(ref<str> value, const mat::Theme &theme, bool acquisition) -> cx::Element {
    const auto height = Scalar(f64(theme.typography.get(mat::TypographyRole::LabelSmall).line_height).ceil().to_primitive()) +
                        (acquisition ? 6 : 2);
    auto text = mat::text({
        .value = String::make(value),
        .role = mat::TypographyRole::LabelSmall,
        .color = Some(vui::Color(acquisition ? theme.colors.on_primary : vui::Color { 1, 1, 1, 1 })),
        .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
        .max_lines = Some(Index(1)),
        .overflow = Some(vui::TextOverflow::Ellipsis),
    });
    const auto color = acquisition ? theme.colors.primary : vui::Color { 0, 0, 0, .26f };
    return cx::intrinsic_inset(rstd::move(text).align_y(Alignment::Center),
                               { .horizontal = acquisition ? Scalar(6) : Scalar(4),
                                 .height = Some(Scalar(height)),
                                 .ceil_content_width = true })
        .modifier(cx::Modifier {}.background(color, acquisition ? height / 2 : 4))
        .hit_test_visible(false);
}

auto badges_on_card(Size size, slice<String> labels, ref<str> acquisition, const mat::Theme &theme) -> cx::Element {
    const bool acquired = !acquisition.is_empty();
    if (!acquired && labels.is_empty())
        return {};
    Vec<cx::Element> markers;
    if (acquired)
        markers.push(badge_pill(acquisition, theme, true));
    if (!labels.is_empty()) {
        Vec<cx::Element> strip;
        for (const auto &label : labels)
            strip.push(badge_pill(label.as_str(), theme, false));
        markers.push(cx::trailing_clip_row(rstd::move(strip), badge_gap).hit_test_visible(false));
    }
    return cx::element(MarkerLayout { size, acquired }, { .style = { .hit_test_visible = false } }, rstd::move(markers));
}

[[vui::compose]] auto acquisition_badge(const DiscoverSource &source, const DiscoverRow &row,
                                        const AcquisitionSnapshot::Ptr &state) -> String {
    const auto current = state ? state->find(row.source_id.as_str(), row.id.as_str()) : nullptr;
    if (source.acquisition == AcquisitionCapability::Download && (current && current->installed ? *current->installed : row.downloaded))
        return tr::card_downloaded();
    if (source.acquisition == AcquisitionCapability::Subscription && current && current->has_subscription_badge())
        return tr::card_subscribed();
    return {};
}

struct RemoteCard {
    DiscoverSnapshot::Row row;
    GalleryLayout layout;
    OpenRemote open;
    Vec<String> labels;
    String title, acquisition;
    bool current;
};

auto card_title(ref<str> title, Scalar width) -> cx::Element {
    auto caption = mat::text({
        .value = String::make(title),
        .role = mat::TypographyRole::TitleSmall,
        .color = Some(vui::Color { 1, 1, 1, 1 }),
        .modifier = cx::Modifier {}.width(max(Scalar(0), width - 16)).then(cx::clear_and_set_semantics()),
        .alignment = Some(vui::TextAlignment::Center),
        .max_lines = Some(Index(2)),
        .overflow = Some(vui::TextOverflow::Ellipsis),
        .wrap = Some(vui::TextWrap::Word),
    });
    return cx::column(
               { .modifier = cx::Modifier {}
                                 .width(width)
                                 .then(WallpaperTitleScrim { .opacity = .65f })
                                 .padding(vui::Insets { 0, 0, 0, 6 }),
                 .horizontal = Some(Alignment::Center),
                 .hit_test_visible = false },
               { rstd::move(caption) })
        .align_y(Alignment::End);
}

auto card_content(const RemoteCard &card, Scalar lane, ThumbnailPresentation preview,
                  const mat::Theme &theme) -> cx::Element {
    const auto size = card.layout.card_size(lane, *card.row, preview);
    const auto radius = min(theme.shapes.extra_small.radii.top_left, card.layout.spacing);
    auto surface = cx::Modifier {}.size(size).clip(radius);
    if (!card.row->preview_url.is_empty() && !preview.frame && !preview.bound)
        surface = rstd::move(surface).background(theme.colors.surface_container_highest);
    auto image = (preview.frame || preview.resident.valid())
                     ? thumbnail_artwork(rstd::move(preview), vui::ImageFit::Cover)
                           .modifier(cx::Modifier {}.size(size))
                           .hit_test_visible(false)
                     : cx::Element {};
    auto face = cx::stack({ .modifier = rstd::move(surface), .hit_test_visible = false }, {
                                                                                              rstd::move(image),
                                                                                              card_title(card.title.as_str(), size.width),
                                                                                              badges_on_card(size, card.labels.as_slice(), card.acquisition.as_str(), theme),
                                                                                          });
    auto semantics = vui::Button::default_semantics();
    semantics.label = card.title.clone();
    // The badges drawn over the preview are hidden from the semantics tree; read them as the value.
    semantics.value = card.acquisition.clone();
    for (const auto &label : card.labels) {
        if (label.is_empty())
            continue;
        if (!semantics.value.is_empty())
            semantics.value.push_str(", "_str);
        semantics.value.push_str(label.as_str());
    }
    constexpr vui::Color clear { 0, 0, 0, 0 };
    auto button = cx::button(rstd::move(face), [row = card.row.clone(), open = card.open] {
        open(row.clone());
    },
                             { .normal = clear, .pressed = clear, .focused = clear });
    button = cx::with_semantics(rstd::move(button), rstd::move(semantics));
    button = cx::with_pointer_cursors(rstd::move(button), { .hover = Some(vui::CursorShape::PointingHand) });
    auto outline = RemoteCurrentOutline {
        card.current ? theme.colors.primary : clear,
        radius,
        min(Scalar(4), card.layout.spacing / 2)
    };
    return cx::stack({ .modifier = cx::Modifier {}.size(lane, size.height), .hit_self = false },
                     [&](cx::StackScope &cell) {
                         auto modifier = cell.align(Alignment::Center, Alignment::Start).size(size).then(outline);
                         cell.add(cx::stack({ .modifier = rstd::move(modifier), .hit_self = false }, { rstd::move(button) }));
                     });
}

[[vui::compose]]
auto remote_card(DiscoverSnapshot::Row row, ThumbnailStore *images, GalleryLayout layout, OpenRemote open,
                 bool current, ThumbnailViewport viewport, Vec<String> labels, String acquisition) -> cx::Element {
    auto title = row->title.is_empty() ? tr::untitled() : row->title.clone();
    auto card = rstd::rc::make_rc<RemoteCard>(RemoteCard {
                                                  rstd::move(row),
                                                  layout,
                                                  open,
                                                  rstd::move(labels),
                                                  rstd::move(title),
                                                  rstd::move(acquisition),
                                                  current })
                    .to_const();
    return cx::with_constraints(
        cx::Key { "discover-card-content"_str },
        [card, images, viewport](cx::CompositionContext &, LayoutConstraints constraints) -> cx::Element {
            const auto lane = constraints.max_width.unwrap_or(constraints.min_width);
            auto content = ThumbnailContent { [card, lane] [[vui::compose]] (ThumbnailPresentation preview) {
                return card_content(*card, lane, rstd::move(preview), mat::current_theme());
            } };
            return with_thumbnail(images, card->row->preview_request, content, Some(ThumbnailViewport(viewport)));
        });
}

} // namespace

export [[vui::compose]]
auto discover_gallery(Size size, DiscoverSnapshot::Ptr data, cx::LazyState scroll, ThumbnailStore *store,
                      [[maybe_unused]] Scalar scale, cx::Action<void()> more, OpenRemote open,
                      AcquisitionSnapshot::Ptr installations, LibraryViewOptions options,
                      Arc<DiscoverTweakState> badges, const Option<DiscoverSnapshot::Row> &selected) -> cx::Element {
    if (!data || data->rows.is_empty() || size.width <= 0 || size.height <= 0)
        return {};
    cx::require(data->rows.len() <= usize(~Index {}), "Too many Discover cards for the viewport"_str);
    const GalleryLayout layout(normalize_library_view(options));
    const auto count = Index(data->rows.len().to_primitive());
    cx::LazyContent items;
    cx::require(items.items(count, [data = data.clone(), store, layout, open, scroll, installations = rstd::move(installations), selected = selected ? Some((*selected).clone()) : None<DiscoverSnapshot::Row>(), badges = rstd::move(badges)] [[vui::compose]] (Index index) -> cx::Element {
        const auto &row = data->rows[usize(index)];
        const auto source = data->find_source(row->source_id.as_str());
        const bool current = selected && (*selected)->source_id == row->source_id && (*selected)->id == row->id;
        return remote_card(row.clone(), store, layout, open, current, ThumbnailViewport { scroll, index }, source && badges ? badges->visible_badges(**source, *row) : Vec<String> {}, source ? acquisition_badge(**source, *row, installations) : String {});
    },
                            [data = data.clone()](Index index) -> cx::LazyItemInfo {
                                const auto &row = *data->rows[usize(index)];
                                const auto key = row_identity(row);
                                const auto dimensions = (vui::Serial(row.width.to_primitive()) << 32) | row.height.to_primitive();
                                return { .key = Some(cx::Key { key.as_str() }), .content_type = Some(cx::Key { "discover-card"_str }), .measurement_revision = Some(vui::Serial(dimensions)) };
                            }));
    const auto viewport = cx::node();
    const auto margin = layout.spacing / 2;
    const auto cells = cx::GridCells::adaptive(layout.item_size);
    const cx::LazyOptions grid_options { .state = scroll,
                                         .padding = { margin, margin, margin, margin },
                                         .spacing = layout.spacing,
                                         .cross_spacing = layout.spacing,
                                         .estimated_extent = layout.item_size / layout.aspect,
                                         .overscan = 0,
                                         .max_materialized = 256,
                                         .retained_slots_per_type = 4,
                                         .cache_window = Some(cx::LazyCacheWindow { .ahead = cache_window, .behind = cache_window }),
                                         .masonry_estimate_aspect_ratio = layout.masonry ? Some(Scalar(layout.aspect)) : None<Scalar>(),
                                         .reference = viewport };
    auto grid = layout.masonry ? cx::lazy_vertical_masonry_grid(cells, grid_options, rstd::move(items))
                               : cx::lazy_vertical_grid(cells, grid_options, rstd::move(items));
    if (data->has_more && !data->loading && data->error.is_empty())
        observe_page_end(scroll,
                         { .item_count = count, .viewport = Some(size), .masonry_ahead = layout.masonry ? Some(Scalar(cache_window)) : None<Scalar>() },
                         more);
    return mat::interactive_scrollbar({
        .viewport = rstd::move(grid),
        .scroll = viewport,
        .modifier = cx::Modifier {}.size(size),
    });
}
} // namespace waywallen::vui_ui
