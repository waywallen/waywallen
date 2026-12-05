export module waywallen.vui_ui:library.filter_tags;
import :library.filter_options;
import :library.detail_chrome;
import :icons.slots;
import :l10n.filters;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using rstd::rc::make_rc;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace tr = waywallen::vui_ui::l10n::filters;

namespace waywallen::vui_ui
{
export auto filter_contains(slice<String> values, ref<str> text) -> bool {
    for (const auto& value : values)
        if (value.as_str() == text) return true;
    return false;
}

export [[vui::compose]]
auto filter_icon(String caption, mat::VectorIcon glyph, mat::ClickAction clicked, bool enabled,
                 bool compact = false)
    -> cx::Element {
    Option<mat::ButtonStyle> style;
    if (compact) {
        const auto theme = cx::require(mat::current_theme());
        auto button = mat::icon_button_style(theme, mat::IconButtonVariant::Standard,
                                             mat::ButtonSize::ExtraSmall);
        button.minimum_interactive_size = 32;
        button.container_height = 32;
        button.minimum_width = 32;
        style = Some(button);
    }
    auto control = mat::icon_button(caption.clone(), icons::slot(glyph), clicked,
                                    { .enabled = enabled, .size = mat::ButtonSize::ExtraSmall,
                                      .style = style });
    return mat::tooltip_box(
        rstd::move(control),
        mat::TooltipContent { [caption = rstd::move(caption)](const mat::TooltipScope&) {
            return mat::plain_tooltip(caption.clone());
        } },
        { .passive_hover = true });
}

export [[vui::compose]]
auto filter_tag_chips(Vec<String> selected, FilterLabelsView labels, mat::ClickAction edit,
                      bool enabled, bool show_edit) -> cx::Element {
    const auto theme = cx::require(mat::current_theme());
    Vec<cx::Element> chips;
    for (const auto& tag : selected) {
        auto label = labels->value(tag.as_str());
        chips.push(detail_tag(label.as_str(), theme).align_y(Alignment::Center)
                        .key(cx::Key { tag.as_str() }));
    }
    if (show_edit) chips.push(filter_icon(tr::edit_tags(), icons::edit(), edit, enabled));
    return cx::flow_row(rstd::move(chips), { .column_spacing = 8, .row_spacing = 4 });
}

namespace
{
struct TagDraft {
    Rc<const Vec<String>> tags;
    bool operator==(const TagDraft& other) const { return tags.get() == other.tags.get(); }
};

auto tag_draft(Vec<String> tags) -> TagDraft {
    return { make_rc<Vec<String>>(rstd::move(tags)).to_const() };
}
}

export [[vui::compose]]
auto filter_tag_picker(vui::Size limits, FilterOptionsView options, FilterLabelsView labels, Vec<String> seed,
                       cx::Action<void(Vec<String>)> apply, mat::ClickAction close) -> cx::Element {
    const auto draft = cx::state(tag_draft(seed.clone()));
    const auto selection = cx::read(draft.value()).value();
    bool changed = seed.len() != selection.tags->len();
    for (const auto& value : seed)
        changed = changed || !filter_contains(selection.tags->as_slice(), value.as_str());
    const auto saved = tag_draft(rstd::move(seed));
    auto accept = mat::ClickAction { [draft, apply, close] {
        if (auto current = vui::state::read(draft.value())) {
            apply(current->value().tags->clone());
            close();
        }
    } };
    auto reset = mat::ClickAction { [draft, saved] { (void)draft.set(saved); } };
    auto body = mat::DialogSlot { [options, labels, saved, selection, draft, height = limits.height]
        [[vui::compose]] (const mat::DialogContentStyle& style) {
            auto tags = options->tags.clone();
            for (const auto& value : *saved.tags)
                if (!filter_contains(tags.as_slice(), value.as_str())) tags.push(value.clone());
            Vec<cx::Element> chips;
            for (const auto& tag : tags) {
                const auto key = cx::Key { tag.as_str() };
                const auto group = cx::group(key);
                chips.push(mat::filter_chip({ .label = labels->value(tag.as_str()) },
                    filter_contains(selection.tags->as_slice(), tag.as_str()),
                    mat::ClickAction { [draft, tag = tag.clone()] {
                        (void)draft.update([&](const TagDraft& old) {
                            auto values = old.tags->clone();
                            if (filter_contains(values.as_slice(), tag.as_str()))
                                values.retain([&](const String& item) { return item.as_str() != tag.as_str(); });
                            else values.push(tag.clone());
                            return tag_draft(rstd::move(values));
                        });
                    } }, { .show_selection_indicator = true }).key(key));
            }
            if (chips.is_empty())
                return cx::text(tr::no_tags().as_str()).format(style.text.view()).color(style.color);
            const auto node = cx::node();
            auto scroll = cx::scroll_view(
                cx::flow_row(rstd::move(chips), { .column_spacing = 8, .row_spacing = 8 }),
                { .motion = { .enabled = true }, .viewport_layout = { .fit_width = true, .fit_height = true } })
                .max_height(rstd::cmp::max(Scalar(48), rstd::cmp::min(Scalar(360), height - 96)))
                .reference(node);
            return mat::interactive_scrollbar(rstd::move(scroll), node);
        }
    };
    return mat::alert_dialog(
        { .confirm = mat::button(tr::apply(), accept, { .variant = mat::ButtonVariant::Text, .enabled = changed }),
          .dismiss = Some(mat::button(tr::cancel(), close, { .variant = mat::ButtonVariant::Text })),
          .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle& style) {
              return cx::text(tr::select_tags().as_str()).format(style.text.view()).color(style.color);
          } }),
          .body = Some(rstd::move(body)),
          .auxiliary_action = Some(mat::button(tr::reset(), reset,
              { .variant = mat::ButtonVariant::Text, .enabled = changed })) },
        cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) { close(); } },
        { .width = Some(rstd::cmp::min(Scalar(330), limits.width)),
          .tonal_elevation = 3 });
}
}
