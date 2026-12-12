export module waywallen.vui_ui:discover.detail_info;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :desktop.external_link;
import :discover.acquisition;
import :discover.detail_feed;
import :discover.model;
import :l10n.discover;
import :l10n.remote;
import :library.detail_info;
import :icons.slots;
import :ui.byte_size;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx      = vui::compose;
namespace mat     = vui::material3;
namespace remote_words = waywallen::vui_ui::l10n::remote;

namespace waywallen::vui_ui
{
export auto remote_byte_count(u64 bytes, const remote_words::Messages& words) -> String {
    return format_byte_size(static_cast<double>(bytes.to_primitive()), words);
}

export auto remote_size_label(ref<str> reported, const remote_words::Messages& words) -> String {
    const auto value = reported.trim();
    if (value.is_empty()) return {};
    const auto chars = value.as_bytes();
    usize      end;
    bool       digits_only = true;
    while (end < chars.len()) {
        const auto c = chars[end];
        if (! rstd::ascii::is_digit(c)) {
            if (c != u8('.') && c != u8(',')) break;
            digits_only = false;
        }
        ++end;
    }
    const bool bare  = digits_only && end == chars.len();
    double     scale = 1;
    if (! bare) {
        const auto suffix = value.get(end, chars.len()).unwrap().trim();
        const auto upper  = [](u8 c) {
            return (rstd::ascii::is_lower(c) ? c - u8('a' - 'A') : c).to_primitive();
        };
        if (end == usize() || suffix.is_empty() || suffix.len() > usize(2) ||
            upper(suffix.as_bytes()[suffix.len() - usize(1)]) != 'B')
            return String::make(value);
        if (suffix.len() == usize(2)) {
            switch (upper(suffix.as_bytes()[usize()])) {
            case 'K': scale = 1024.; break;
            case 'M': scale = 1024. * 1024.; break;
            case 'G': scale = 1024. * 1024. * 1024.; break;
            case 'T': scale = 1024. * 1024. * 1024. * 1024.; break;
            default: return String::make(value);
            }
        }
    }
    String number;
    bool   fraction = false;
    for (usize i; i < end; ++i) {
        const auto c = chars[i];
        if (c == u8(',')) continue;
        if (c == u8('.') && rstd::exchange(fraction, true)) break;
        number.push_ascii(c);
    }
    auto parsed = rstd::from_str<f64>(number.as_str());
    if (parsed.is_err() || ! parsed->is_finite()) return String::make(value);
    if (bare && parsed->to_primitive() <= 0) return {};
    return format_byte_size(parsed->to_primitive() * scale, words);
}

namespace
{
} // namespace

export auto remote_tag_label(const Option<DiscoverSnapshot::Source>& source, ref<str> value,
                             const PluginTranslations& translations, ref<str> locale) -> String {
    if (source)
        for (const auto& filter : (*source)->filters.as_slice())
            for (const auto& option : filter.options.as_slice())
                if (option.value.as_str() == value) {
                    auto label = translations.translate(option.label, locale);
                    return label.is_empty() ? String::make(value) : rstd::move(label);
                }
    return String::make(value);
}

namespace
{
[[vui::compose]] auto subscription_label(const AcquisitionEntry* entry) -> String {
    if (entry && entry->busy) return remote_words::info_updating();
    if (! entry || ! entry->subscribed) return remote_words::info_unknown();
    return *entry->subscribed ? remote_words::info_subscribed() : remote_words::info_unsubscribed();
}

struct InfoEntry {
    ref<str> key;
    String   label, value;
};

[[vui::compose]]
auto field_row(String label, String value, String url, cx::Action<void(ref<str>)> open_link,
               const mat::Theme& theme)
    -> cx::Element {
    auto label_format = theme.typography.get(mat::TypographyRole::LabelMedium).format();
    label_format.wrap = vui::TextWrap::Word;
    auto value_format = theme.typography.get(mat::TypographyRole::BodyMedium).format();
    value_format.wrap = vui::TextWrap::Character;
    auto items        = cx::elements({
        cx::text(label.as_str())
            .format(label_format)
            .color(theme.colors.on_surface_variant)
            .style(NodeStyleBuilder {}.width(104).vertical(Alignment::Start).build()),
        cx::text(value.as_str())
            .format(value_format)
            .color(theme.colors.on_surface)
            .style(NodeStyleBuilder {}.min_width(0).vertical(Alignment::Start).build())
            .weight(1),
    });
    if (! url.is_empty()) {
        auto web = mat::icon_button({
            .label    = url.clone(),
            .on_click = mat::ClickAction { [open_link, url = url.clone()] {
                if (is_external_web_url(url.as_str())) open_link(url.as_str());
            } },
            .size     = mat::ButtonSize::ExtraSmall,
            .content  = icons::slot(icons::web()),
        });
        items.push(
            mat::tooltip_box({
                                 .anchor  = rstd::move(web),
                                 .content = mat::TooltipContent { [url = rstd::move(url)](
                                                                      const mat::TooltipScope&) {
                                     return mat::plain_tooltip({ .label = url.clone() });
                                 } },
                             })
                .style(NodeStyleBuilder {}.vertical(Alignment::Start).build()));
    }
    return cx::row(rstd::move(items))
        .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).gap(12).build());
}
} // namespace

