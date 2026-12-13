export module waywallen.vui_ui:library.filter_editor;
import :icons.slots;
import :l10n.filters;
import :library.filter_rules;
import :library.filter_options;
import :library.filter_tags;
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
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Serial;
using vui::TextEdit;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace tr = waywallen::vui_ui::l10n::filters;

namespace waywallen::vui_ui {
export struct FilterRuleDraft {
    Rc<const FilterRules> value;

    static auto make(FilterRules rules = {}) -> FilterRuleDraft {
        return { make_rc<FilterRules>(rstd::move(rules)).to_const() };
    }
    bool operator==(const FilterRuleDraft &other) const { return value.get() == other.value.get(); }
};

export using FilterRuleDraftState = cx::State<FilterRuleDraft>;

export struct FilterRuleSectionOptions {
    bool busy {};
    Option<vui::Color> rule_background;
    String title, clear_label;

    auto clone() const -> FilterRuleSectionOptions {
        return { busy, rule_background, title.clone(), clear_label.clone() };
    }
};
} // namespace waywallen::vui_ui

export template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::FilterRuleSectionOptions>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::FilterRuleSectionOptions> {
    auto clone() const -> waywallen::vui_ui::FilterRuleSectionOptions { return self().clone(); }
};

namespace waywallen::vui_ui {
namespace {
enum class MenuKind {
    Field,
    Condition,
    Choice
};

struct RuleMenu {
    u64 key;
    MenuKind kind;
    cx::NodeRef anchor;
    bool expanded { true };

