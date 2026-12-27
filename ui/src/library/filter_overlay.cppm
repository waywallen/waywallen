export module waywallen.vui_ui:library.filter_overlay;
import :presentation.error_text;
import :icons.slots;
import :l10n.filters;
import :library.filter_editor;
import :library.filter_options;
import :library.filter_rules;
import :library.filter_settings;
import :library.filter_tags;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace tr = waywallen::vui_ui::l10n::filters;

export namespace waywallen::vui_ui {
struct FilterOverlayInputs {
    vui::state::Value<BrowserFilterSnapshot::Ptr> state;
    vui::state::Value<FilterOptionsView> options;
    cx::Action<void(FilterRules)> apply;
    cx::Action<void()> retry;
    cx::Action<void()> refresh_options;
    cx::Action<void(QuickFilter, ref<str>)> toggle_skip;
    cx::Action<void(FilterOrientation)> toggle_orientation;
    cx::Action<void(Vec<String>)> set_tags;
    cx::Action<void(BrowserVisibility)> set_visibility;
};

[[vui::compose]]
auto quick_choice_chips(QuickFilter field, const FilterOverlayInputs &inputs,
                        const BrowserFilterSnapshot &browser, const FilterEditorOptions &options,
                        const FilterLabels &labels, bool enabled) -> Vec<cx::Element> {
    const bool types = field == QuickFilter::Type;
    const auto &choices = types ? options.wallpaper_types : options.content_ratings;
    const auto scope = cx::group(cx::Key { vui::Serial(static_cast<int>(field)) });
    const auto selected = browser.quick_values(field);
    Vec<cx::Element> chips;
    for (const auto &choice : choices) {
        const auto key = cx::Key { choice.as_str() };
        const auto chip = cx::group(key);
        chips.push(mat::filter_chip({
                                        .label = types ? labels.type(choice.as_str()) : labels.value(choice.as_str()),
                                        .selected = !filter_contains(selected, choice.as_str()),
                                        .on_click = mat::ClickAction { [field, toggle = inputs.toggle_skip, value = choice.clone()] {
                                            toggle(field, value.as_str());
                                        } },
                                        .enabled = enabled,
                                        .show_selection_indicator = true,
                                    })
                       .key(key));
    }
    return chips;
}

auto filter_heading(String title, vui::Color color, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = rstd::move(title),
        .role = mat::TypographyRole::TitleMedium,
        .color = Some(color),
        .modifier = rstd::move(modifier),
    });
}

[[vui::compose]]
auto quick_filters(const FilterOverlayInputs &inputs, FilterLabelsView labels, cx::State<bool> tags_open)
    -> cx::Element {
    const auto snapshot = cx::snapshot(inputs.state);
    const auto &browser = snapshot.value();
    const auto options = cx::read(inputs.options);
    const auto theme = mat::current_theme();
    const bool enabled = !browser->saving && !browser->loading;
    Vec<cx::Element> rows;
    const auto chip_row = [&](String title, Vec<cx::Element> chips) {
        rows.push(cx::column({ .gap = 4 },
                             { filter_heading(rstd::move(title), theme.colors.on_surface),
                               cx::flow_row(rstd::move(chips), { .column_spacing = 8, .row_spacing = 4 }) }));
    };
    if (!options->wallpaper_types.is_empty())
        chip_row(tr::types(), quick_choice_chips(QuickFilter::Type, inputs, *browser, *options, *labels, enabled));
    {
        const auto scope = cx::group(cx::Key { "orientation"_str });
        Vec<cx::Element> chips;
        for (auto value : filter_orientations) {
            const auto key = cx::Key { vui::Serial(static_cast<int>(value)) };
            const auto chip = cx::group(key);
            chips.push(mat::filter_chip({
                                            .label = labels->orientation(value),
                                            .selected = browser->shows_orientation(value),
                                            .on_click = mat::ClickAction { [toggle = inputs.toggle_orientation, value] {
                                                toggle(value);
                                            } },
                                            .enabled = enabled,
                                            .show_selection_indicator = true,
                                        })
                           .key(key));
        }
        chip_row(tr::field_orientation(), rstd::move(chips));
    }
    const auto selected = browser->quick_values(QuickFilter::Tags);
    if (!options->tags.is_empty() || !selected.is_empty()) {
        const auto scope = cx::group(cx::Key { "tags"_str });
        const auto edit = mat::ClickAction { [tags_open] {
            (void)tags_open.set(true);
        } };
        auto title = cx::row([&](cx::RowScope &row) {
            row.add(filter_heading(
                tr::field_tags(),
                theme.colors.on_surface,
                row.weight(1).then(row.align(Alignment::Center))));
            row.add(filter_icon(tr::edit_tags(), icons::edit(), edit, enabled));
        });
        Vec<String> tags;
        for (const auto &value : selected)
            tags.push(value.clone());
        rows.push(cx::column(
            { .gap = 4 },
            { rstd::move(title), filter_tag_chips(rstd::move(tags), labels, edit, enabled, false) }));
    }
    if (!options->content_ratings.is_empty())
        chip_row(tr::field_content_rating(),
                 quick_choice_chips(QuickFilter::ContentRating, inputs, *browser, *options, *labels, enabled));
    const auto state = browser->visibility();
    Vec<mat::SegmentedButtonItem> visibility;
    visibility.push({ .key = cx::Key { "visible"_str }, .label = tr::not_hidden(), .selected = state == BrowserVisibility::NotHidden, .enabled = enabled });
    visibility.push({ .key = cx::Key { "hidden"_str }, .label = tr::hidden_only(), .selected = state == BrowserVisibility::HiddenOnly, .enabled = enabled });
    visibility.push({ .key = cx::Key { "all"_str }, .label = tr::all(), .selected = state == BrowserVisibility::All, .enabled = enabled });
    rows.push(cx::column({ .gap = 4 },
                         { filter_heading(tr::visibility(), theme.colors.on_surface),
                           mat::single_choice_segmented_button_row({
                               .items = rstd::move(visibility),
                               .on_selected = cx::Action<void(cx::Key)> { [change = inputs.set_visibility](cx::Key key) {
                                   change(key == cx::Key { "hidden"_str } ? BrowserVisibility::HiddenOnly
                                          : key == cx::Key { "all"_str }  ? BrowserVisibility::All
                                                                          : BrowserVisibility::NotHidden);
                               } },
                               .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
                           }) }));
    return cx::column({ .gap = 12 }, rstd::move(rows));
}

