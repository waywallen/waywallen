export module waywallen.vui_ui:discover.detail_page;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :desktop.external_link;
import :discover.acquisition_view;
import :discover.detail_feed;
import :discover.detail_info;
import :discover.model;
import :images.thumbnails;
import :l10n.discover;
import :l10n.library;
import :l10n.remote;
import :library.detail_chrome;
import :library.detail_info;
import :icons.slots;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct DiscoverDetailLabels {
    vui::state::Value<PluginTranslations::Ptr> translations;
    vui::state::Value<RendererPluginsSnapshot::Ptr> renderers;
    vui::state::Value<DiscoverSnapshot::Ptr> browser;
};

export struct DiscoverDetailActions {
    cx::Action<void()> close;
    cx::Action<void(DiscoverArtist::Ptr)> open_artist;
    cx::Action<void(ref<str>)> open_link;
    rstd::rc::Rc<const AcquisitionActions> acquisition;
    rstd::rc::Rc<const mat::ClickAction> open_info;
    rstd::rc::Rc<const DiscoverDetailLabels> labels;
};

namespace {
namespace labels = l10n::library;
namespace remote = l10n::remote;

constexpr Scalar inset = 16;
constexpr Scalar preview_height = 200;

auto detail_text(ref<str> value, const mat::Theme &theme, mat::TypographyRole role,
                 bool secondary = false, vui::Index lines = 0) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    format.max_lines = lines;
    if (lines)
        format.overflow = vui::TextOverflow::Ellipsis;
    return cx::text(value).format(format).color(secondary ? theme.colors.on_surface_variant
                                                          : theme.colors.on_surface);
}

auto open_action(cx::Action<void(ref<str>)> launch, String url) -> mat::ClickAction {
    return mat::ClickAction { [launch, url = rstd::move(url)] {
        launch(url.as_str());
    } };
}

[[vui::compose]]
auto profile_avatar(DiscoverArtist::Ptr artist, ThumbnailStore *images, Scalar scale,
                    Scalar edge) -> cx::Element {
    const auto theme = mat::current_theme();
    auto image = thumbnail(images,
                           artist->avatar_url.as_str(),
                           {},
                           edge * scale,
                           {},
                           vui::ImageFit::Cover,
                           Some(Size { edge, edge }),
                           artist->avatar_headers.as_slice());
    return cx::Stack { rstd::move(image) }.style(
        NodeStyleBuilder {}
            .width(edge)
            .height(edge)
            .vertical(Alignment::Center)
            .background(theme.colors.surface_container_highest)
            .clip({ true, { 0, 0, edge, edge }, edge * .5 })
            .hit_test_visible(false)
            .build());
}

[[vui::compose]]
auto author_row(DiscoverArtist::Ptr artist, ThumbnailStore *images, Scalar scale,
                const DiscoverDetailActions &actions) -> cx::Element {
    if (artist->name.is_empty())
        return {};
    const bool show_works = !artist->id.is_empty();
    const bool show_web = is_external_web_url(artist->url.as_str());
    const auto theme = mat::current_theme();
    Vec<cx::Element> items;
    if (!artist->avatar_url.is_empty())
        items.push(profile_avatar(artist.clone(), images, scale, 32));
    items.push(detail_text(l10n::discover::by_author(artist->name.as_str()).as_str(), theme, mat::TypographyRole::BodyMedium, true).style(NodeStyleBuilder {}.vertical(Alignment::Center).build()).weight(1));
    auto row = cx::row(rstd::move(items))
                   .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).gap(8).build());
    if (!show_works && !show_web)
        return row;
    auto click = show_works ? mat::ClickAction { [artist = artist.clone(), open = actions.open_artist] {
        open(artist.clone());
    } }
                            : open_action(actions.open_link, artist->url.clone());
    auto semantics = vui::Button::default_semantics();
    semantics.role = vui::SemanticsRole::Link;
    semantics.label = artist->name.clone();
    constexpr vui::Color clear { 0, 0, 0, 0 };
    auto link = cx::with_semantics(cx::button(rstd::move(row), [click] {
                                       click();
                                   },
                                              { .normal = clear, .pressed = clear, .focused = clear }),
                                   rstd::move(semantics));
    return cx::with_pointer_cursors(rstd::move(link), { .hover = Some(vui::CursorShape::PointingHand) });
}