    bool operator==(const RuleMenu &other) const {
        return key == other.key && kind == other.kind && expanded == other.expanded &&
               anchor.link().get() == other.anchor.link().get();
    }
};
using MenuState = cx::State<Option<RuleMenu>>;

using Draft = FilterRuleDraft;
using DraftState = FilterRuleDraftState;

void change_draft(DraftState state, auto change) {
    (void)state.update([&](const Draft &current) {
        auto rules = (*current.value.get()).clone();
        change(rules);
        if (rules == (*current.value.get()))
            return current;
        return Draft::make(rstd::move(rules));
    });
}

auto field_label(const tr::Messages &messages, FilterField field) -> String {
    switch (field) {
    case FilterField::Name:
        return messages.field_name();
    case FilterField::WallpaperType:
        return messages.field_type();
    case FilterField::Library:
        return messages.field_library();
    case FilterField::Width:
        return messages.field_width();
    case FilterField::Height:
        return messages.field_height();
    case FilterField::Orientation:
        return messages.field_orientation();
    case FilterField::AspectRatio:
        return messages.field_aspect_ratio();
    case FilterField::Size:
        return messages.field_size();
    case FilterField::ContentRating:
        return messages.field_content_rating();
    case FilterField::Tags:
        return messages.field_tags();
    }
    return messages.field();
}

auto condition_label(const tr::Messages &messages, FilterField field, FilterCondition condition) -> String {
    if (field == FilterField::Library)
        return condition == FilterCondition::NotEqual ? messages.excludes() : messages.includes();
    if (field == FilterField::Tags)
        return condition == FilterCondition::IsNot ? messages.has_none() : messages.has_any();
    switch (condition) {
    case FilterCondition::Is:
        return messages.is();
    case FilterCondition::IsNot:
        return messages.is_not();
    case FilterCondition::Contains:
        return messages.contains();
    case FilterCondition::ContainsNot:
        return messages.contains_not();
    case FilterCondition::Equal:
        return messages.equal();
    case FilterCondition::NotEqual:
        return messages.not_equal();
    case FilterCondition::Less:
        return messages.less();
    case FilterCondition::LessEqual:
        return messages.less_equal();
    case FilterCondition::Greater:
        return messages.greater();
    case FilterCondition::GreaterEqual:
        return messages.greater_equal();
    }
    return messages.condition();
}

auto conditions(FilterField field) -> slice<FilterCondition> {
    using C = FilterCondition;
    static constexpr C name[] { C::Contains, C::ContainsNot, C::Is, C::IsNot };
    static constexpr C equals[] { C::Is, C::IsNot };
    static constexpr C library[] { C::Equal, C::NotEqual };
    static constexpr C number[] { C::Equal, C::NotEqual, C::Less, C::LessEqual, C::Greater, C::GreaterEqual };
    switch (field) {
    case FilterField::Name:
        return slice<C>::from_array(name);
    case FilterField::Library:
        return slice<C>::from_array(library);
    case FilterField::Width:
    case FilterField::Height:
    case FilterField::AspectRatio:
    case FilterField::Size:
        return slice<C>::from_array(number);
    default:
        return slice<C>::from_array(equals);
    }
}

auto choice_label(const FilterRule &row, const FilterLabels &labels) -> String {
    if (row.field == FilterField::Orientation)
        return labels.orientation(row.orientation);
    if (row.field == FilterField::WallpaperType)
        return row.text.is_empty() ? labels.messages.select_type() : labels.type(row.text.as_str());
    return row.text.is_empty() ? labels.messages.select_rating() : labels.value(row.text.as_str());
}

void close_menu(MenuState state, const RuleMenu &menu) {
    const auto current = vui::state::read(state.value());
    if (!current || !current->value() || current->value()->key != menu.key ||
        current->value()->kind != menu.kind || !current->value()->expanded)
        return;
    auto closed = menu;
    closed.expanded = false;
    (void)state.set(Some(rstd::move(closed)));
}

struct MenuItem {
    String label, text;
    i64 number {};
    bool selected {};
};

auto menu_items(const FilterRule &rule, MenuKind menu, const FilterEditorOptions &options,
                const FilterLabels &labels) -> Vec<MenuItem> {
    using F = FilterField;
    Vec<MenuItem> items;
    if (menu == MenuKind::Field) {
        for (auto value : { F::Name,
                            F::WallpaperType,
                            F::Library,
                            F::Width,
                            F::Height,
                            F::Orientation,
                            F::AspectRatio,
                            F::Size,
                            F::Tags,
                            F::ContentRating })
            items.push({ field_label(labels.messages, value),
                         {},
                         i64(static_cast<int>(value)),
                         rule.field == value });
    } else if (menu == MenuKind::Condition) {
        for (auto value : conditions(rule.field))
            items.push({ condition_label(labels.messages, rule.field, value),
                         {},
                         i64(static_cast<int>(value)),
                         rule.condition == value });
    } else if (rule.field == F::Orientation) {
        for (auto value : filter_orientations)
            items.push({ labels.orientation(value),
                         {},
                         i64(static_cast<int>(value)),
                         rule.orientation == value });
    } else {
        const bool types = rule.field == F::WallpaperType;
        const auto &source = types ? options.wallpaper_types : options.content_ratings;
        auto append = [&](ref<str> value) {
            items.push({ types ? labels.type(value) : labels.value(value), String::make(value), {}, rule.text.as_str() == value });
        };
        for (const auto &value : source)
            append(value.as_str());
        if (source.is_empty()) {
            if (types) {
                for (auto value : { "image"_str, "video"_str, "scene"_str })
                    append(value);
            } else {
                for (auto value : { "Everyone"_str, "Questionable"_str, "Mature"_str })
                    append(value);
            }
        }
    }
    return items;
}

[[vui::compose]]
auto rule_menu(const RuleMenu &menu, Draft current, FilterOptionsView options, FilterLabelsView labels,
               DraftState draft, MenuState state, bool busy, Scalar height) -> cx::Element {
    const auto rule = (*current.value.get()).find(menu.key);
    if (!rule)
        return {};
    auto options_rows = menu_items(*rule, menu.kind, *options, *labels);
    const auto count = Index(options_rows.len().to_primitive());
    Vec<cx::Element> entries;
    for (Index index {}; index < count; ++index) {
        auto &item = options_rows[usize(index)];
        entries.push(mat::dropdown_menu_item({
            .label = rstd::move(item.label),
            .on_click =
                mat::ClickAction {
                    [menu, draft, state, number = item.number, text = rstd::move(item.text)] {
                        close_menu(state, menu);
                        change_draft(draft, [&](FilterRules &rules) {
                            if (menu.kind == MenuKind::Field) {
                                (void)rules.set_field(
                                    menu.key,
                                    static_cast<FilterField>(number.to_primitive()));
                            } else if (auto row = rules.find(menu.key)) {
                                if (menu.kind == MenuKind::Condition) {
                                    row->condition =
                                        static_cast<FilterCondition>(number.to_primitive());
                                } else if (row->field == FilterField::Orientation) {
                                    row->orientation = static_cast<FilterOrientation>(number.to_primitive());
                                } else {
                                    row->text = text.clone();
                                }
                            }
                        });
                    } },
            .enabled = !busy,
            .selected = Some(item.selected),
            .position = { index, count },
        }));
    }
    return mat::dropdown_menu({
        .expanded = menu.expanded && !busy && count > 0,
        .anchor = menu.anchor,
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [state, menu](vui::PopupCloseReason) {
                close_menu(state, menu);
            } },
        .options = { .max_height = Some(max(Scalar(80), min(Scalar(420), height - 120))) },
        .content =
            [items = cx::column(
                 cx::elements({ mat::dropdown_menu_group({ .items = rstd::move(entries) }) }))] {
                return items;
            },
    });
}

auto text_label(ref<str> text, const mat::Theme &theme, mat::TypographyRole role, vui::Color color)
    -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(text).format(format).color(color);
}

