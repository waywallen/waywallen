module waywallen.vui_ui;
import :discover.detail_page;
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
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace labels = l10n::library;
namespace remote = l10n::remote;

constexpr Scalar inset = 16;
constexpr Scalar preview_height = 200;

auto detail_text(ref<str> value, const mat::Theme &theme, mat::TypographyRole role,
                 bool secondary = false, vui::Index lines = 0, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = String::make(value),
        .role = role,
        .color = Some(vui::Color(secondary ? theme.colors.on_surface_variant : theme.colors.on_surface)),
        .modifier = rstd::move(modifier),
        .max_lines = Some(lines),
        .overflow = lines ? Some(vui::TextOverflow::Ellipsis) : None<vui::TextOverflow>(),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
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
    return cx::stack(
        { .modifier = cx::Modifier {}.size(edge, edge).clip(edge * .5).background(theme.colors.surface_container_highest),
          .hit_test_visible = false },
        { rstd::move(image) });
}

[[vui::compose]]
auto author_row(DiscoverArtist::Ptr artist, ThumbnailStore *images, Scalar scale,
                const DiscoverDetailActions &actions) -> cx::Element {
    if (artist->name.is_empty())
        return {};
    const bool show_works = !artist->id.is_empty();
    const bool show_web = is_external_web_url(artist->url.as_str());
    const auto theme = mat::current_theme();
    auto row = cx::row({ .gap = 8, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &items) {
                   if (!artist->avatar_url.is_empty())
                       items.add(profile_avatar(artist.clone(), images, scale, 32));
                   auto modifier = items.weight(1);
                   if (show_works || show_web)
                       modifier = rstd::move(modifier).then(cx::clear_and_set_semantics());
                   items.add(detail_text(l10n::discover::by_author(artist->name.as_str()).as_str(),
                                         theme,
                                         mat::TypographyRole::BodyMedium,
                                         true,
                                         0,
                                         rstd::move(modifier)));
               }).align_x(Alignment::Stretch);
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
        cx::stack({ .modifier = cx::Modifier {}.size(inner, preview_height).clip(theme.shapes.extra_small.radii.top_left) },
                  { rstd::move(preview) }),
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
    body.push(cx::row({ .gap = 8 }, [&](cx::RowScope &line) {
        line.add(detail_text(type.as_str(), theme, mat::TypographyRole::LabelLarge, true, 1, line.weight(1).then(line.align(Alignment::Center))));
        line.add(detail_action_bar(rstd::move(items)));
    }));
    if (detail->author)
        body.push(author_row((*detail->author).clone(), images, scale, actions));

    Vec<cx::Element> captions, values;
    auto metadata = [&](String caption, String value) {
        auto height = cx::Modifier {}.height(20);
        captions.push(detail_text(caption.as_str(), theme, mat::TypographyRole::LabelMedium, true, 1, height));
        values.push(detail_text(value.as_str(), theme, mat::TypographyRole::BodyMedium, false, 1, height));
    };
    if (detail->detail_width != u32() && detail->detail_height != u32())
        metadata(remote::resolution(), rstd::format("{}×{}", detail->detail_width, detail->detail_height));
    if (auto reported = remote_size_label(detail->size.as_str(), l10n::remote::messages());
        !reported.is_empty())
        metadata(remote::info_size(), rstd::move(reported));
    if (!captions.is_empty())
        body.push(cx::row({ .gap = 12 }, [&](cx::RowScope &line) {
            line.add(cx::column({ .gap = 4 }, rstd::move(captions)));
            line.add(cx::column({ .modifier = line.weight(1), .gap = 4 }, rstd::move(values)));
        }));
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
        body.push(cx::column({ .gap = 4 }, {
                                               mat::list_item_divider(),
                                               detail_text(remote::info_description().as_str(), theme, mat::TypographyRole::LabelLarge, true),
                                               detail_text(description.as_str(), theme, mat::TypographyRole::BodyMedium),
                                           }));
    }
    auto content = cx::column(
        { .modifier = cx::Modifier {}.width(size.width).padding(vui::Insets { 0, 4, 0, 8 }),
          .horizontal = Some(Alignment::Center) },
        { cx::column({ .modifier = cx::Modifier {}.width(inner), .gap = 12 }, rstd::move(body)) });
    const bool actionable =
        actions.acquisition &&
        actions.acquisition->source->acquisition != AcquisitionCapability::None &&
        actions.acquisition->source->id == row.source_id;
    const auto scroll_ref = cx::node();
    auto scroll = cx::scroll_view(rstd::move(content), { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } })
                      .reference(scroll_ref)
                      .align_y(Alignment::Stretch);
    return cx::column({ .modifier = cx::Modifier {}.size(size) }, [&](cx::ColumnScope &surface) {
        surface.add(mat::interactive_scrollbar({
            .viewport = rstd::move(scroll),
            .scroll = scroll_ref,
            .modifier = surface.weight(1).width(size.width),
        }));
        if (actionable)
            surface.add(acquisition_view(size.width, (*detail->row).clone(), actions.acquisition));
    });
}
} // namespace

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
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

auto discover_artist_heading(ref<str> source, DiscoverArtist::Ptr artist, ThumbnailStore *images,
                             Scalar scale, cx::Action<void(ref<str>)> open_link) -> cx::Element {
    if (!artist)
        return {};
    const auto theme = mat::current_theme();
    return cx::row({ .modifier = cx::Modifier {}.padding(16), .gap = 16, .vertical = Some(Alignment::Center) },
                   [&](cx::RowScope &row) {
                       if (!artist->avatar_url.is_empty())
                           row.add(profile_avatar(artist.clone(), images, scale, 56));
                       auto labels = cx::elements({ detail_text(artist->name.as_str(), theme, mat::TypographyRole::HeadlineSmall) });
                       if (!source.is_empty())
                           labels.push(detail_text(source, theme, mat::TypographyRole::BodyMedium, true));
                       row.add(cx::column({ .modifier = row.weight(1), .gap = 4 }, rstd::move(labels)));
                       if (is_external_web_url(artist->url.as_str())) {
                           row.add(mat::icon_button({
                               .label = l10n::library::detail_web(),
                               .on_click = open_action(open_link, artist->url.clone()),
                               .tooltip = mat::label_tooltip(),
                               .content = icons::slot(icons::open_in_new()),
                           }));
                       }
                   })
        .align_x(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
