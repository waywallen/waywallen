export module waywallen.vui_ui:ui.rich_text;
import :desktop.external_link;
import :images.thumbnails;
import rstd;
import vui.material3;
import vui.rich_text;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::HashMap;

namespace waywallen::vui_ui {
namespace cx = vui::compose;
namespace mat = vui::material3;

export enum class RichTextSource { Html,
                                   AutoLink };

export struct RichLabelOptions {
    bool interactive { true };
    ThumbnailStore *images {};
};

namespace {
struct RichLabelDocument {
    vui::RichTextDocument text;
    Vec<ThumbnailRequest> images;
};

void append_html(String &output, ref<str> text, bool line_breaks = false) {
    for (auto ch : text->chars()) {
        switch (const auto c = ch.to_primitive()) {
        case '&':
            output.push_str("&amp;"_str);
            break;
        case '<':
            output.push_str("&lt;"_str);
            break;
        case '>':
            output.push_str("&gt;"_str);
            break;
        case '"':
            output.push_str("&quot;"_str);
            break;
        case '\'':
            output.push_str("&#39;"_str);
            break;
        case '\n':
            if (line_breaks)
                output.push_str("<br>"_str);
            else
                output.push(c);
            break;
        default:
            output.push(c);
            break;
        }
    }
}

auto web_start(ref<str> text) -> Option<usize> {
    usize skipped {};
    while (auto start = text->find("http"_str)) {
        auto suffix = text->get(*start, text->len()).unwrap();
        if (suffix.starts_with("https://"_str) || suffix.starts_with("http://"_str))
            return Some(skipped + *start);
        skipped += *start + usize(4);
        text = suffix->get(usize(4), suffix->len()).unwrap();
    }
    return None();
}

auto web_length(ref<str> text) -> usize {
    usize count {}, pairs {};
    for (auto ch : text->chars()) {
        const auto c = ch.to_primitive();
        if (ch.is_whitespace() || c == '<' || c == '>' || c == '"' || c == '\'')
            break;
        if (c == '(')
            ++pairs;
        if (c == ')' && pairs == usize())
            break;
        if (c == ')')
            --pairs;
        count += ch.len_utf8();
    }
    while (count != usize()) {
        const auto last = text[count - usize(1)].to_primitive();
        if (last != '.' && last != ',' && last != ':' && last != ';' && last != '!' && last != '?')
            break;
        --count;
    }
    return count;
}

auto linkify(ref<str> text) -> String {
    String result;
    while (auto start = web_start(text)) {
        append_html(result, text->get(usize(), *start).unwrap(), true);
        text = text->get(*start, text->len()).unwrap();
        const auto length = web_length(text);
        const auto uri = text->get(usize(), length).unwrap();
        if (is_external_web_url(uri)) {
            result.push_str("<a href=\""_str);
            append_html(result, uri);
            result.push_str("\">"_str);
            append_html(result, uri);
            result.push_str("</a>"_str);
        } else {
            append_html(result, uri, true);
        }
        text = text->get(length, text->len()).unwrap();
    }
    append_html(result, text, true);
    return result;
}

auto css_color(vui::Color color) -> String {
    const auto argb = mat::argb_from_color(color).unwrap_or(u32(0xff000000));
    return rstd::format("#{:02x}{:02x}{:02x}{:02x}", mat::red_from_argb(argb), mat::green_from_argb(argb), mat::blue_from_argb(argb), mat::alpha_from_argb(argb));
}
} // namespace

export [[vui::compose]]
auto rich_label(String text, mat::TypographyStyle typography, vui::Color foreground,
                RichTextSource source = RichTextSource::Html, RichLabelOptions settings = {}) -> cx::Element {
    auto format = typography.format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    const auto plain = [&] {
        return mat::TextArgs { .value = rstd::move(text), .color = Some(vui::Color(foreground)), .style = Some(vui::TextFormatValue(format)) };
    };
    const auto value = text.as_str();
    const bool markup = value.contains("<"_str) || value.contains("&"_str);
    const bool with_images = settings.images && source == RichTextSource::Html;
    const auto limit = with_images ? inline_image_limit : usize(64 * 1024);
    if (value.len() > limit || (source == RichTextSource::Html ? !markup : !web_start(value)))
        return mat::text(plain()).align_x(vui::Alignment::Stretch);

    const auto &theme = mat::current_theme();
    auto style = rstd::format("body{{margin:0;color:{};font-size:{}px;line-height:{}px;font-weight:{}}} "
                              "a[href]{{color:{}}}",
                              css_color(foreground),
                              f64(typography.size),
                              f64(typography.line_height),
                              u32(format.resolved_weight()),
                              css_color(theme.colors.primary));
    auto document = cx::remember_ref<Option<RichLabelDocument>>({ cx::Key { value }, cx::Key { style.as_str() }, source, with_images }, [&]() -> Option<RichLabelDocument> {
        auto html = rstd::format("<html><head><style>{}</style></head><body>", style);
        if (source == RichTextSource::Html)
            html.push_str(value);
        else
            html.push_str(linkify(value));
        html.push_str("</body></html>"_str);
        auto parsed = vui::RichTextDocument::from_html(html.as_str());
        if (!parsed)
            return None();
        RichLabelDocument result { rstd::move(parsed).unwrap(), {} };
        if (with_images)
            for (auto uri : result.text.image_sources()) {
                auto request = ThumbnailRequest::from_sources(uri, {}, 512);
                if (request.remote(false) || request.embedded_image(false))
                    result.images.push(rstd::move(request));
            }
        return Some(rstd::move(result));
    });
    const auto &parsed = *cx::require(document.get());
    if (!parsed)
        return mat::text(plain()).align_x(vui::Alignment::Stretch);

    vui::RichTextOptions options;
    if (settings.interactive)
        options.on_link = Some(vui::RichTextLinkAction { [open = cx::read(external_link_local())](const vui::RichTextLink &link) {
            open(link.target.as_str());
        } });
    if (!parsed->images.is_empty()) {
        auto ready = HashMap<ref<str>, vui::ImageData>::make();
        for (usize i {}; i < parsed->images.len(); ++i) {
            auto group = cx::group(cx::Key { vui::Serial(i.to_primitive()) });
            const auto &request = parsed->images[i];
            if (auto frame = inline_thumbnail(settings.images, request))
                (void)ready.insert(request.input(false), rstd::move(frame->image));
        }
        options.image = Some(vui::RichTextImageResolver { [ready = rstd::move(ready)](ref<str> url) -> Option<vui::ImageData> {
            if (auto image = ready.get(url))
                return Some(vui::ImageData(**image));
            return None();
        } });
    }
    return cx::rich_text(parsed->text, options).align_x(vui::Alignment::Stretch);
}
} // namespace waywallen::vui_ui