[[vui::compose]]
auto select_chip(String text, u64 key, MenuKind kind, MenuState state, bool enabled, Scalar width)
    -> cx::Element {
    const auto anchor = cx::node();
    return mat::input_chip(
               {
                   .label = rstd::move(text),
                   .selected = false,
                   .on_click = mat::ClickAction { [state, open = RuleMenu { key, kind, anchor }] {
                       (void)state.set(Some(RuleMenu(open)));
                   } },
                   .enabled = enabled,
                   .minimum_interactive_size = Some(Scalar(32)),
               })
        .reference(anchor)
        .style(NodeStyleBuilder {}.max_width(width).vertical(Alignment::Center).build());
}

[[vui::compose]]
auto inline_value(String text, u64 key, DraftState draft, Scalar width, bool enabled) -> cx::Element {
    const auto editing = cx::state(false);
    const auto model = cx::remember_ref<TextEdit>([&] {
        return TextEdit::create(text.as_str()).unwrap();
    });
    const auto &editor = *cx::require(model.get());
    if (!editing.get()) {
        return mat::input_chip({
                                   .label = text.is_empty() ? tr::enter_value() : text.clone(),
                                   .selected = false,
                                   .on_click = mat::ClickAction { [editor = editor.clone(),
                                                                   text = rstd::move(text),
                                                                   editing]() mutable {
                                       (void)editor.set_text(text.as_str());
                                       (void)editing.set(true);
                                   } },
                                   .enabled = enabled,
                                   .minimum_interactive_size = Some(Scalar(32)),
                               })
            .style(NodeStyleBuilder {}.max_width(width).build());
    }
    const auto edit = cx::snapshot(editor.value());
    const bool ready = enabled && !edit.value().composing;
    auto done = mat::ClickAction { [editor = editor.clone(), editing, draft, key] {
        auto value = editor.state();
        if (!value || value->composing)
            return;
        change_draft(draft, [&](FilterRules &rules) {
            if (auto entry = rules.find(key))
                entry->text = String::make(value->text.text());
        });
        (void)editing.set(false);
    } };
    auto content = mat::ChipSlot { [editor = editor.clone(), width, enabled, ready, done]
                                   [[vui::compose]] (const mat::ChipContentScope &scope) {
                                       const auto theme = mat::current_theme();
                                       auto format = scope.text_style.view();
                                       format.wrap = vui::TextWrap::None;
                                       format.overflow = vui::TextOverflow::Clip;
                                       auto input = cx::basic_text_field(editor, {
                                                                                     .appearance = { .format = format, .text = scope.color, .selection = theme.colors.primary_container, .caret = theme.colors.primary },
                                                                                     .semantic_label = tr::field_name(),
                                                                                     .read_only = !enabled,
                                                                                     .max_lines = 1,
                                                                                     .propagate_escape = true,
                                                                                     .submitted = Some(cx::TextFieldSubmitAction { [done](const vui::TextEditState &) {
                                                                                         done();
                                                                                     } }),
                                                                                 })
                                                        .width(max(Scalar(44), min(width - 44, Scalar(96))))
                                                        .height(30)
                                                        .align_y(Alignment::Center);
                                       return cx::Row { rstd::move(input), filter_icon(tr::done(), icons::check(), done, ready, true) }
                                           .gap(2);
                                   } };
    return mat::input_chip({
                               .selected = false,
                               .on_click = mat::ClickAction { [] {
                               } },
                               .enabled = enabled,
                               .content_padding = Some(vui::Insets { 12, 0, 0, 0 }),
                               .minimum_interactive_size = Some(Scalar(32)),
                               .content = Some(rstd::move(content)),
                           })
        .style(NodeStyleBuilder {}.max_width(width).build());
}

