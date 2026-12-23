export module waywallen.vui_ui:discover.filter_dialog;
import :backend.plugin_translation;
import :discover.model;
import :icons.slots;
import :l10n.discover;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::rc::make_rc;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Index;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace tr = waywallen::vui_ui::l10n::discover;

namespace waywallen::vui_ui {
namespace {
using QueryFilters = cx::Action<void(DiscoverFilters)>;

struct FilterView {
    vui::state::Value<DiscoverSnapshot::Ptr> snapshot;
    DiscoverSnapshot::Ptr data;
    DiscoverSnapshot::Source source;
    PluginTranslations::Ptr translations;
    String locale;
    QueryFilters apply;

    auto translate(const PluginText &text) const -> String {
        return translations->translate(text, locale.as_str());
    }

    void change(ref<str> id, auto patch, bool order_required = true) const {
        auto observed = vui::state::read(snapshot);
        if (!observed)
            return;
        const auto &current = *observed->value();
        if (current.source_id != source->id)
            return;
        const auto live = current.find_source(source->id.as_str());
        if (!live || (*live)->needs_login)
            return;
        for (const auto &filter : (*live)->filters.as_slice()) {
            if (filter.id.as_str() != id)
                continue;
            auto next = current.filters.clone();
            patch(next, filter);
            if (order_required) {
                Vec<String> ordered;
                for (const auto &group : (*live)->filters.as_slice())
                    for (const auto &option : group.options.as_slice())
                        for (const auto &value : next.required.as_slice())
                            if (value == option.value) {
                                ordered.push(value.clone());
                                break;
                            }
                next.required = rstd::move(ordered);
            }
            apply(rstd::move(next));
            return;
        }
    }
};

using View = Rc<FilterView>;
using SelectedFilter = cx::State<Option<cx::Key>>;
using Close = cx::Action<void()>;

bool contains(const Vec<String> &values, ref<str> value) {
    for (const auto &item : values.as_slice())
        if (item.as_str() == value)
            return true;
    return false;
}

void erase(Vec<String> &values, ref<str> value) {
    values.retain([value](const String &item) {
        return item.as_str() != value;
    });
}

void assign_one(DiscoverFilters &values, const DiscoverFilter &filter, Option<ref<str>> selected) {
    for (const auto &option : filter.options.as_slice()) {
        const auto value = option.value.as_str();
        erase(values.required, value);
        if (selected && value == *selected) {
            erase(values.excluded, value);
            values.required.push(option.value.clone());
        }
    }
}

void toggle(DiscoverFilters &values, ref<str> value, bool exclude) {
    auto &list = exclude ? values.excluded : values.required;
    auto &other = exclude ? values.required : values.excluded;
    if (contains(list, value)) {
        erase(list, value);
    } else {
        erase(other, value);
        list.push(String::make(value));
    }
}

auto selected_values(const DiscoverFilters &all, const DiscoverFilter &filter) -> DiscoverFilters {
    DiscoverFilters result;
    for (const auto &option : filter.options.as_slice()) {
        const auto value = option.value.as_str();
        if (contains(all.required, value))
            result.required.push(option.value.clone());
        if (contains(all.excluded, value))
            result.excluded.push(option.value.clone());
    }
    return result;
}

bool same_values(const Vec<String> &lhs, const Vec<String> &rhs) {
    if (lhs.len() != rhs.len())
        return false;
    for (const auto &value : lhs.as_slice())
        if (!contains(rhs, value.as_str()))
            return false;
    return true;
}

auto filter_label(ref<str> text, const mat::Theme &theme, mat::TypographyRole type,
                  bool secondary = false, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = String::make(text),
        .role = type,
        .color = Some(vui::Color(secondary ? theme.colors.on_surface_variant : theme.colors.on_surface)),
        .modifier = rstd::move(modifier),
        .wrap = Some(vui::TextWrap::Word),
    });
}

auto title_slot(String title) -> mat::DialogSlot {
    return mat::DialogSlot { [title = rstd::move(title)](const mat::DialogContentStyle &style) {
        return mat::text({
            .value = title.clone(),
            .color = Some(vui::Color(style.color)),
            .alignment = Some(vui::TextAlignment::Center),
            .style = Some(vui::TextFormatValue(style.text)),
        });
    } };
}

