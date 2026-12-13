export module waywallen.vui_ui:window.now_playing;
import :icons.slots;
import :images.thumbnails;
import :library.model;
import :library.title_scrim;
import :presentation.now_playing;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::Index;
using vui::NodeStyleBuilder;
using vui::Scalar;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct NowPlayingInputs {
    vui::state::Value<NowPlayingSnapshot::Ptr> snapshot;
    ThumbnailStore *images;
    cx::Action<void(LibrarySnapshot::Row)> open;
};

namespace {
struct WallpaperWheel {
    using Node = WallpaperWheel;
    mat::CarouselState carousel;

    auto create() const -> cx::ComposeResult<Node> { return Ok(*this); }
    auto update(Node &state, cx::BehaviorContext &) const -> cx::ComposeResult<empty> {
        state = *this;
        return Ok(empty {});
    }
    auto attach(cx::BehaviorContext &context, rstd::rc::Weak<Node> receiver)
        -> cx::ComposeResult<cx::EffectLease> {
        auto binding = context.session().input().bind_on(context.target(), vui::EventType::Wheel, rstd::move(receiver), [](Node &state, vui::EventContext &ctx, const vui::RoutedEvent &event) {
            if (ctx.default_prevented() ||
                (event.input.scroll_unit != vui::ScrollUnit::Lines && !event.input.scroll_discrete))
                return;
            const auto delta = ctx.scroll_remaining().y;
            const auto status = state.carousel.status();
            const auto index = status.current_item;
            if (!delta || (delta < 0 ? !index : index + 1 >= status.item_count))
                return;
            if (state.carousel.animate_scroll_to_item(delta < 0 ? index - 1 : index + 1).is_err())
                return;
            ctx.consume_scroll({ 0, delta });
            if (ctx.scroll_remaining() == vui::Point {})
                ctx.prevent_default();
        },
                                                         vui::RoutePhase::Capture);
        if (!binding)
            return Err(cx::ComposeError(cx::ComposeStage::Effect));
        return Ok(cx::EffectLease([lease = rstd::move(binding).unwrap()]() mutable {
            lease.disconnect();
        }));
    }
};

auto caption(const mat::Theme &theme, const NowPlayingSnapshot::Item &item, Scalar width)
    -> cx::Element {
    const auto line = [&](ref<str> text, mat::TypographyRole role, float opacity) {
        auto format = theme.typography.get(role).format();
        format.max_lines = 1;
        format.overflow = vui::TextOverflow::Ellipsis;
        return cx::text(text).format(format).color(vui::Color { 1, 1, 1, 1 }.opacity(opacity)).style(NodeStyleBuilder {}.width(width - 24).horizontal(Alignment::Center).build());
    };
    const auto &row = *item.wallpaper;
    return cx::Column {
        cx::Stack {}.style(NodeStyleBuilder {}.height(28).build()),
        line(row.name.is_empty() ? row.id.as_str() : row.name.as_str(), mat::TypographyRole::LabelLarge, 1),
        item.target_summary.is_empty() ? cx::Element {}
                                       : line(item.target_summary.as_str(), mat::TypographyRole::LabelSmall, .82f),
        cx::Stack {}.style(NodeStyleBuilder {}.height(14).build()),
    }
        .style(NodeStyleBuilder {}.width(width).vertical(Alignment::End).hit_test_visible(false).build())
        .behavior(WallpaperTitleScrim { .opacity = .78f });
}

[[vui::compose]]
auto playing_card(NowPlayingSnapshot::Ptr data, Index index, const NowPlayingInputs &inputs,
                  bool show_caption, vui::Size size, mat::ClickAction show_library) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto &item = data->items[usize(index)];
    const auto &row = *item.wallpaper;
    auto title = row.name.is_empty() ? row.id.clone() : row.name.clone();
    if (!item.target_summary.is_empty())
        title = rstd::format("{} · {}", title, item.target_summary);
    auto placeholder = icons::render(icons::wallpaper(), 24, theme.colors.on_surface_variant)
                           .style(NodeStyleBuilder {}.horizontal(Alignment::Center).vertical(Alignment::Center).build());
    auto preview = thumbnail(inputs.images, row.preview_request, rstd::move(placeholder), vui::ImageFit::Cover, Some(vui::Size(size)));
    auto face = cx::Stack { rstd::move(preview), show_caption ? caption(theme, item, size.width) : cx::Element {} }
                    .style(NodeStyleBuilder {}.width(size.width).height(size.height).background(theme.colors.surface_container_highest).hit_test_visible(false).build());
    auto semantics = vui::Button::default_semantics();
    semantics.label = title.clone();
    constexpr vui::Color clear { 0, 0, 0, 0 };
    auto button = cx::button(rstd::move(face),
                             [show_library, open = inputs.open, wallpaper = item.wallpaper.clone()] {
                                 show_library();
                                 open(wallpaper.clone());
                             },
                             { .normal = clear, .pressed = clear, .focused = clear });
    auto link = cx::with_pointer_cursors(cx::with_semantics(rstd::move(button), rstd::move(semantics)),
                                         { .hover = Some(vui::CursorShape::PointingHand) });
    return mat::tooltip_box({
        .anchor = rstd::move(link),
        .content = [title = rstd::move(title)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = title.clone() });
        },
    });
}