[[vui::compose]]
auto library_combo(i64 number, u64 row_key, FilterOptionsView options, DraftState draft,
                   Scalar width, Scalar height, bool enabled) -> cx::Element {
    Vec<mat::ComboBoxItem> choices;
    Option<cx::Key> selected;
    auto key_for = [](i64 id) {
        return cx::Key { rstd::format("{}", id).as_str() };
    };
    for (const auto &library : options->libraries) {
        auto key = key_for(library.id);
        if (library.id == number)
            selected = Some(cx::Key(key));
        choices.push({ rstd::move(key), library.name.clone(), true, library.tooltip.clone() });
    }
    if (!selected) {
        selected = Some(key_for(number));
        choices.push({ *selected,
                       number > i64() ? tr::unavailable_library(number) : tr::select_library(),
                       false,
                       {} });
    }
    return mat::combo_box(
               {
                   .label = tr::field_library(),
                   .items = rstd::move(choices),
                   .selected = rstd::move(selected),
                   .on_selected = cx::Action<void(cx::Key)> { [draft, row_key](cx::Key choice) {
                       auto number = rstd::from_str<i64>(choice.label().as_str());
                       if (!number)
                           return;
                       change_draft(draft, [&](FilterRules &rules) {
                           if (auto entry = rules.find(row_key))
                               entry->number = *number;
                       });
                   } },
                   .enabled = enabled && !options->libraries.is_empty(),
                   .max_popup_height = Some(height),
                   .show_label = false,
                   .size = mat::TextFieldSize::ExtraSmall,
               })
        .width(min(Scalar(280), width))
        .align_y(Alignment::Center);
}

[[vui::compose]]
auto aspect_ratio_combo(String value, u64 key, DraftState draft, Scalar width, Scalar height,
                        bool enabled) -> cx::Element {
    const auto model = cx::remember_ref<TextEdit>([&] {
        return TextEdit::create(value.as_str()).unwrap();
    });
    const auto &editor = *cx::require(model.get());
    const auto edit = cx::snapshot(editor.value());
    const auto text = edit.value().text.text();
    if (!edit.value().composing && text != value.as_str()) {
        cx::on_commit([draft, key, input = String::make(text)](cx::CommittedContext &)
                          -> cx::ComposeResult<empty> {
            change_draft(draft, [&](FilterRules &rules) {
                if (auto entry = rules.find(key); entry && entry->field == FilterField::AspectRatio)
                    entry->set_aspect_ratio(input.clone());
            });
            return Ok(empty {});
        });
    }
    Vec<mat::ComboBoxItem> choices;
    Option<cx::Key> selected;
    for (auto preset : { "16:9"_str, "16:10"_str, "21:9"_str, "32:9"_str, "4:3"_str, "1:1"_str, "3:4"_str, "9:16"_str }) {
        if (preset == text)
            selected = Some(cx::Key { preset });
        choices.push({ cx::Key { preset }, String::make(preset) });
    }
    return mat::editable_combo_box({
                                       .editor = editor.clone(),
                                       .label = tr::field_aspect_ratio(),
                                       .items = rstd::move(choices),
                                       .selected = rstd::move(selected),
                                       .on_selected = cx::Action<void(cx::Key)> { [editor = editor.clone()](cx::Key choice) mutable {
                                           (void)editor.set_text(choice.label().as_str());
                                       } },
                                       .combo = { .enabled = enabled, .max_popup_height = Some(height), .show_label = false, .size = mat::TextFieldSize::ExtraSmall },
                                       .placeholder = "16:9"_Str,
                                       .toggle_label = tr::ratio_presets(),
                                   })
        .width(min(Scalar(112), width))
        .align_y(Alignment::Center);
}