[[vui::compose]]
auto detail_surface(Size size, DiscoverDetail::Ptr detail, ThumbnailStore *images, Scalar scale,
                    const DiscoverDetailActions &actions) -> cx::Element {
    const auto &row = **detail->row;
    const auto theme = mat::current_theme();
    const auto inner = max(Scalar(1), size.width - inset * 2);
    auto preview = thumbnail(images, row.preview_request, {}, vui::ImageFit::Contain, Some(Size { inner, preview_height }));
    auto title = row.title.is_empty() ? labels::untitled() : row.title.clone();
    auto body = cx::elements({
        cx::Stack { rstd::move(preview) }.style(
            NodeStyleBuilder {}
                .width(inner)
                .height(preview_height)
                .clip({ true, { 0, 0, inner, preview_height }, theme.shapes.extra_small.radii.top_left })
                .build()),
        detail_text(title.as_str(), theme, mat::TypographyRole::TitleLarge, false, 2),
    });

    Vec<mat::ButtonGroupItem> items;
    if (is_external_web_url(detail->web_url.as_str()))
        items.push(detail_action("web"_str, icons::web(), labels::detail_web(), open_action(actions.open_link, detail->web_url.clone())));
    if (actions.open_info)
        items.push(detail_action("info"_str, icons::info(), labels::info_action(), *actions.open_info));
    items.push(detail_action("close"_str, icons::close(), labels::browse_close(), actions.close));
    const auto translations = actions.labels ? cx::read(actions.labels->translations)
                                             : PluginTranslations::Ptr::make();
    const auto locale = cx::current_locale().message_locale;
    const auto type = actions.labels
                          ? cx::read(actions.labels->renderers)
                                ->type_label(row.wp_type.as_str(), *translations, locale.as_str())
                          : detail_type_label(row.wp_type.as_str());
    body.push(cx::Row {
        detail_text(type.as_str(), theme, mat::TypographyRole::LabelLarge, true, 1)
            .style(NodeStyleBuilder {}.min_width(0).vertical(Alignment::Center).build())
            .weight(1),
        detail_action_bar(rstd::move(items)),
    }
                  .gap(8));
    if (detail->author)
        body.push(author_row((*detail->author).clone(), images, scale, actions));

    Vec<cx::Element> captions, values;
    auto metadata = [&](String caption, String value) {
        captions.push(detail_text(caption.as_str(), theme, mat::TypographyRole::LabelMedium, true, 1)
                          .style(NodeStyleBuilder {}.height(20).build()));
        values.push(detail_text(value.as_str(), theme, mat::TypographyRole::BodyMedium, false, 1)
                        .style(NodeStyleBuilder {}.height(20).build()));
    };
    if (detail->detail_width != u32() && detail->detail_height != u32())
        metadata(remote::resolution(), rstd::format("{}×{}", detail->detail_width, detail->detail_height));
    if (auto reported = remote_size_label(detail->size.as_str(), l10n::remote::messages());
        !reported.is_empty())
        metadata(remote::info_size(), rstd::move(reported));
    if (!captions.is_empty())
        body.push(cx::Row { cx::column(rstd::move(captions)).gap(4),
                            cx::column(rstd::move(values)).gap(4).weight(1) }
                      .gap(12));
    if (!detail->fields.is_empty())
        body.push(remote_detail_fields(detail.clone(), translations.clone(), actions.open_link));
    if (!detail->tags.is_empty()) {
        const auto source =
            actions.labels ? cx::read(actions.labels->browser)->find_source(row.source_id.as_str())
                           : None<DiscoverSnapshot::Source>();
        Vec<cx::Element> tags;
        for (const auto &tag : detail->tags)
            tags.push(detail_tag(remote_tag_label(source, tag.as_str(), *translations, locale.as_str()).as_str(), theme));
        body.push(cx::flow_row(rstd::move(tags), { .column_spacing = 6, .row_spacing = 6 }));
    }
    if (detail->loading || !detail->description.is_empty()) {
        auto description = detail->loading ? l10n::discover::detail_loading() : detail->description.clone();
        body.push(cx::Column {
            mat::list_item_divider(),
            detail_text(remote::info_description().as_str(), theme, mat::TypographyRole::LabelLarge, true),
            detail_text(description.as_str(), theme, mat::TypographyRole::BodyMedium),
        }
                      .gap(4));
    }
    auto content = cx::Column {
        cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.height(4).hit_test_visible(false).build()),
        cx::column(rstd::move(body)).style(NodeStyleBuilder {}.width(inner).horizontal(Alignment::Center).gap(12).build()),
        cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.height(8).hit_test_visible(false).build()),
    }
                       .style(NodeStyleBuilder {}.width(size.width).build());
    const bool actionable =
        actions.acquisition &&
        actions.acquisition->source->acquisition != AcquisitionCapability::None &&
        actions.acquisition->source->id == row.source_id;
    const auto scroll_ref = cx::node();
    auto scroll = cx::scroll_view(rstd::move(content), { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } })
                      .reference(scroll_ref)
                      .style(NodeStyleBuilder {}.width(size.width).vertical(Alignment::Stretch).build());
    auto surface = NodeStyleBuilder {}.height(size.height).width(size.width).build();
    auto scroll_region = mat::interactive_scrollbar({
        .viewport = rstd::move(scroll),
        .scroll = scroll_ref,
    });
    if (!actionable)
        return cx::Column { rstd::move(scroll_region).weight(1) }.style(surface);
    return cx::Column {
        rstd::move(scroll_region).weight(1),
        acquisition_view(size.width, (*detail->row).clone(), actions.acquisition),
    }
        .style(surface);
}
} // namespace