[[vui::compose]]
auto position_indicator(mat::CarouselState state, Index count) -> cx::Element {
    const auto current = rstd::cmp::min(cx::read(state.status_value()).current_item, count - 1);
    const auto theme = mat::current_theme();
    Vec<cx::Element> dots;
    const auto visible = rstd::cmp::min(count, Index(9));
    const auto first = rstd::cmp::min(current > 4 ? current - 4 : Index(0), count - visible);
    for (auto i = first; i < first + visible; ++i) {
        const bool active = i == current;
        dots.push(cx::native(vui::LayoutKind::Leaf)
                      .style(NodeStyleBuilder {}.width(6).height(active ? 14 : 6).radius(3).background(active ? theme.colors.primary : theme.colors.outline_variant).build()));
    }
    return cx::column(rstd::move(dots))
        .style(NodeStyleBuilder {}.gap(4).horizontal(Alignment::End).vertical(Alignment::Center).hit_test_visible(false).build())
        .modifier(cx::Modifier {}.padding(vui::Insets { .right = 8 }));
}
} // namespace

export [[vui::compose]]
auto now_playing_carousel(NowPlayingSnapshot::Ptr data, const NowPlayingInputs &inputs,
                          bool expanded, mat::ClickAction show_library) -> cx::Element {
    const auto count = Index(data->items.len().to_primitive());
    if (!count)
        return {};
    const auto state = cx::remember([] {
        return mat::CarouselState {};
    });
    const vui::Size card = expanded ? vui::Size { 176, 120 } : vui::Size { 72, 72 };
    constexpr Scalar spacing = 6;
    constexpr Scalar preview_height = 32;
    const auto previews = rstd::cmp::min(count - 1, expanded ? Index(1) : Index(2));
    const auto height = card.height + previews * (preview_height + spacing);
    auto carousel = mat::carousel({
                                      .state = state,
                                      .item_count = count,
                                      .options = {
                                          .variant = expanded ? mat::CarouselVariant::Hero : mat::CarouselVariant::CenteredHero,
                                          .orientation = mat::CarouselOrientation::Vertical,
                                          .height = height,
                                          .preferred_item_size = card.height,
                                          .item_spacing = spacing,
                                          .min_small_item_size = preview_height,
                                          .max_small_item_size = preview_height,
                                          .user_scroll_enabled = count > 1,
                                          .shape = Some(mat::ShapeSpec::rounded(preview_height / 2)),
                                          .snap = mat::CarouselSnap::SingleAdvance,
                                      },
                                      .key = [data = data.clone()](Index index) {
                                          return cx::Key { data->items[usize(index)].wallpaper->id.as_str() };
                                      },
                                      .item = [data = data.clone(), inputs, expanded, state, card, show_library] [[vui::compose]] (Index index) {
                                          const bool current = expanded && cx::read(state.status_value()).current_item == index;
                                          return playing_card(data.clone(), index, inputs, current, card, show_library);
                                      },
                                  })
                        .style(NodeStyleBuilder {}.width(card.width).height(height).horizontal(Alignment::Center).build());
    return cx::Stack { rstd::move(carousel),
                       expanded && count > 1 ? position_indicator(state, count) : cx::Element {} }
        .style(NodeStyleBuilder {}.height(height).horizontal(Alignment::Stretch).hit_self(false).build())
        .behavior(WallpaperWheel { state });
}
} // namespace waywallen::vui_ui
