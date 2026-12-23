module waywallen.vui_ui;
import :presentation.error_text;
import :playlists.editor;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :icons.slots;
import :images.thumbnails;
import :l10n.library;
import :l10n.playlist_edit;
import :library.detail_info;
import :library.filter_editor;
import :library.filter_options;
import :library.filter_rules;
import :library.model;
import :playlists.edit_feed;
import :ui.window_insets;
import :ui.pagination;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Index;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace words = waywallen::vui_ui::l10n::playlist_edit;

namespace waywallen::vui_ui {
auto playlist_edit_notice(PlaylistEditNotice notice, ref<str> locale) -> String {
    if (notice.saved)
        return words::messages(locale).saved();
    return notice.error.is_empty() ? words::messages(locale).save_failed() : rstd::move(notice.error);
}

namespace {
using Role = mat::TypographyRole;
using Mode = PlaylistEditMode;

struct IntervalParts {
    u32 hours, minutes, seconds;
};

auto split_interval(u32 interval) -> IntervalParts {
    return { interval / u32(3600), interval / u32(60) % u32(60), interval % u32(60) };
}

auto read_time(ref<str> text, u32 limit) -> Option<u32> {
    if (text.is_empty())
        return Some(u32());
    for (auto ch : text.as_bytes())
        if (ch < u8('0') || ch > u8('9'))
            return None();
    auto value = rstd::from_str<u32>(text);
    return value && *value <= limit ? Some(u32(*value)) : None<u32>();
}

struct Editors {
    vui::TextEdit name, hours, minutes, seconds;
    explicit Editors(const PlaylistEditDraft &draft)
        : name(vui::TextEdit::create(draft.name.as_str()).unwrap()),
          hours(number(split_interval(draft.interval_secs).hours)),
          minutes(number(split_interval(draft.interval_secs).minutes)),
          seconds(number(split_interval(draft.interval_secs).seconds)) {}

    static auto number(u32 value) -> vui::TextEdit {
        return vui::TextEdit::create(rstd::format("{}", value).as_str()).unwrap();
    }

    void reset(const PlaylistEditDraft &draft) {
        const auto interval = split_interval(draft.interval_secs);
        (void)name.set_text(draft.name.as_str());
        (void)hours.set_text(rstd::format("{}", interval.hours).as_str());
        (void)minutes.set_text(rstd::format("{}", interval.minutes).as_str());
        (void)seconds.set_text(rstd::format("{}", interval.seconds).as_str());
    }
};

struct Order {
    Rc<const Vec<String>> ids;
    u64 version;
    auto operator==(const Order &other) const -> bool { return ids.get() == other.ids.get(); }
};

auto make_order(Vec<String> ids, u64 version = {}) -> Order {
    return { rstd::rc::make_rc<Vec<String>>(rstd::move(ids)).to_const(), version };
}

struct PositionedRow {
    LibrarySnapshot::Row row;
    usize number;
};

struct SmartOrdering {
    explicit SmartOrdering(const PlaylistEditDraft &baseline)
        : selection_(baseline.smart ? baseline.smart->clone() : PlaylistSmartSelection {}) {
        selection_.rules = {};
    }

    auto sort() const -> PlaylistSmartSort { return selection_.sort(); }
    auto ascending() const -> bool { return selection_.ascending(); }
    void pick(PlaylistSmartSort sort) { selection_.pick(sort); }
    auto with_rules(const FilterRules &rules) const -> PlaylistSmartSelection {
        auto query = selection_.clone();
        query.rules = rules.clone();
        return query;
    }
    auto operator==(const SmartOrdering &) const -> bool = default;