export [[vui::compose]]
auto remote_detail_fields(DiscoverDetail::Ptr detail, PluginTranslations::Ptr translations,
                          cx::Action<void(ref<str>)> open_link) -> cx::Element {
    if (detail->fields.is_empty()) return {};
    const auto       theme  = mat::current_theme();
    auto             locale = cx::current_locale().message_locale;
    Vec<cx::Element> rows;
    usize            index;
    for (const auto& field : detail->fields.as_slice()) {
        const auto identity = rstd::format("{}:{}", field.key, index);
        auto       key      = cx::group(cx::Key { identity.as_str() });
        auto label = translations->translate(field.label_text, locale.as_str());
        if (label.is_empty()) label = field.label.clone();
        rows.push(field_row(rstd::move(label), field.value.clone(), field.url.clone(), open_link, theme));
        ++index;
    }
    return cx::column(rstd::move(rows)).gap(8);
}

export [[vui::compose]]
auto remote_info(Size window, DiscoverDetail::Ptr detail, Option<DiscoverSnapshot::Source> source,
                 AcquisitionSnapshot::Ptr acquisition, RendererPluginsSnapshot::Ptr renderers,
                 PluginTranslations::Ptr translations, mat::ClickAction close,
                 cx::Action<void(ref<str>)> open_link) -> cx::Element {
    if (! detail->row) return {};
    const auto&    row    = **detail->row;
    const auto     locale = cx::current_locale().message_locale;
    Vec<InfoEntry> entries;
    auto add = [&entries](ref<str> key, String label, ref<str> value, bool show_empty = false) {
        if (show_empty || ! value.is_empty())
            entries.push({ key, rstd::move(label), String::make(value) });
    };
    if (source) add("source"_str, remote_words::info_source(), (*source)->display_name(*translations, locale.as_str()).as_str());
    add("source_id"_str, remote_words::info_source_id(), row.source_id.as_str(), true);
    add("item_id"_str, remote_words::info_item_id(), row.id.as_str(), true);
    add("title"_str, remote_words::info_item_title(), row.title.as_str(), true);
    if (! row.wp_type.is_empty())
        add("type"_str,
            remote_words::info_type(),
            renderers->type_label(row.wp_type.as_str(), *translations, locale.as_str()).as_str());
    if (detail->author) add("author"_str, remote_words::info_author(), (*detail->author)->name.as_str());
    add("preview"_str, remote_words::info_preview(), row.preview_url.as_str());
    add("size"_str,
        remote_words::info_size(),
        remote_size_label(detail->size.as_str(), remote_words::messages()).as_str());
    if (detail->detail_width != u32())
        add("width"_str, remote_words::info_width(), rstd::format("{}", detail->detail_width).as_str());
    if (detail->detail_height != u32())
        add("height"_str,
            remote_words::info_height(),
            rstd::format("{}", detail->detail_height).as_str());
    if (source) {
        const auto* state = acquisition->find(row.source_id.as_str(), row.id.as_str());
        switch ((*source)->acquisition) {
        case AcquisitionCapability::None: break;
        case AcquisitionCapability::Download: {
            const bool downloaded = state && state->installed ? *state->installed : row.downloaded;
            add("downloaded"_str,
                remote_words::info_downloaded(),
                downloaded ? "true"_str : "false"_str);
            break;
        }
        case AcquisitionCapability::Subscription:
            add("subscription"_str,
                remote_words::info_subscription(),
                subscription_label(state).as_str());
            break;
        }
        add("acquisition"_str, remote_words::info_acquisition(),
            (*source)->display_hint(*translations, locale.as_str()).as_str());
    }
    String tags;
    bool   first = true;
    for (const auto& tag : detail->tags.as_slice()) {
        if (! rstd::exchange(first, false)) tags.push_str(", "_str);
        tags.push_str(remote_tag_label(source, tag.as_str(), *translations, locale.as_str()).as_str());
    }
    add("tags"_str, remote_words::info_tags(), tags.as_str());
    add("description"_str, remote_words::info_description(), detail->description.as_str());

    const auto       theme = mat::current_theme();
    Vec<cx::Element> rows;
    for (auto& entry : entries) {
        auto key = cx::group(cx::Key { entry.key });
        rows.push(detail_info_row(rstd::move(entry.label), rstd::move(entry.value), false, theme));
    }
    if (! detail->fields.is_empty())
        rows.push(remote_detail_fields(detail.clone(), translations.clone(), open_link));

    const bool compact = window.width < mat::adaptive::MediumWidthLowerBound;
    auto       title   = remote_words::info_title();
    auto       bar     = mat::top_app_bar({
        .title      = title.clone(),
        .options    = { .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close](const mat::ButtonContentScope&) {
            return mat::icon_button({
                .label    = l10n::discover::back(),
                .on_click = close,
                .content  = icons::slot(icons::arrow_back()),
            });
        } }),
    });
    auto scroll =
        cx::scroll_view(cx::column(rstd::move(rows)).gap(10),
                        { .motion          = { .enabled = true, .synchronous_drag = true },
                          .viewport_layout = { .fit_width = true, .fit_height = ! compact } });
    return mat::page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation   = compact ? mat::PageDialogPresentation::FillContent
                                               : mat::PageDialogPresentation::Centered,
                     .modal          = true,
                     .content_insets = { 16, 12, 16, 24 },
                     .width          = compact ? None<Scalar>() : Some(Scalar(400)),
                     .max_height     = compact ? None<Scalar>() : Some(window.height * .8),
                     .scrim = compact ? Some(vui::Color { 0, 0, 0, 0 }) : None<vui::Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(title)) },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(scroll)] {
                return item;
            },
    });
}
} // namespace waywallen::vui_ui