export [[vui::compose]]
auto discover_detail_content(DiscoverDetail::Ptr detail, ThumbnailStore *images, Scalar scale,
                             const DiscoverDetailActions &actions) -> cx::Element {
    if (!detail || !detail->row)
        return {};
    const auto source = cx::group(cx::Key { (*detail->row)->source_id.as_str() });
    const auto item = cx::group(cx::Key { (*detail->row)->id.as_str() });
    return cx::with_constraints(cx::Key { "discover-detail-viewport"_str },
                                [detail = detail.clone(), images, scale, actions](cx::CompositionContext &, vui::LayoutConstraints limits) {
                                    const Size viewport { limits.max_width.unwrap_or(limits.min_width),
                                                          limits.max_height.unwrap_or(limits.min_height) };
                                    if (viewport.width <= 0 || viewport.height <= 0)
                                        return cx::Element {};
                                    return detail_surface(viewport, detail.clone(), images, scale, actions);
                                })
        .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).vertical(Alignment::Stretch).build());
}

export [[vui::compose]]
auto discover_artist_heading(ref<str> source, DiscoverArtist::Ptr artist, ThumbnailStore *images,
                             Scalar scale, cx::Action<void(ref<str>)> open_link) -> cx::Element {
    if (!artist)
        return {};
    const auto theme = mat::current_theme();
    auto content = cx::elements({});
    if (!artist->avatar_url.is_empty())
        content.push(profile_avatar(artist.clone(), images, scale, 56));
    auto labels = cx::elements({ detail_text(artist->name.as_str(), theme, mat::TypographyRole::HeadlineSmall) });
    if (!source.is_empty())
        labels.push(detail_text(source, theme, mat::TypographyRole::BodyMedium, true));
    content.push(cx::column(rstd::move(labels))
                     .style(NodeStyleBuilder {}.min_width(0).vertical(Alignment::Center).gap(4).build())
                     .weight(1));
    if (is_external_web_url(artist->url.as_str())) {
        auto web_caption = l10n::library::detail_web();
        auto web_button = mat::icon_button({
            .label = web_caption.clone(),
            .on_click = open_action(open_link, artist->url.clone()),
            .content = icons::slot(icons::open_in_new()),
        });
        content.push(mat::tooltip_box(
                         {
                             .anchor = rstd::move(web_button),
                             .content = mat::TooltipContent { [caption = rstd::move(web_caption)](
                                                                  const mat::TooltipScope &) {
                                 return mat::plain_tooltip({ .label = caption.clone() });
                             } },
                         })
                         .style(NodeStyleBuilder {}.vertical(Alignment::Center).build()));
    }
    return cx::row(rstd::move(content)).style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).padding(16).gap(16).build());
}
} // namespace waywallen::vui_ui