auto options(Scalar width, bool has_full_width_body) -> mat::DialogOptions {
    return { .width = Some(width), .tonal_elevation = 3, .layout = { .padding = { 0, 24, 0, 24 }, .header_padding = { 24, 0, 24, 0 }, .body_padding = has_full_width_body ? vui::Insets {} : vui::Insets { 24, 0, 24, 0 }, .actions_padding = { 24, 0, 24, 0 }, .header_spacing = 12, .body_spacing = 0, .center_title = true }, .shadow_elevation = 3 };
}

auto dismiss(Close close) -> cx::Action<void(vui::PopupCloseReason)> {
    return cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
        close();
    } };
}

[[vui::compose]]
auto action_button(String label, Close action, bool enabled = true) -> cx::Element {
    const auto theme = mat::current_theme();
    auto style = mat::button_style(theme, mat::ButtonVariant::Text);
    const auto metrics = mat::button_metrics(theme, mat::ButtonSize::Small);
    style.minimum_width = 88;
    style.container_height = metrics.height;
    style.minimum_interactive_size = metrics.height;
    style.content_padding = metrics.padding;
    return mat::button({
        .label = rstd::move(label),
        .on_click = action,
        .enabled = enabled,
        .variant = mat::ButtonVariant::Text,
        .style = Some(style),
        .size = Some(mat::ButtonSize::Small),
    });
}