[[vui::compose]]
auto rule_row(u64 key, Draft current, FilterOptionsView choices, FilterLabelsView labels,
              DraftState draft, MenuState menu, const mat::Theme &theme, Scalar width, Scalar height,
              bool busy, Option<vui::Color> background, bool first, bool last) -> cx::Element {
    const auto entry = current.value->find(key);
    if (!entry)
        return {};
    const auto &row = *entry;
    const auto available = max(Scalar(54), width - 66);
    const auto field_width = row.field == FilterField::AspectRatio ? Scalar(180) : Scalar(128);
    auto field = select_chip(field_label(labels->messages, row.field), row.key, MenuKind::Field, menu, !busy, min(available, field_width));
    auto condition = select_chip(condition_label(labels->messages, row.field, row.condition),
                                 row.key,
                                 MenuKind::Condition,
                                 menu,
                                 !busy,
                                 min(available, Scalar(150)));
    cx::Element value;
    if (row.field == FilterField::Name) {
        const auto instance = cx::group(cx::Key { "text"_str });
        value = inline_value(row.text.clone(), row.key, draft, available, !busy);
    } else if (row.field == FilterField::AspectRatio) {
        const auto instance = cx::group(cx::Key { "aspect-ratio"_str });
        value = aspect_ratio_combo(String::make(row.aspect_ratio_text()), row.key, draft, available, height, !busy);
    } else if (row.field == FilterField::Width || row.field == FilterField::Height ||
               row.field == FilterField::Size) {
        const auto instance = cx::group(cx::Key { Serial(static_cast<int>(row.field)) });
        value = mat::stepper_input({
            .value = row.number,
            .label = field_label(labels->messages, row.field),
            .on_change = cx::Action<void(i64)> { [draft, key = row.key](i64 number) {
                change_draft(draft, [&](FilterRules &rules) {
                    if (auto entry = rules.find(key))
                        entry->number = number;
                });
            } },
            .enabled = !busy,
            .increase_label = tr::increase(),
            .decrease_label = tr::decrease(),
        });
    } else if (row.field == FilterField::Tags) {
        const auto anchor = cx::node();
        value = filter_tag_chips(row.tags.clone(), labels, mat::ClickAction { [menu, open = RuleMenu { row.key, MenuKind::Choice, anchor }] {
                                     (void)menu.set(Some(RuleMenu(open)));
                                 } },
                                 !busy,
                                 true);
    } else if (row.field == FilterField::Library) {
        value = library_combo(row.number, row.key, choices, draft, available, height, !busy);
    } else {
        value = select_chip(choice_label(row, *labels), row.key, MenuKind::Choice, menu, !busy, available);
    }
    auto remove = mat::ClickAction { [draft, menu, key = row.key] {
        (void)menu.set({});
        change_draft(draft, [&](FilterRules &rules) {
            (void)rules.erase_rule(key);
        });
    } };
    auto flow = cx::flow_row(
        cx::elements({ rstd::move(field), rstd::move(condition), rstd::move(value) }),
        { .column_spacing = 12, .row_spacing = 12 });
    if (row.field == FilterField::AspectRatio) {
        const bool valid = row.aspect_ratio().is_some();
        auto hint = text_label((valid ? tr::ratio_hint() : tr::invalid_ratio()).as_str(), theme, mat::TypographyRole::BodySmall, valid ? theme.colors.on_surface_variant : theme.colors.error);
        flow = cx::Column { rstd::move(flow), rstd::move(hint) }.gap(4);
    }
    return cx::Row { rstd::move(flow).weight(1), filter_icon(tr::remove(), icons::close(), remove, !busy) }
        .style(NodeStyleBuilder {}.width(width).padding(12).gap(8).radius(first || last ? 12 : 0).background(background.unwrap_or(theme.colors.surface)).vertical(Alignment::Center).hit_self(false).build());
}