[[vui::compose]]
auto filter_overlay(Size viewport, const FilterOverlayInputs &inputs, cx::Action<void()> close)
    -> cx::Element {
    const auto current = cx::snapshot(inputs.state);
    const auto &browser = current.value();
    const auto options = cx::snapshot(inputs.options);
    const auto size = Size { rstd::cmp::min(Scalar(440), viewport.width - 48),
                             viewport.height - 48 };
    if (size.width <= 0 || size.height <= 0)
        return {};
    const bool busy = browser->saving || browser->loading;
    if (browser->loaded) {
        const auto &choices = *options.value();
        const auto labels = choices.labels
                                ? make_rc<FilterLabels>(cx::read(choices.labels->source),
                                                        cx::read(choices.labels->translations),
                                                        cx::current_locale().message_locale,
                                                        choices)
                                      .to_const()
                                : make_rc<FilterLabels>(tr::messages()).to_const();
        const auto tags_open = cx::state(false);
        auto body = filter_editor(size, browser->rules.clone(), options.value().clone(), inputs.apply, close, cx::Content { [inputs, labels, tags_open] [[vui::compose]] {
                                      return quick_filters(inputs, labels, tags_open);
                                  } },
                                  busy,
                                  browser->error.as_str());
        auto dialogs = cx::elements({ rstd::move(body) });
        if (tags_open.get()) {
            auto close_tags = mat::ClickAction { [tags_open] {
                (void)tags_open.set(false);
            } };
            Vec<String> tags;
            for (const auto &tag : browser->quick_values(QuickFilter::Tags))
                tags.push(tag.clone());
            dialogs.push(filter_tag_picker(size, options.value().clone(), labels, rstd::move(tags), inputs.set_tags, close_tags));
        }
        return cx::stack(rstd::move(dialogs));
    }
    auto message = browser->error.is_empty() ? tr::loading_saved() : error_text(browser->error.as_str());
    return mat::alert_dialog({
        .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
            close();
        } },
        .options = { .width = Some(Scalar(size.width)), .tonal_elevation = 3 },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
            return mat::text({ .value = tr::filters() });
        } }),
        .text = Some(mat::DialogSlot { [message = rstd::move(message)](const mat::DialogContentStyle &) {
            return mat::text({ .value = message.clone() });
        } }),
        .dismiss_button =
            [click = inputs.retry, busy] {
                return mat::button({
                    .label = tr::retry(),
                    .on_click = click,
                    .enabled = !busy,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [close] {
                return mat::button({
                    .label = tr::close(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}
} // namespace waywallen::vui_ui
