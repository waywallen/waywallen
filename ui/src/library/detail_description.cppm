export module waywallen.vui_ui:library.detail_description;
import :images.thumbnails;
import :images.thumbnail_decode;
import :l10n.library;
import :library.description_markup;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
auto text_range(DescriptionRange range) -> vui::TextRange {
    return { range.start.to_primitive(), range.end.to_primitive() };
}

auto description_spans(const DescriptionMarkup &markup, vui::Scalar size, vui::Color foreground) -> vui::UiTextSpans {
    constexpr vui::Color link_color { 0, 0, 1, 1 };
    const auto spoiler_color = vui::Color::from_srgba8(136, 136, 136).unwrap();
    const auto text = markup.text.as_str();
    Vec<vui::TextLinkSpan> links;
    for (usize i {}; i < markup.links.len(); ++i)
        links.push({ text_range(markup.links[i].range), vui::Serial(i.to_primitive()) });

    Vec<vui::TextFontSpan> fonts;
    for (const auto &style : markup.styles) {
        if (!style.bold && !style.italic && style.heading == u8())
            continue;
        const auto heading = style.heading.to_primitive();
        auto scaled = heading == 2 ? Some(size * 1.5) : heading == 3 ? Some(size * 1.2)
                                                                     : None<vui::Scalar>();
        fonts.push({ text_range(style.range), style.bold || heading ? Some(true) : None<bool>(), style.italic ? Some(true) : None<bool>(), scaled });
    }

    Vec<vui::TextColorSpan> colors;
    Vec<vui::TextDecorationSpan> decorations;
    usize style_index {}, link_index {};
    u32 start {};
    const auto length = u32(text.len().to_primitive());
    while (start < length) {
        while (style_index < markup.styles.len() && markup.styles[style_index].range.end <= start)
            ++style_index;
        while (link_index < markup.links.len() && markup.links[link_index].range.end <= start)
            ++link_index;
        const auto *style = style_index < markup.styles.len() ? &markup.styles[style_index] : nullptr;
        const auto *link = link_index < markup.links.len() ? &markup.links[link_index] : nullptr;
        const bool styled = style && style->range.start <= start;
        const bool linked = link && link->range.start <= start;
        auto end = length;
        if (style)
            end = rstd::cmp::min(end, styled ? style->range.end : style->range.start);
        if (link)
            end = rstd::cmp::min(end, linked ? link->range.end : link->range.start);
        const auto range = text_range({ start, end });
        const bool spoiler = styled && style->spoiler;
        const auto color = spoiler ? spoiler_color : linked ? link_color
                                                            : foreground;
        if (spoiler || linked)
            colors.push({ range, color });
        if (linked || (styled && (style->underline || style->strikethrough))) {
            vui::TextDecorationSpan decoration { .range = range };
            if (linked || style->underline)
                decoration.underline = color;
            if (styled && style->strikethrough)
                decoration.strikethrough = color;
            decorations.push(rstd::move(decoration));
        }
        start = end;
    }
    return { .fonts = vui::TextFontSpans::create(text, fonts.as_slice()).unwrap(),
             .colors = vui::TextColors::create(text, colors.as_slice()).unwrap(),
             .decorations = vui::TextDecorations::create(text, decorations.as_slice()).unwrap(),
             .links = vui::TextLinks::create(text, links.as_slice()).unwrap() };
}

using ImageDemand = Vec<Option<vui::Scalar>>;

auto description_images(const DescriptionMarkup &markup, const ImageDemand &demand,
                        slice<Option<DecodedThumbnail>> decoded_frames)
    -> vui::TextInlineImages {
    Vec<vui::TextInlineObject> objects;
    Vec<Option<vui::TextInlineImage>> frames;
    for (usize i {}; i < markup.images.len(); ++i) {
        const auto &image = markup.images[i];
        vui::TextInlineObject object { .range = text_range(image.range) };
        Option<vui::TextInlineImage> frame;
        if (const auto &decoded = decoded_frames[i]) {
            const auto width = vui::Scalar(decoded->intrinsic_width.to_primitive());
            const auto height = vui::Scalar(decoded->intrinsic_height.to_primitive());
            const auto descent = rstd::cmp::min(height, *demand[i]);
            object.advance = width + 2;
            object.ascent = height - descent;
            object.descent = descent;
            object.ink = { 1, -object.ascent, width, height };
            const auto pixels = vui::Rect { 0, 0, vui::Scalar(decoded->image.width()), vui::Scalar(decoded->image.height()) };
            frame = Some(vui::TextInlineImage {
                .image = vui::ImageData(decoded->image),
                .source = pixels,
                .snap_to_pixel = true,
            });
        }
        objects.push(rstd::move(object));
        frames.push(rstd::move(frame));
    }
    const auto objects_value = vui::TextInlineObjects::create(markup.text.as_str(), objects.as_slice()).unwrap();
    return vui::TextInlineImages::create_pending(objects_value, frames.as_slice()).unwrap();
}