[[vui::compose]]
auto group_header(i32 group, usize ordinal, FilterOperation logic, DraftState draft, MenuState menu,
                  const mat::Theme &theme, Scalar width, bool busy)
    -> cx::Element {
    auto actions = cx::elements({});
    if (ordinal > usize(1)) {
        Vec<mat::SegmentedButtonItem> choices;
        choices.push({ .key = cx::Key { "and"_str },
                       .label = tr::logic_and(),
                       .selected = logic == FilterOperation::And,
                       .enabled = !busy });
        choices.push({ .key = cx::Key { "or"_str },
                       .label = tr::logic_or(),
                       .selected = logic == FilterOperation::Or,
                       .enabled = !busy });
        actions.push(mat::single_choice_segmented_button_row({
            .items = rstd::move(choices),
            .on_selected = cx::Action<void(cx::Key)> { [draft, group](cx::Key key) {
                change_draft(draft, [&](FilterRules &rules) {
                    (void)rules.set_logic_before(
                        group,
                        key == cx::Key { "or"_str } ? FilterOperation::Or : FilterOperation::And);
                });
            } },
            .options = { .show_default_icon = false, .size = Some(mat::ButtonSize::ExtraSmall) },
        }));
    }
    const auto add = mat::ClickAction { [draft, group] {
        change_draft(draft, [&](FilterRules &rules) {
            (void)rules.append_rule(group);
        });
    } };
    const auto erase = mat::ClickAction { [draft, menu, group] {
        (void)menu.set({});
        change_draft(draft, [&](FilterRules &rules) {
            (void)rules.erase_group(group);
        });
    } };
    actions.push(filter_icon(tr::add_rule(), icons::add(), add, !busy));
    actions.push(filter_icon(tr::delete_group(), icons::icon_delete(), erase, !busy));
    const auto title = tr::group_number(i64(ordinal.to_primitive()));
    auto caption = text_label(title.as_str(),
                              theme,
                              mat::TypographyRole::LabelMedium,
                              theme.colors.on_surface_variant)
                       .style(NodeStyleBuilder {}.vertical(Alignment::Center).build());
    auto buttons = cx::row(rstd::move(actions))
                       .style(NodeStyleBuilder {}.gap(2).horizontal(Alignment::End).build());
    if (width < 295 && ordinal > usize(1))
        return cx::Column { rstd::move(caption), rstd::move(buttons) }.style(
            NodeStyleBuilder {}.width(width).build());
    return cx::Stack { rstd::move(caption), rstd::move(buttons) }.style(
        NodeStyleBuilder {}.width(width).height(40).hit_self(false).build());
}
struct RuleEditorPanel {
    cx::Action<void(FilterRules)> apply;
    cx::Action<void()> cancel;
    String error;
    cx::Content header;
};

struct RuleEditorPresentation {
    FilterRuleSectionOptions options;
    Option<RuleEditorPanel> panel;
};