[[vui::compose]]
auto scroll_body(cx::Element child, Scalar max_height) -> cx::Element {
    const auto scroll_node = cx::node();
    auto scroll = cx::scroll_view(rstd::move(child),
                                  { .motion = { .enabled = true, .synchronous_drag = true },
                                    .viewport_layout = { .fit_width = true, .fit_height = true } })
                      .reference(scroll_node);
    return mat::interactive_scrollbar({ .viewport = rstd::move(scroll), .scroll = scroll_node })
        .max_height(max_height)
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto combo(View view, const DiscoverFilter *field, String label) -> cx::Element {
    const auto &filter = *field;
    const auto &current = view->data->filters;
    Vec<mat::ComboBoxItem> items;
    items.push({ cx::Key { vui::Serial(0) }, tr::replace() });
    auto selected = cx::Key { vui::Serial(0) };
    for (const auto &option : filter.options.as_slice()) {
        const auto key = cx::Key { option.value.as_str() };
        items.push({ key, view->translate(option.label) });
        if (contains(current.required, option.value.as_str()))
            selected = key;
    }
    return mat::combo_box(
               {
                   .label = rstd::move(label),
                   .items = rstd::move(items),
                   .selected = Some(rstd::move(selected)),
                   .on_selected = cx::Action<void(cx::Key)> { [view, id = filter.id.clone()](
                                                                  cx::Key key) {
                       view->change(id.as_str(),
                                    [&](DiscoverFilters &next, const DiscoverFilter &fresh) {
                                        if (key == cx::Key { vui::Serial(0) }) {
                                            assign_one(next, fresh, None<ref<str>>());
                                            return;
                                        }
                                        for (const auto &option : fresh.options.as_slice()) {
                                            if (key != cx::Key { option.value.as_str() })
                                                continue;
                                            assign_one(next, fresh, Some(option.value.as_str()));
                                            return;
                                        }
                                    });
                   } },
                   .max_popup_height = Some(Scalar(320)),
                   .show_label = false,
               })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto toggle_row(View view, const DiscoverFilter *field, SelectedFilter active, const mat::Theme &theme) -> cx::Element {
    const auto &filter = *field;
    const auto &current = view->data->filters;
    auto title = view->translate(filter.title);
    auto description = view->translate(filter.description);
    auto labels = cx::elements({ filter_label(title.as_str(), theme, mat::TypographyRole::TitleSmall, false, cx::Modifier {}.then(cx::clear_and_set_semantics())) });
    if (!description.is_empty())
        labels.push(filter_label(description.as_str(), theme, mat::TypographyRole::BodySmall, true));
    const bool enabled = !filter.options.is_empty();
    const bool checked = enabled && contains(current.required, filter.options[usize {}].value.as_str());
    const bool requires_confirmation = !view->translate(filter.confirmation).is_empty();
    auto control = mat::switch_control({
        .label = rstd::move(title),
        .checked = checked,
        .on_change = cx::Action<void(bool)> { [view,
                                               id = filter.id.clone(),
                                               active,
                                               requires_confirmation](bool next) {
            if (next && requires_confirmation) {
                (void)active.set(Some(cx::Key { id.as_str() }));
                return;
            }
            view->change(id.as_str(), [&](DiscoverFilters &values, const DiscoverFilter &fresh) {
                if (!fresh.options.is_empty())
                    assign_one(values, fresh, next ? Some(fresh.options[usize {}].value.as_str()) : None<ref<str>>());
            });
        } },
        .enabled = enabled,
    });
    return cx::row({ .gap = 12 }, [&](cx::RowScope &row) {
               row.add(cx::column({ .modifier = row.weight(1), .gap = 2 }, rstd::move(labels)));
               row.add(cx::stack({ .modifier = row.align(Alignment::Center) }, { rstd::move(control) }));
           })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto match_mode(View view, const DiscoverFilter *field) -> cx::Element {
    const auto &filter = *field;
    const auto &current = view->data->filters;
    Vec<mat::SegmentedButtonItem> segments;
    const auto saved = current.match_modes.get(filter.id);
    const auto selected = saved ? (*saved)->as_str() : filter.default_mode.as_str();
    for (const auto &mode : filter.match_modes.as_slice()) {
        const auto value = mode.as_str();
        if (value != "any"_str && value != "all"_str)
            continue;
        segments.push({ cx::Key { value }, value == "any"_str ? tr::match_any() : tr::match_all(), value == selected });
    }
    return mat::single_choice_segmented_button_row({
        .items = rstd::move(segments),
        .on_selected = cx::Action<void(cx::Key)> { [view, id = filter.id.clone()](cx::Key key) {
            view->change(id.as_str(), [&](DiscoverFilters &next, const DiscoverFilter &fresh) {
                for (const auto &mode : fresh.match_modes.as_slice())
                    if (cx::Key { mode.as_str() } == key)
                        (void)next.match_modes.insert(fresh.id.clone(), mode.clone());
            },
                         false);
        } },
        .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
    });
}

auto chip_flow(Vec<cx::Element> chips, Scalar gap) -> cx::Element {
    return cx::flow_row(rstd::move(chips), { .column_spacing = gap, .row_spacing = gap })
        .align_x(Alignment::Stretch);
}

auto summary_tag(ref<str> name, bool excluded, const mat::Theme &theme) -> cx::Element {
    return mat::text({
        .value = excluded ? rstd::format("− {}", name) : String::make(name),
        .role = mat::TypographyRole::LabelSmall,
        .color = Some(vui::Color(theme.colors.on_primary_container)),
        .modifier = cx::Modifier {}.background(theme.colors.primary_container, 12).padding(4),
    });
}

[[vui::compose]]
auto multi_row(View view, const DiscoverFilter *field, SelectedFilter active, const mat::Theme &theme) -> cx::Element {
    const auto &filter = *field;
    const auto &current = view->data->filters;
    const bool inline_values = !filter.supports_exclusion && filter.options.len() <= usize(6);
    const auto title = view->translate(filter.title);
    auto heading = cx::row([&](cx::RowScope &row) {
        row.add(filter_label(title.as_str(), theme, mat::TypographyRole::TitleSmall, false, row.weight(1).then(row.align(Alignment::Center))));
        if (filter.match_modes.len() > usize(1))
            row.add(cx::stack({ .modifier = row.align(Alignment::Center) }, { match_mode(view, field) }));
        if (!inline_values)
            row.add(mat::icon_button({
                .label = tr::edit_filter_values(),
                .on_click = mat::ClickAction { [active, id = filter.id.clone()] {
                    (void)active.set(Some(cx::Key { id.as_str() }));
                } },
                .size = mat::ButtonSize::Small,
                .content = icons::slot(icons::edit()),
            }));
    });
    auto rows = cx::elements({ rstd::move(heading).align_x(Alignment::Stretch) });
    const auto description = view->translate(filter.description);
    if (!description.is_empty())
        rows.push(filter_label(description.as_str(), theme, mat::TypographyRole::BodySmall, true));
    Vec<cx::Element> chips;
    if (inline_values) {
        for (const auto &option : filter.options.as_slice()) {
            const auto key = cx::Key { option.value.as_str() };
            const auto group = cx::group(key);
            chips.push(mat::filter_chip(
                           {
                               .label = view->translate(option.label),
                               .selected = contains(current.required, option.value.as_str()),
                               .on_click = mat::ClickAction { [view,
                                                               id = filter.id.clone(),
                                                               value = option.value.clone()] {
                                   view->change(id.as_str(),
                                                [&](DiscoverFilters &next, const DiscoverFilter &) {
                                                    toggle(next, value.as_str(), false);
                                                });
                               } },
                               .show_selection_indicator = true,
                           })
                           .key(key));
        }
    } else {
        for (bool excluded : { false, true })
            for (const auto &option : filter.options.as_slice())
                if (contains(excluded ? current.excluded : current.required, option.value.as_str()))
                    chips.push(summary_tag(view->translate(option.label).as_str(), excluded, theme));
    }
    if (!chips.is_empty())
        rows.push(chip_flow(rstd::move(chips), inline_values ? 8 : 6));
    return cx::column({ .gap = 4 }, rstd::move(rows)).align_x(Alignment::Stretch);
}

[[vui::compose]]
auto filter_content(View view, SelectedFilter active) -> cx::Element {
    const auto theme = mat::current_theme();
    Vec<cx::Element> rows;
    for (const auto &filter : view->source->filters.as_slice()) {
        const auto key = cx::Key { filter.id.as_str() };
        const auto group = cx::group(key);
        if (!rows.is_empty()) {
            rows.push(mat::list_item_divider({ .variant = mat::ListItemVariant::Baseline })
                          .align_x(Alignment::Stretch));
        }
        if (filter.kind == DiscoverFilterKind::Toggle) {
            rows.push(toggle_row(view, &filter, active, theme).key(key));
        } else if (filter.kind == DiscoverFilterKind::MultiSelect) {
            rows.push(multi_row(view, &filter, active, theme).key(key));
        } else {
            auto title = view->translate(filter.title);
            const auto description = view->translate(filter.description);
            auto column = cx::elements({ filter_label(title.as_str(), theme, mat::TypographyRole::TitleSmall, false, cx::Modifier {}.then(cx::clear_and_set_semantics())) });
            if (!description.is_empty())
                column.push(filter_label(description.as_str(), theme, mat::TypographyRole::BodySmall, true));
            column.push(combo(view, &filter, rstd::move(title)));
            rows.push(cx::column({ .gap = 4 }, rstd::move(column)).align_x(Alignment::Stretch).key(key));
        }
    }
    return cx::column({ .gap = 10 }, rstd::move(rows)).align_x(Alignment::Stretch);
}

[[vui::compose]]
auto confirm_toggle(View view, const DiscoverFilter *field, Close close) -> cx::Element {
    const auto &filter = *field;
    auto accept = Close { [view, id = filter.id.clone(), close] {
        view->change(id.as_str(), [](DiscoverFilters &next, const DiscoverFilter &fresh) {
            if (!fresh.options.is_empty())
                assign_one(next, fresh, Some(fresh.options[usize {}].value.as_str()));
        });
        close();
    } };
    auto dialog = options(280, false);
    dialog.width = None<Scalar>();
    dialog.fit_width = true;
    return mat::alert_dialog({
        .on_dismiss_request = dismiss(close),
        .options = rstd::move(dialog),
        .title = Some(title_slot(view->translate(filter.title))),
        .content = Some(mat::DialogSlot {
            [message = view->translate(filter.confirmation)](const mat::DialogContentStyle &style) {
                return mat::text({
                    .value = message.clone(),
                    .color = Some(vui::Color(style.color)),
                    .wrap = Some(vui::TextWrap::Word),
                    .style = Some(vui::TextFormatValue(style.text)),
                });
            } }),
        .dismiss_button =
            [close] {
                return action_button(tr::cancel(), close);
            },
        .confirm_button =
            [accept] {
                return action_button(tr::filter_ok(), accept);
            },
    });
}

struct PickerSelection {
    Rc<const DiscoverFilters> values;
    auto operator==(const PickerSelection &other) const -> bool { return values.get() == other.values.get(); }
};

auto pending(DiscoverFilters filters) -> PickerSelection {
    return { make_rc<DiscoverFilters>(rstd::move(filters)).to_const() };
}

[[vui::compose]]
auto tag_picker(View view, const DiscoverFilter *field, Scalar window_width, Close close) -> cx::Element {
    const auto &filter = *field;
    const auto current_values = selected_values(view->data->filters, filter);
    const auto draft = cx::state(pending(current_values.clone()));
    const auto tab = cx::state(false);
    const auto snapshot = cx::snapshot(draft);
    const auto &values = *snapshot.value().values;
    const bool excluded = filter.supports_exclusion && tab.get();
    const bool changed = !same_values(values.required, current_values.required) ||
                         !same_values(values.excluded, current_values.excluded);
    const auto apply = Close { [view, draft, id = filter.id.clone(), close] {
        const auto read = vui::state::read(draft.value());
        if (!read)
            return;
        const auto &values = *read->value().values;
        view->change(id.as_str(), [&](DiscoverFilters &next, const DiscoverFilter &fresh) {
            for (const auto &option : fresh.options.as_slice()) {
                const auto value = option.value.as_str();
                erase(next.required, value);
                erase(next.excluded, value);
                if (contains(values.required, value))
                    next.required.push(option.value.clone());
            }
            for (const auto &excluded : values.excluded.as_slice())
                for (const auto &option : fresh.options.as_slice())
                    if (excluded == option.value) {
                        next.excluded.push(excluded.clone());
                        break;
                    }
        });
        close();
    } };
    auto reset = Close { [view, draft, id = filter.id.clone()] {
        const auto read = vui::state::read(view->snapshot);
        if (!read || read->value()->source_id != view->source->id)
            return;
        for (const auto &field : view->source->filters.as_slice())
            if (field.id == id)
                (void)draft.set(pending(selected_values(read->value()->filters, field)));
    } };
    auto body = mat::DialogSlot { [view, id = filter.id.clone(), draft, tab, excluded]
                                  [[vui::compose]] (const mat::DialogContentStyle &style) {
                                      auto rows = cx::elements({});
                                      for (const auto &field : view->source->filters.as_slice()) {
                                          if (field.id != id)
                                              continue;
                                          if (field.supports_exclusion) {
                                              Vec<mat::TabItem> tabs;
                                              tabs.push({ cx::Key { "include"_str }, tr::include(), Close { [tab] {
                                                              (void)tab.set(false);
                                                          } } });
                                              tabs.push({ cx::Key { "exclude"_str }, tr::exclude(), Close { [tab] {
                                                              (void)tab.set(true);
                                                          } } });
                                              rows.push(mat::primary_tab_row({
                                                  .selected_index = Index(excluded),
                                                  .items = rstd::move(tabs),
                                                  .options = { .container_color = Some(vui::Color { 0, 0, 0, 0 }) },
                                              }));
                                          }
                                          const auto snapshot = cx::snapshot(draft);
                                          const auto &current = *snapshot.value().values;
                                          Vec<cx::Element> chips;
                                          for (const auto &option : field.options.as_slice()) {
                                              const auto key = cx::Key { option.value.as_str() };
                                              const auto group = cx::group(key);
                                              chips.push(
                                                  mat::filter_chip(
                                                      {
                                                          .label = view->translate(option.label),
                                                          .selected = contains(excluded ? current.excluded : current.required,
                                                                               option.value.as_str()),
                                                          .on_click =
                                                              Close { [draft, excluded, value = option.value.clone()] {
                                                                  (void)draft.update([&](const PickerSelection &old) {
                                                                      auto next = old.values->clone();
                                                                      toggle(next, value.as_str(), excluded);
                                                                      return pending(rstd::move(next));
                                                                  });
                                                              } },
                                                          .show_selection_indicator = true,
                                                      })
                                                      .key(key));
                                          }
                                          if (chips.is_empty())
                                              rows.push(mat::text({
                                                  .value = tr::filter_no_values(),
                                                  .color = Some(vui::Color(style.color)),
                                                  .style = Some(vui::TextFormatValue(style.text)),
                                              }));
                                          else
                                              rows.push(chip_flow(rstd::move(chips), 8));
                                          break;
                                      }
                                      return scroll_body(cx::column({ .gap = 8 }, rstd::move(rows)).align_x(Alignment::Stretch), 360);
                                  } };
    auto dialog = options(max(Scalar(1), min(Scalar(330), window_width - 48)), false);
    dialog.layout.body_padding = { 16, 0, 16, 0 };
    return mat::alert_dialog({
        .on_dismiss_request = dismiss(close),
        .options = rstd::move(dialog),
        .title = Some(title_slot(view->translate(filter.title))),
        .content = Some(rstd::move(body)),
        .auxiliary_action =
            [changed, reset] {
                return action_button(tr::filter_reset(), reset, changed);
            },
        .dismiss_button =
            [close] {
                return action_button(tr::cancel(), close);
            },
        .confirm_button =
            [changed, apply] {
                return action_button(tr::filter_apply(), apply, changed);
            },
    });
}
} // namespace

export [[vui::compose]]
auto discover_filter_dialog(Scalar width, DiscoverSnapshot::Ptr data, DiscoverSnapshot::Source source,
                            vui::state::Value<DiscoverSnapshot::Ptr> snapshot, PluginTranslations::Ptr translations,
                            const String &locale, QueryFilters apply, Close close) -> cx::Element {
    auto view = make_rc<FilterView>(
        FilterView { snapshot, rstd::move(data), rstd::move(source), rstd::move(translations), locale.clone(), apply });
    const auto active = cx::state(None<cx::Key>());
    const auto selected_value = cx::snapshot(active.value());
    const auto &selected = selected_value.value();
    const auto close_child = Close { [active] {
        (void)active.set(None<cx::Key>());
    } };
    auto layout = options(max(Scalar(1), min(Scalar(440), width - 48)), true);
    layout.layout.body_padding = { 16, 4, 16, 4 };
    auto parent = mat::combo_box_host({
        .content = cx::Content { [view, active] [[vui::compose]] {
            return scroll_body(filter_content(view, active), 520);
        } },
        .host = mat::ComboBoxHostContent { [layout = rstd::as<rstd::clone::Clone>(layout).clone(),
                                            close] [[vui::compose]] (
                                               cx::Element body,
                                               Vec<cx::Element>
                                                   menu_layers) {
            return mat::alert_dialog({
                .on_dismiss_request = dismiss(close),
                .options = rstd::as<rstd::clone::Clone>(layout).clone(),
                .overlays = rstd::move(menu_layers),
                .title = Some(title_slot(tr::filters())),
                .content = Some(
                    mat::DialogSlot { [body = rstd::move(body)](const mat::DialogContentStyle &) {
                        return body;
                    } }),
                .confirm_button =
                    [close] {
                        return action_button(tr::close(), close);
                    },
            });
        } },
    });
    Vec<cx::Element> overlays;
    if (selected)
        for (const auto &filter : view->source->filters.as_slice()) {
            if (cx::Key { filter.id.as_str() } != *selected)
                continue;
            const auto scope = cx::group(*selected);
            if (filter.kind == DiscoverFilterKind::Toggle)
                overlays.push(confirm_toggle(view, &filter, close_child).key(*selected));
            else if (filter.kind == DiscoverFilterKind::MultiSelect)
                overlays.push(tag_picker(view, &filter, width, close_child).key(*selected));
            break;
        }
    return cx::window_popup_host(rstd::move(parent), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