void demand_images(cx::State<ImageDemand> demand, const vui::TextLayout &layout) {
    const auto read = vui::state::read(demand.value());
    if (read.is_err())
        return;
    auto next = read->value().clone();
    bool newly_visible {};
    for (const auto &box : layout.inline_boxes()) {
        const usize i(box.object);
        if (i >= next.len() || next[i])
            continue;
        next[i] = Some(vui::Scalar(layout.lines()[usize(box.line)].descent));
        newly_visible = true;
    }
    if (newly_visible)
        (void)demand.set(rstd::move(next));
}
} // namespace

export [[vui::compose]]
auto detail_description(Arc<DescriptionMarkup> markup, ThumbnailStore *images,
                        cx::Action<void(ref<str>)> open) -> cx::Element {
    const auto identity = vui::Serial(reinterpret_cast<rstd::uintptr_t>(&*markup));
    auto group = cx::group(cx::Key { identity });
    const auto theme = mat::current_theme();
    auto caption = theme.typography.get(mat::TypographyRole::LabelLarge).format();
    const auto style = vui::NodeStyleBuilder {}.horizontal(vui::Alignment::Stretch).build();
    auto format = theme.typography.get(mat::TypographyRole::BodyMedium).format();
    format.wrap = vui::TextWrap::Word;
    format.overflow = vui::TextOverflow::EllipsisIfSuffixExceedsWidth;
    format.max_lines = 3;
    format.line_advance = vui::TextLineAdvance::FixedHeight;
    format.line_height_alignment = vui::TextLineHeightAlignment::Top;
    auto spans = description_spans(*markup, format.size, theme.colors.on_surface);
    auto text_node = cx::node();
    if (!markup->images.is_empty()) {
        ImageDemand initial;
        for (const auto &image : markup->images) {
            (void)image;
            initial.push(None());
        }
        const auto demand = cx::state(rstd::move(initial));
        const auto seen = cx::snapshot(demand.value());
        const auto revision = cx::state(vui::Serial {});
        (void)cx::snapshot(revision.value());
        Vec<Option<DecodedThumbnail>> frames;
        for (usize i {}; i < markup->images.len(); ++i) {
            auto image_group = cx::group(cx::Key { vui::Serial(i.to_primitive()) });
            Option<DecodedThumbnail> frame;
            if (seen.value()[i]) {
                const auto request = ThumbnailRequest::from_sources(markup->images[i].source.as_str(), {}, 512);
                if (auto keys = thumbnail_watch_keys(images, request)) {
                    frame = images->sample_frame(request);
                    const auto previous = frame ? frame->image.id() : 0;
                    cx::effect(rstd::move(keys).unwrap(), [images, request = request.clone(), previous, revision](cx::CommittedContext &) {
                        return images->watch(request, previous, cx::Action<void()> { [revision] {
                                                 (void)revision.update([](vui::Serial v) {
                                                     return v + 1;
                                                 });
                                             } });
                    });
                }
            }
            frames.push(rstd::move(frame));
        }
        spans.inline_images = description_images(*markup, seen.value(), frames.as_slice());
        cx::effect({}, [text_node, demand](cx::CommittedContext &context) {
            auto id = text_node.id();
            if (id.is_err())
                return cx::EffectLease {};
            auto binding = context.session().document().on_text_layout_changed(id.unwrap(),
                                                                               [demand](const Option<vui::TextLayout> &layout) {
                                                                                   if (layout)
                                                                                       demand_images(demand, *layout);
                                                                               });
            if (binding.is_err())
                return cx::EffectLease {};
            return cx::EffectLease([binding = binding.unwrap()] mutable {
                binding.disconnect();
            });
        });
    }
    vui::UiTextValue value(markup->text.as_str());
    value.color = theme.colors.on_surface;
    value.set_format(format);
    value.set_spans(rstd::move(spans));
    auto body = cx::linked_text(rstd::move(value), cx::TextLinkAction { [markup = markup.clone(), open](vui::Serial i) {
                                    if (usize(i) < markup->links.len())
                                        open(markup->links[usize(i)].uri.as_str());
                                } })
                    .reference(text_node)
                    .style(style);
    return cx::Column {
        mat::list_item_divider(),
        cx::text(l10n::library::description().as_str()).format(caption).color(theme.colors.on_surface_variant).style(style),
        rstd::move(body),
    }
        .style(vui::NodeStyleBuilder {}.horizontal(vui::Alignment::Stretch).gap(4).build());
}
} // namespace waywallen::vui_ui