[[vui::compose]]
auto rules_view(vui::Size size, DraftState draft, FilterRules seed, FilterOptionsView options,
                Rc<const RuleEditorPresentation> configuration) -> cx::Element {
    const auto &presentation = configuration->options;
    const auto &panel = configuration->panel;
    const bool busy = presentation.busy;
    const auto reset_version = cx::state(Serial {});
    const auto menu = cx::state(Option<RuleMenu> {});
    const auto state = draft.get();
    const auto &live = *state.value;
    const auto open_state = cx::snapshot(menu.value());
    const auto &opened = open_state.value();
    const auto theme = mat::current_theme();
    const auto width = max(Scalar(1), size.width - (panel ? 32 : 0));
    const auto choices = options ? rstd::move(options) : make_rc<FilterEditorOptions>().to_const();
    const auto labels = choices->labels
                            ? make_rc<FilterLabels>(cx::read(choices->labels->source),
                                                    cx::read(choices->labels->translations),
                                                    cx::current_locale().message_locale,
                                                    *choices)
                                  .to_const()
                            : make_rc<FilterLabels>(tr::messages()).to_const();
    const bool changed = live != seed;
    const bool valid = live.valid();
    const auto add = mat::ClickAction { [draft] {
        change_draft(draft, [](FilterRules &rules) {
            (void)rules.append_group();
        });
    } };
    const auto clear = mat::ClickAction { [draft, menu, reset_version] {
        (void)menu.set({});
        (void)draft.set(Draft::make());
        (void)reset_version.update([](Serial version) {
            return version + 1;
        });
    } };
    auto title = text_label((panel ? tr::rules() : presentation.title.clone()).as_str(), theme, mat::TypographyRole::TitleMedium, theme.colors.on_surface).weight(1).align_y(Alignment::Center);
    Vec<cx::Element> actions;
    actions.push(rstd::move(title));
    if (panel) {
        auto submit = mat::ClickAction { [draft, saved = seed.clone(), menu, apply = panel->apply] {
            const auto current = vui::state::read(draft.value());
            if (!current)
                return;
            const auto &rows = *current->value().value;
            if (rows != saved && rows.valid()) {
                (void)menu.set({});
                apply(rows.clone());
            }
        } };
        auto reset = mat::ClickAction { [draft, menu, reset_version, saved = seed.clone()] {
            (void)menu.set({});
            (void)draft.set(Draft::make(saved.clone()));
            (void)reset_version.update([](Serial version) {
                return version + 1;
            });
        } };
        actions.push(mat::button({
            .label = busy ? tr::applying() : tr::apply(),
            .on_click = submit,
            .enabled = !busy && valid && changed,
            .variant = mat::ButtonVariant::FilledTonal,
            .size = Some(mat::ButtonSize::ExtraSmall),
        }));
        actions.push(filter_icon(tr::reset(), icons::restart_alt(), reset, !busy && changed));
    }
    actions.push(filter_icon(panel ? tr::clear_all() : presentation.clear_label.clone(),
                             icons::clear_all(),
                             clear,
                             !busy && !live.rules().is_empty()));
    actions.push(filter_icon(tr::add_group(), icons::add_box(), add, !busy));
    auto tools = cx::row(rstd::move(actions)).width(width).align_y(Alignment::Center);
    Vec<cx::Element> overlays;
    if (opened && opened->expanded) {
        if (const auto row = live.find(opened->key);
            row && row->field == FilterField::Tags && opened->kind == MenuKind::Choice) {
            if (!busy) {
                const auto key = cx::Key { rstd::format("tags:{}", row->key).as_str() };
                const auto scope = cx::group(key);
                const auto row_key = row->key;
                auto close = mat::ClickAction { [menu] {
                    (void)menu.set({});
                } };
                overlays.push(filter_tag_picker(size, choices, labels, row->tags.clone(), cx::Action<void(Vec<String>)> { [draft, row_key](Vec<String> tags) {
                                                    change_draft(draft, [&](FilterRules &rules) {
                                                        if (auto entry = rules.find(row_key))
                                                            entry->tags = rstd::move(tags);
                                                    });
                                                } },
                                                close)
                                  .key(key));
            }
        }
    }
    if (opened) {
        if (const auto row = live.find(opened->key);
            row && !(row->field == FilterField::Tags && opened->kind == MenuKind::Choice)) {
            const auto key = cx::Key { rstd::format("menu:{}:{}", opened->key, static_cast<int>(opened->kind)).as_str() };
            const auto scope = cx::group(key);
            overlays.push(rule_menu(*opened, state, choices, labels, draft, menu, busy, size.height).key(key));
        }
    }
    const auto version = reset_version.get();
    auto content = cx::Content { [configuration, state, choices, labels, draft, menu, tools = rstd::move(tools), version, width, height = size.height, busy, theme] [[vui::compose]] {
        const auto &rows = state.value->rules();
        Vec<cx::Element> items;
        if (configuration->panel)
            items.push(configuration->panel->header.compose(cx::Key { "quick-filters"_str }));
        items.push(rstd::as<rstd::clone::Clone>(tools).clone());
        usize ordinal;
        for (usize i; i < rows.len(); ++i) {
            const auto &row = rows[i];
            const auto key = cx::Key { rstd::format("rule:{}:{}", version, row.key).as_str() };
            const auto scope = cx::group(key);
            const bool first = i == usize() || rows[i - usize(1)].group != row.group;
            const bool last = i + usize(1) == rows.len() || rows[i + usize(1)].group != row.group;
            if (first) {
                const auto label = rstd::format("group:{}", row.group);
                items.push(group_header(row.group, ++ordinal, state.value->logic_before(row.group), draft, menu, theme, width, busy).key(cx::Key { label.as_str() }));
            }
            items.push(rule_row(row.key, state, choices, labels, draft, menu, theme, width, max(Scalar(80), height - 120), busy, configuration->options.rule_background, first, last).key(key));
        }
        if (configuration->panel && !configuration->panel->error.is_empty()) {
            items.push(text_label(configuration->panel->error.as_str(), theme, mat::TypographyRole::BodySmall, theme.colors.error));
        }
        return cx::column(rstd::move(items)).width(width).gap(2);
    } };
    if (!panel)
        return cx::window_popup_host(mat::combo_box_host({ .content = rstd::move(content) }),
                                     rstd::move(overlays));

    return mat::combo_box_host({
        .content = rstd::move(content),
        .host =
            mat::ComboBoxHostContent { [overlays = rstd::move(overlays),
                                        size,
                                        close = panel->cancel,
                                        busy] [[vui::compose]] (
                                           cx::Element body,
                                           Vec<cx::Element>
                                               combo_layers) {
                for (const auto &overlay : overlays)
                    combo_layers.push(rstd::as<rstd::clone::Clone>(overlay).clone());
                const auto node = cx::node();
                auto scroll = cx::scroll_view(rstd::move(body),
                                              { .motion = { .enabled = true }, .viewport_layout = { .fit_width = true, .fit_height = true } })
                                  .max_height(max(Scalar(48), min(Scalar(480), size.height - 110)))
                                  .reference(node);
                auto scroll_body =
                    mat::interactive_scrollbar({ .viewport = rstd::move(scroll), .scroll = node });
                return mat::alert_dialog({
                    .on_dismiss_request =
                        cx::Action<void(vui::PopupCloseReason)> {
                            [close, busy](vui::PopupCloseReason) {
                                if (!busy)
                                    close();
                            } },
                    .options = mat::DialogOptions { .width = Some(Scalar(size.width)),
                                                    .tonal_elevation = 3,
                                                    .layout = { .padding = { 0, 24, 0, 16 },
                                                                .header_padding = { 24, 0, 24, 0 },
                                                                .body_padding = { 16, 0, 16, 0 },
                                                                .actions_padding = { 16, 0, 16, 0 },
                                                                .body_spacing = 16 } },
                    .overlays = rstd::move(combo_layers),
                    .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &style) {
                        return cx::text(tr::filters().as_str())
                            .format(style.text.view())
                            .color(style.color);
                    } }),
                    .content = Some(mat::DialogSlot {
                        [scroll_body = rstd::move(scroll_body)](const mat::DialogContentStyle &) {
                            return rstd::as<rstd::clone::Clone>(scroll_body).clone();
                        } }),
                    .confirm_button =
                        [close, busy] {
                            return mat::button({
                                .label = tr::close(),
                                .on_click = close,
                                .enabled = !busy,
                                .variant = mat::ButtonVariant::Text,
                            });
                        },
                });
            } },
    });
}
} // namespace