  private:
    PlaylistSmartSelection selection_;
};

using SmartOrderingState = cx::State<SmartOrdering>;
using Sort = PlaylistSmartSort;

auto position_rows(const PlaylistEditContent &content, const Order &order,
                   const PlaylistPreview::Rows &preview) -> Vec<PositionedRow> {
    Vec<PositionedRow> rows;
    if (content.smart) {
        for (const auto &row : *preview)
            rows.push({ row.clone(), {} });
        return rows;
    }
    auto positions = rstd::collections::HashMap<String, usize>::make();
    for (usize i; i < order.ids->len(); ++i)
        (void)positions.insert((*order.ids)[i].clone(), i + usize(1));
    for (const auto &row : content.rows) {
        if (auto n = positions.get(row->id))
            rows.push({ row.clone(), **n });
    }
    return rows;
}

[[vui::compose]] auto sort_caption(Sort value) -> String {
    switch (value) {
    case Sort::Default:
        return words::default_order();
    case Sort::Name:
        return words::name();
    case Sort::Type:
        return words::type();
    case Sort::Size:
        return words::size();
    case Sort::LastModified:
        return words::last_modified();
    }
    return {};
}

[[vui::compose]]
auto smart_sort(SmartOrderingState draft, bool enabled) -> cx::Element {
    const auto open = cx::state(false);
    const auto anchor = cx::node();
    const auto snapshot = cx::snapshot(draft.value());
    const auto &current = snapshot.value();
    const auto selected = current.sort();
    const auto arrow = current.ascending() ? icons::arrow_downward() : icons::arrow_upward();
    Option<mat::ChipSlot> trailing;
    if (selected != Sort::Default)
        trailing = Some(mat::ChipSlot { [arrow](const mat::ChipContentScope &scope) {
            return icons::render(arrow, scope.icon_size, scope.color);
        } });
    auto chip = mat::assist_chip({
                                     .label = sort_caption(selected),
                                     .on_click = mat::ClickAction { [open] {
                                         (void)open.set(true);
                                     } },
                                     .enabled = enabled,
                                     .content_padding = Some(vui::Insets { 16, 0, 8, 0 }),
                                     .spacing = Some(Scalar(4)),
                                     .trailing = rstd::move(trailing),
                                 })
                    .reference(anchor);
    auto entries = cx::Content { [draft, open, enabled, selected, arrow] [[vui::compose]] {
        constexpr Sort keys[] {
            Sort::Default,
            Sort::Name,
            Sort::Type,
            Sort::Size,
            Sort::LastModified
        };
        Vec<cx::Element> items;
        for (Index index = 0; index < 5; ++index) {
            const auto key = keys[index];
            auto leading =
                mat::ButtonSlot { [key, selected, arrow](const mat::ButtonContentScope &scope) {
                    if (key == selected)
                        return icons::render(key == Sort::Default ? icons::check() : arrow,
                                             scope.icon_size,
                                             scope.color);
                    return cx::native(vui::LayoutKind::Leaf)
                        .modifier(cx::Modifier {}.size(scope.icon_size, scope.icon_size))
                        .hit_test_visible(false);
                } };
            items.push(mat::dropdown_menu_item({
                .label = sort_caption(key),
                .on_click = mat::ClickAction { [draft, open, key] {
                    (void)open.set(false);
                    (void)draft.update([key](const SmartOrdering &current) {
                        auto next = current;
                        next.pick(key);
                        return next;
                    });
                } },
                .enabled = enabled,
                .position = { index, 5 },
                .leading = Some(rstd::move(leading)),
            }));
        }
        return mat::dropdown_menu_group({ .items = rstd::move(items) });
    } };
    return mat::hosted_dropdown_menu({
        .expanded = open.get() && enabled,
        .anchor = anchor,
        .on_dismiss_request = mat::ClickAction { [open] {
            (void)open.set(false);
        } },
        .options = { .min_width = Some(Scalar(180)) },
        .body = rstd::move(chip),
        .content = rstd::move(entries),
    });
}

auto label(ref<str> text, const mat::Theme &theme, Role role, bool secondary = false,
           bool center = false, bool failure = false) -> cx::Element {
    return mat::text({
        .value = String::make(text),
        .role = role,
        .color = Some(vui::Color(failure     ? theme.colors.error
                                 : secondary ? theme.colors.on_surface_variant
                                             : theme.colors.on_surface)),
        .alignment = center ? Some(vui::TextAlignment::Center) : None<vui::TextAlignment>(),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
}

[[vui::compose]]
auto icon_action(String title, mat::VectorIcon icon, mat::ClickAction clicked, bool enabled,
                 mat::ButtonSize size = mat::ButtonSize::Small) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(title),
        .on_click = clicked,
        .enabled = enabled,
        .size = size,
        .tooltip = mat::label_tooltip({ .passive_hover = true }),
        .content = icons::slot(icon),
    });
}

[[vui::compose]]
auto toolbar_button(String title, mat::VectorIcon icon, mat::ClickAction clicked, bool enabled,
                    bool busy = false) -> cx::Element {
    if (busy)
        return cx::stack({ .modifier = cx::Modifier {}.size(48, 48) },
                         { mat::loading_indicator({ .size = Some(Scalar(24)), .label = Some(title.clone()) })
                               .align_x(Alignment::Center)
                               .align_y(Alignment::Center) });
    return icon_action(rstd::move(title), icon, clicked, enabled);
}

[[vui::compose]]
auto interval_input(const vui::TextEdit &editor, String unit, bool enabled, bool valid)
    -> cx::Element {
    const auto theme = mat::current_theme();
    return cx::row({ .gap = 6 },
                   {
                       mat::text_field({
                                           .model = editor.clone(),
                                           .semantic_label = unit.clone(),
                                           .variant = mat::TextFieldVariant::Outlined,
                                           .enabled = enabled,
                                           .is_error = !valid,
                                           .input = { .propagate_escape = true },
                                           .size = mat::TextFieldSize::ExtraSmall,
                                       })
                           .modifier(cx::Modifier {}.width(48)),
                       label(unit.as_str(), theme, Role::BodySmall, true).align_y(Alignment::Center),
                   });
}

struct FormValidity {
    bool hours, minutes, seconds;
    bool operator==(const FormValidity &) const = default;
};

[[vui::compose]]
auto option_row(String title, String description, cx::State<bool> selection, bool enabled,
                bool forced_on = false) -> cx::Element {
    const auto theme = mat::current_theme();
    return cx::row({ .gap = 12, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(cx::column({ .modifier = row.weight(1), .gap = 2 },
                           { label(title.as_str(), theme, Role::BodyLarge),
                             label(description.as_str(), theme, Role::BodySmall, true) }));
        row.add(mat::switch_control({
            .label = title.clone(),
            .checked = forced_on || selection.get(),
            .on_change = cx::Action<void(bool)> { [selection](bool value) {
                (void)selection.set(value);
            } },
            .enabled = enabled && !forced_on,
        }));
    });
}

[[vui::compose]]
auto form(Rc<Editors> editors, Mode mode, bool enabled, FormValidity valid, u32 count,
          cx::State<Mode> choose_mode, cx::State<bool> choose_sync, cx::State<bool> choose_video_end,
          Scalar width, Option<cx::Element> rules, cx::Element sort) -> cx::Element {
    const auto theme = mat::current_theme();
    Vec<mat::SegmentedButtonItem> items;
    items.push({ .key = cx::Key { "sequential"_str },
                 .label = words::sequential(),
                 .selected = mode == Mode::Sequential,
                 .enabled = enabled });
    items.push({ .key = cx::Key { "shuffle"_str },
                 .label = words::shuffle(),
                 .selected = mode == Mode::Shuffle,
                 .enabled = enabled });
    items.push({ .key = cx::Key { "random"_str },
                 .label = words::random(),
                 .selected = mode == Mode::Random,
                 .enabled = enabled });
    auto modes = cx::column({ .gap = 4 },
                            {
                                label(words::mode().as_str(), theme, Role::LabelMedium, true),
                                mat::single_choice_segmented_button_row({
                                    .items = rstd::move(items),
                                    .on_selected = cx::Action<void(cx::Key)> { [choose_mode](cx::Key key) {
                                        const auto next = key == cx::Key { "shuffle"_str }  ? Mode::Shuffle
                                                          : key == cx::Key { "random"_str } ? Mode::Random
                                                                                            : Mode::Sequential;
                                        (void)choose_mode.set(next);
                                    } },
                                    .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
                                }),
                            });
    auto interval = cx::column({ .gap = 4 },
                               {
                                   label(words::interval().as_str(), theme, Role::LabelMedium, true),
                                   cx::row({ .gap = 6 },
                                           { interval_input(editors->hours, words::hours(), enabled, valid.hours),
                                             interval_input(editors->minutes, words::minutes(), enabled, valid.minutes),
                                             interval_input(editors->seconds, words::seconds(), enabled, valid.seconds) }),
                               });
    auto flow = cx::flow_row(cx::elements({ rstd::move(modes), rstd::move(interval) }),
                             { .column_spacing = 12, .row_spacing = 12 });
    const bool sequential = mode == Mode::Sequential;
    auto count_label = rstd::format("{}", count);
    auto header = cx::row({ .gap = 8, .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(label(words::wallpapers().as_str(), theme, Role::TitleSmall));
        row.add(rstd::move(sort));
        row.add(cx::native(vui::LayoutKind::Leaf, { .modifier = row.weight(1) }, {}));
        row.add(label(count_label.as_str(), theme, Role::LabelLarge, true));
    });
    auto divider = cx::native(vui::LayoutKind::Leaf)
                       .modifier(cx::Modifier {}.size(width, 1).background(theme.colors.outline_variant))
                       .hit_test_visible(false);
    auto content = cx::elements({
        mat::text_field({
                            .model = editors->name.clone(),
                            .placeholder = words::name(),
                            .variant = mat::TextFieldVariant::Outlined,
                            .enabled = enabled,
                            .input = { .propagate_escape = true },
                            .size = mat::TextFieldSize::ExtraSmall,
                        })
            .modifier(cx::Modifier {}.width(width)),
    });
    if (rules)
        content.push(rstd::move(rules).unwrap());
    content.push(rstd::move(flow));
    content.push(option_row(words::advance_on_video_end(), words::advance_on_video_end_hint(), choose_video_end, enabled));
    content.push(option_row(words::sync(), sequential ? words::sequential_hint() : words::sync_hint(), choose_sync, enabled, sequential));
    content.push(rstd::move(header));
    content.push(rstd::move(divider));
    return cx::column({ .modifier = cx::Modifier {}.width(width), .gap = 12 }, rstd::move(content));
}

[[vui::compose]]
auto member(LibrarySnapshot::Row row, usize number, ThumbnailStore *images, Scalar scale,
            bool enabled, bool smart, ThumbnailViewport viewport, RendererPluginsSnapshot::Ptr types,
            PluginTranslations::Ptr translations, cx::State<Order> order) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto locale = cx::current_locale().message_locale;
    auto type = types && translations
                    ? types->type_label(row->wp_type.as_str(), *translations, locale.as_str())
                    : detail_type_label(row->wp_type.as_str());
    auto caption = smart ? rstd::move(type) : rstd::format("{} · {}", number, type);
    auto image = thumbnail(images, row->preview_request.resized(72 * scale), {}, vui::ImageFit::Cover, Some(Size { 72, 48 }), Some(ThumbnailViewport(viewport)));
    auto leader = cx::stack({ .modifier = cx::Modifier {}.size(72, 48) }, { rstd::move(image) });
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shapes =
        mat::list_item_shapes(theme, mat::ListItemSegment::None, mat::ListItemVariant::Baseline);
    shapes.normal = mat::ShapeSpec::rounded(10);
    const Scalar end_padding = smart ? 24 : 16;
    auto title = row->name.is_empty() ? words::untitled() : row->name.clone();
    auto slots = mat::ListItemArgs {
        .headline = title.clone(),
        .supporting = rstd::move(caption),
        .padding = Some(vui::Insets { 16, 8, end_padding, 8 }),
        .colors = Some(colors),
        .shapes = Some(shapes),
        .variant = mat::ListItemVariant::Baseline,
        .leading = Some(mat::ListItemSlot { [leader](const mat::ListItemScope &) {
            return leader;
        } }),
        .content = Some(mat::ListItemSlot { [title = rstd::move(title)](const mat::ListItemScope &scope) {
            return mat::text({
                .value = title.clone(),
                .color = Some(vui::Color(scope.color)),
                .modifier = cx::Modifier {}.then(cx::clear_and_set_semantics()),
                .max_lines = Some(vui::Index(2)),
                .overflow = Some(vui::TextOverflow::Ellipsis),
                .wrap = Some(vui::TextWrap::WordOrCharacter),
                .style = Some(vui::TextFormatValue(scope.text_style)),
            });
        } }),
    };
    if (!smart)
        slots.trailing = Some(mat::ListItemSlot {
            [id = row->id.clone(), order, enabled] [[vui::compose]] (const mat::ListItemScope &) {
                return icon_action(words::remove(),
                                   icons::icon_delete(),
                                   mat::ClickAction { [id = id.clone(), order] {
                                       auto current = vui::state::read(order.value());
                                       if (!current)
                                           return;
                                       Vec<String> next;
                                       for (const auto &previous : *current->value().ids)
                                           if (previous != id)
                                               next.push(previous.clone());
                                       (void)order.set(make_order(
                                           rstd::move(next),
                                           current->value().version + u64(1)));
                                   } },
                                   enabled,
                                   mat::ButtonSize::ExtraSmall);
            } });
    return mat::list_item(rstd::move(slots));
}