export [[vui::compose]]
auto filter_rule_section(Scalar width, Scalar max_menu_height, FilterRuleDraftState draft,
                         FilterOptionsView options, FilterRuleSectionOptions presentation) -> cx::Element {
    return rules_view(
        { width, max_menu_height },
        draft,
        {},
        rstd::move(options),
        make_rc<RuleEditorPresentation>(
            RuleEditorPresentation { .options = rstd::move(presentation) })
            .to_const());
}

export [[vui::compose]]
auto filter_editor(vui::Size size, FilterRules seed, Rc<const FilterEditorOptions> options,
                   cx::Action<void(FilterRules)> apply, cx::Action<void()> cancel,
                   cx::Content header, bool busy, ref<str> error) -> cx::Element {
    const auto initial = cx::remember_ref<Draft>([&] {
        return Draft::make(seed.clone());
    });
    const auto draft = cx::state(*cx::require(initial.get()));
    return rules_view(size,
                      draft,
                      rstd::move(seed),
                      rstd::move(options),
                      make_rc<RuleEditorPresentation>(
                          RuleEditorPresentation { .options = { .busy = busy },
                                                   .panel = Some(RuleEditorPanel {
                                                       apply,
                                                       cancel,
                                                       String::make(error),
                                                       rstd::move(header) }) })
                          .to_const());
}
} // namespace waywallen::vui_ui