[[vui::compose]]
auto layout(Size window, cx::Element body, String title, mat::ButtonSlot tools,
            mat::ClickAction close) -> cx::Element {
    const auto theme = mat::current_theme();
    const bool compact = window.width < mat::adaptive::MediumWidthLowerBound;
    auto bar = mat::top_app_bar({
        .title = title.clone(),
        .options = { .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = l10n::library::back(),
                .on_click = close,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
        .actions = Some(rstd::move(tools)),
    });
    return window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .width =
                         compact ? None<Scalar>() : Some(Scalar(min(Scalar(448), window.width))),
                     .height = compact ? None<Scalar>() : Some(Scalar(600)),
                     .max_height = compact ? None<Scalar>() : Some(window.height * .8),
                     .scrim = compact ? Some(vui::Color { 0, 0, 0, 0 }) : None<vui::Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(title)) },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(body)] {
                return item;
            },
    });
}

[[vui::compose]]
auto status_view(Size window, PlaylistEditSnapshot::Ptr state, mat::ClickAction close)
    -> cx::Element {
    const auto theme = mat::current_theme();
    cx::Element message;
    if (state->loading)
        message = mat::loading_indicator({ .label = Some(words::edit()) });
    else {
        auto error = state->error.is_empty() ? words::unavailable() : state->error.clone();
        message = label(error_text(error.as_str()).as_str(), theme, Role::BodyMedium, false, true, true);
    }
    auto body = cx::stack({ rstd::move(message).align_x(Alignment::Center).align_y(Alignment::Center) });
    return layout(window,
                  rstd::move(body),
                  words::edit(),
                  mat::ButtonSlot { [](const mat::ButtonContentScope &) {
                      return cx::Element {};
                  } },
                  close);
}

[[vui::compose]]
auto main_view(Size window, PlaylistEditSnapshot::Ptr state, PlaylistEditContent::Ptr data,
               RendererPluginsSnapshot::Ptr types, ThumbnailStore *images, Scalar scale,
               PlaylistEditorActions actions, PluginTranslations::Ptr translations,
               FilterOptionsView filter_options) -> cx::Element {
    const auto compact = window.width < mat::adaptive::MediumWidthLowerBound;
    const auto width =
        max(Scalar(1), (compact ? window.width : min(window.width, Scalar(448))) - 32);
    const auto scroll = cx::remember_saveable_lazy_state(cx::Key { "playlist-edit-scroll"_str });
    const auto ref = cx::node();
    const auto generation = cx::Key { vui::Serial(state->draft_generation.to_primitive()) };
    auto editor_state = cx::remember_ref<Rc<Editors>>({ generation }, [data = data.clone()] {
        return rstd::rc::make_rc<Editors>(data->baseline);
    });
    const auto editors = cx::require(editor_state.get())->clone();
    const auto sync_key = rstd::format("playlist-sync-{}", state->draft_generation);
    const auto video_key = rstd::format("playlist-video-end-{}", state->draft_generation);
    const auto order_key = rstd::format("playlist-order-{}", state->draft_generation);
    const auto mode_key = rstd::format("playlist-mode-{}", state->draft_generation);
    const auto smart_key = rstd::format("playlist-smart-sort-{}", state->draft_generation);
    const auto rules_key = rstd::format("playlist-smart-rules-{}", state->draft_generation);
    const auto reset_key = rstd::format("playlist-smart-reset-{}", state->draft_generation);
    const auto selection =
        cx::state(cx::Key { sync_key.as_str() }, data->baseline.synchronized_selection);
    const auto choose_video_end =
        cx::state(cx::Key { video_key.as_str() }, data->baseline.advance_on_video_end);
    const auto order =
        cx::state(cx::Key { order_key.as_str() }, make_order(data->baseline.entry_ids.clone()));
    const auto choose = cx::state(cx::Key { mode_key.as_str() }, data->baseline.mode);
    const auto initial_order = cx::remember_ref<SmartOrdering>(cx::EffectKeys { generation }, [&] {
        return SmartOrdering(data->baseline);
    });
    const auto smart_order = cx::state(cx::Key { smart_key.as_str() }, *cx::require(initial_order.get()));
    const auto initial_rules = cx::remember_ref<FilterRuleDraft>(cx::EffectKeys { generation }, [&] {
        return FilterRuleDraft::make(data->baseline.smart ? data->baseline.smart->rules.clone()
                                                          : FilterRules {});
    });
    const auto rule_draft = cx::state(cx::Key { rules_key.as_str() }, *cx::require(initial_rules.get()));
    const auto reset_rules = cx::state(cx::Key { reset_key.as_str() }, u64());
    const auto reset_serial = reset_rules.get();
    const auto rules_value = rule_draft.get();
    const auto rules_valid = rules_value.value->valid();
    auto smart_query = smart_order.get().with_rules(*rules_value.value);
    const auto mode = choose.get();
    const auto sync = selection.get();
    const auto video_end = choose_video_end.get();
    const auto ids = order.get();
    const auto name = cx::snapshot(editors->name.value());
    const auto hours = cx::snapshot(editors->hours.value());
    const auto minutes = cx::snapshot(editors->minutes.value());
    const auto seconds = cx::snapshot(editors->seconds.value());
    const auto hv = read_time(hours.value().text.text(), u32(999));
    const auto mv = read_time(minutes.value().text.text(), u32(59));
    const auto sv = read_time(seconds.value().text.text(), u32(59));
    const bool valid_fields = hv && mv && sv && !hours.value().composing &&
                              !minutes.value().composing && !seconds.value().composing &&
                              !name.value().composing;
    const bool valid = valid_fields && (!data->smart || rules_valid);
    const bool enabled = state->ready && !state->saving && !state->loading && !state->failed;
    const auto raw_seconds =
        valid_fields ? *hv * u32(3600) + *mv * u32(60) + *sv : data->baseline.interval_secs;
    const bool changed =
        !valid || data->baseline.id == i64() || raw_seconds != data->baseline.interval_secs ||
        mode != data->baseline.mode || sync != data->baseline.synchronized_selection ||
        video_end != data->baseline.advance_on_video_end ||
        name.value().text.text() != data->baseline.name.as_str() ||
        *ids.ids != data->baseline.entry_ids ||
        (data->baseline.smart && smart_query != *data->baseline.smart);
    const auto final_seconds =
        raw_seconds != data->baseline.interval_secs ? max(raw_seconds, u32(10)) : raw_seconds;
    mat::ClickAction reset { [editors = editors.clone(),
                              data = data.clone(),
                              selection,
                              choose_video_end,
                              order,
                              choose,
                              smart_order,
                              rule_draft,
                              reset_rules,
                              reset_serial,
                              version = ids.version]() mutable {
        editors.get()->reset(data->baseline);
        (void)choose.set(data->baseline.mode);
        (void)selection.set(data->baseline.synchronized_selection);
        (void)choose_video_end.set(data->baseline.advance_on_video_end);
        (void)order.set(make_order(data->baseline.entry_ids.clone(), version + u64(1)));
        if (data->baseline.smart) {
            (void)smart_order.set(SmartOrdering(data->baseline));
            (void)rule_draft.set(FilterRuleDraft::make(data->baseline.smart->rules.clone()));
            (void)reset_rules.set(reset_serial + u64(1));
        }
    } };
    auto save = mat::ClickAction { [data = data.clone(),
                                    title = String::make(name.value().text.text()),
                                    mode,
                                    sync,
                                    video_end,
                                    final_seconds,
                                    ids,
                                    smart = smart_query.clone(),
                                    submit = actions.save] {
        submit({ .id = data->baseline.id,
                 .revision = data->baseline.revision,
                 .name = title.clone(),
                 .mode = mode,
                 .interval_secs = final_seconds,
                 .synchronized_selection = sync,
                 .advance_on_video_end = video_end,
                 .entry_ids = ids.ids->clone(),
                 .smart = data->smart ? Some(smart.clone()) : None<PlaylistSmartSelection>() });
    } };
    auto header =
        mat::ButtonSlot { [reset, save, active = enabled && changed, valid, busy = state->saving] [[vui::compose]] (
                              const mat::ButtonContentScope &) {
            return cx::row({ toolbar_button(words::reset(), icons::restart_alt(), reset, active),
                             toolbar_button(words::apply(), icons::check(), save, active && valid, busy) });
        } };

    if (data->baseline.smart && rules_valid) {
        cx::on_commit([preview = actions.preview, query = rstd::move(smart_query)](
                          cx::CommittedContext &) -> cx::ComposeResult<empty> {
            preview(query.clone());
            return Ok(empty {});
        });
    }
    const auto count = data->smart ? state->preview.total : u32(ids.ids->len().to_primitive());
    const auto rows =
        cx::require(cx::remember_ref<Rc<const Vec<PositionedRow>>>(
                        { generation,
                          cx::Key { vui::Serial(ids.version.to_primitive()) },
                          cx::Key { vui::Serial(state->preview.revision.to_primitive()) } },
                        [data = data.clone(), ids, preview_rows = state->preview.rows.clone()] {
                            return rstd::rc::make_rc<Vec<PositionedRow>>(
                                       position_rows(*data, ids, preview_rows))
                                .to_const();
                        })
                        .get());
    cx::LazyContent content;
    // The form's anchors retire with its lazy item; its draft lives in the editor.
    cx::require(content.item(
        [editors, mode, enabled, count, choose, selection, choose_video_end, width, window, fields = FormValidity { bool(hv), bool(mv), bool(sv) }, smart = data->baseline.smart.is_some(), smart_order, rule_draft, filter_options, generation = state->draft_generation, reset_serial]
        [[vui::compose]] {
            Option<cx::Element> rules;
            cx::Element sort;
            if (smart) {
                const auto theme = mat::current_theme();
                const auto rule_scope = cx::group(cx::Key {
                    rstd::format("smart-rules-{}-{}", generation, reset_serial).as_str() });
                rules = Some(cx::column({ .gap = 8 },
                                        {
                                            label(words::smart_hint().as_str(), theme, Role::BodyMedium),
                                            filter_rule_section(width,
                                                                window.height,
                                                                rule_draft,
                                                                filter_options,
                                                                { .busy = !enabled,
                                                                  .rule_background = Some(vui::Color(theme.colors.surface_container)),
                                                                  .title = words::rules(),
                                                                  .clear_label = words::clear_rules() }),
                                        }));
                sort = smart_sort(smart_order, enabled);
            }
            return form(editors, mode, enabled, fields, count, choose, selection, choose_video_end, width, rstd::move(rules), rstd::move(sort));
        },
        Some(cx::Key { "playlist-edit-form"_str })));
    cx::require(content.items(
        Index((*rows)->len().to_primitive()),
        [rows = rows->clone(),
         data = data.clone(),
         images,
         scale,
         scroll,
         enabled,
         types = types.clone(),
         translations = translations.clone(),
         order] [[vui::compose]] (Index index) {
            const auto &row = (*rows)[usize(index)];
            return member(row.row.clone(),
                          row.number,
                          images,
                          scale,
                          enabled,
                          data->smart,
                          ThumbnailViewport { scroll, index + Index(1) },
                          types.clone(),
                          translations.clone(),
                          order);
        },
        [rows = rows->clone()](Index index) -> cx::LazyItemInfo {
            return { .key = Some(cx::Key { (*rows)[usize(index)].row->id.as_str() }) };
        }));
    const bool preview_failed = data->smart && state->preview.failed;
    const bool failed = state->failed || preview_failed;
    const bool loading = data->smart && state->preview.loading && (*rows)->is_empty();
    const bool empty = data->smart ? state->preview.loaded && count == u32() : count == u32();
    bool has_footer = loading || empty || failed;
    if (loading && !failed) {
        cx::require(content.item(
            [] {
                return mat::loading_indicator({ .size = Some(Scalar(36)), .label = Some(words::wallpapers()) })
                    .align_x(Alignment::Center);
            },
            Some(cx::Key { "playlist-edit-footer-loading"_str })));
    } else if (has_footer) {
        const auto theme = mat::current_theme();
        const auto &error = preview_failed ? state->preview.error : state->error;
        auto caption = failed        ? (error.is_empty() ? words::unavailable() : error.clone())
                       : data->smart ? words::waiting()
                                     : words::empty();
        cx::require(content.item(
            [caption = rstd::move(caption), theme, failed, width] {
                return label(
                           caption.as_str(),
                           theme,
                           failed ? Role::BodyMedium : Role::BodyLarge,
                           !failed,
                           true,
                           failed)
                    .modifier(cx::Modifier {}.width(width).padding(8));
            },
            Some(cx::Key { "playlist-edit-footer"_str })));
    }
    auto list = cx::lazy_column(
        { .state = scroll, .padding = { 16, 8, 16, 20 }, .spacing = 6, .estimated_extent = 66, .reference = ref },
        rstd::move(content));
    auto body = mat::interactive_scrollbar({ .viewport = rstd::move(list), .scroll = ref })
                    .align_x(Alignment::Stretch)
                    .align_y(Alignment::Stretch);
    if (data->smart && state->preview.has_more && !state->preview.loading &&
        !state->preview.failed)
        observe_page_end(scroll, { .item_count = Index((*rows)->len().to_primitive()) + (has_footer ? 2 : 1) }, actions.more);
    auto title = name.value().text.text().is_empty() ? words::edit()
                                                     : String::make(name.value().text.text());
    return layout(window, rstd::move(body), rstd::move(title), rstd::move(header), actions.close);
}
} // namespace

auto playlist_editor(Size window, PlaylistEditSnapshot::Ptr state,
                     RendererPluginsSnapshot::Ptr types, ThumbnailStore *images, Scalar scale,
                     PlaylistEditorActions actions, PluginTranslations::Ptr translations,
                     FilterOptionsView filter_options) -> cx::Element {
    if (!state->opened)
        return {};
    return mat::tooltip_host({
        .content = cx::Content { [window,
                                  state = state.clone(),
                                  types = types.clone(),
                                  images,
                                  scale,
                                  actions,
                                  filter_options,
                                  translations = translations.clone()] [[vui::compose]] {
            if (!state->content)
                return status_view(window, state.clone(), actions.close);
            return main_view(window,
                             state.clone(),
                             (*state->content).clone(),
                             types.clone(),
                             images,
                             scale,
                             actions,
                             translations.clone(),
                             filter_options);
        } },
    });
}
} // namespace waywallen::vui_ui
