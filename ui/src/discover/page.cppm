export module waywallen.vui_ui:discover.page;
import :presentation.error_text;
import :backend.plugin_translation;
import :discover.acquisition;
import :discover.browser_login_button;
import :discover.gallery;
import :icons.slots;
import :discover.model;
import :discover.manage_feed;
import :discover.tweak_state;
import :images.thumbnails;
import :l10n.discover;
import :l10n.library;
import :l10n.manage;
import :library.browser_controls;
import :library.view_options;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::sync::Arc;
using vui::Alignment;
using vui::Index;
using vui::PathCommand;
using vui::PathVerb;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace tr = waywallen::vui_ui::l10n::discover;

namespace waywallen::vui_ui {
export struct DiscoverPageInputs {
    vui::state::Value<DiscoverSnapshot::Ptr> snapshot;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<void(ref<str>)> select, search, sort;
    cx::Action<void(DiscoverFilters)> apply_filters;
    cx::Action<void()> more, refresh, retry;
    cx::Action<void()> copied;
    cx::Action<void(DiscoverSnapshot::Row)> open;
    vui::state::Value<Scalar> scale;
    ThumbnailStore *images;
    vui::state::Value<AcquisitionSnapshot::Ptr> installations;
    LibraryViewOptions view_options {};
    vui::state::Value<Arc<DiscoverTweakState>> tweak_preferences;
    cx::Action<void()> tweak, open_filters;
    bool tweak_open {};
    cx::Action<void(DiscoverSnapshot::Source)> open_manage;
    vui::state::Value<RemoteManageSnapshot::Ptr> management;
    cx::Action<void(RemoteManageIntent)> invoke_browser;
    mat::ClickAction refresh_helpers;
    SelectBrowserHelper select_browser_helper;
};

namespace {
constexpr Scalar inset = 12;
constexpr Scalar toolbar_inset = 16;
constexpr Scalar toolbar_top = 4;
constexpr Scalar toolbar_height = 48;
constexpr Scalar toolbar_gap = 8;
constexpr Scalar search_width = 120;
constexpr Scalar search_max_width = 320;
constexpr Scalar search_indicator_height = 4;

enum class Dialog {
    None,
    Sources,
    Sort,
    SortChoices
};
using DialogState = cx::State<Dialog>;

auto source_for(const DiscoverSnapshot &data) -> Option<Arc<DiscoverSource>> {
    for (const auto &source : data.sources)
        if (source->id.as_str() == data.source_id.as_str())
            return Some(source.clone());
    return None();
}

auto dropdown_mark(Scalar size, vui::Color color) -> cx::Element {
    static constexpr PathCommand commands[] {
        { PathVerb::Move, { 7, 10 } },
        { PathVerb::Line, { 17, 10 } },
        { PathVerb::Line, { 12, 15 } },
        { PathVerb::Close },
    };
    static constexpr mat::IconPathSegment shape[] { { 0, slice<PathCommand>::from_array(commands), {} } };
    return mat::symbol({ slice<mat::IconPathSegment>::from_array(shape) }, size, color).unwrap();
}

auto selected_mark() -> mat::ButtonSlot {
    return mat::ButtonSlot { [](const mat::ButtonContentScope &scope) {
        static constexpr PathCommand commands[] {
            { PathVerb::Move, { 9.55, 18 } },
            { PathVerb::Line, { 3.85, 12.3 } },
            { PathVerb::Line, { 5.275, 10.875 } },
            { PathVerb::Line, { 9.55, 15.15 } },
            { PathVerb::Line, { 18.725, 5.975 } },
            { PathVerb::Line, { 20.15, 7.4 } },
            { PathVerb::Close },
        };
        static constexpr mat::IconPathSegment shape[] { { 0, slice<PathCommand>::from_array(commands), {} } };
        return mat::symbol({ slice<mat::IconPathSegment>::from_array(shape) }, scope.icon_size, scope.color).unwrap();
    } };
}

[[vui::compose]]
auto selector_row(ref<str> key, String label, ref<str> value, bool active, Index index, Index count,
                  cx::Action<void(ref<str>)> select, mat::ClickAction close)
    -> cx::Element {
    return mat::dropdown_menu_item(
               {
                   .label = rstd::move(label),
                   .on_click =
                       mat::ClickAction { [close, active, select, value = String::make(value)] {
                           close();
                           if (!active)
                               select(value.as_str());
                       } },
                   .selected = Some(bool(active)),
                   .position = { index, count },
                   .item_height = Some(Scalar(48)),
                   .selected_leading = Some(selected_mark()),
               })
        .key(cx::Key { key });
}

[[vui::compose]]
auto selectors(cx::NodeRef anchor, Dialog kind, DiscoverSnapshot::Ptr snapshot,
               Option<Arc<DiscoverSource>> source, const Option<DiscoverSortSelection> &selection,
               PluginTranslations::Ptr translations, const String &locale, const DiscoverPageInputs &inputs,
               DialogState dialog) -> cx::Element {
    const auto &data = *snapshot;
    Vec<cx::Element> rows;
    Index index {};
    const auto close = mat::ClickAction { [dialog] {
        (void)dialog.set(Dialog::None);
    } };
    if (kind == Dialog::Sources) {
        const auto count = Index(data.sources.len().to_primitive());
        for (const auto &candidate : data.sources.as_slice()) {
            const auto key = candidate->id.as_str();
            const auto scope = cx::group(cx::Key { key });
            rows.push(selector_row(key, candidate->label.clone(), key, key == data.source_id.as_str(), index++, count, inputs.select, close));
        }
    } else if (kind == Dialog::Sort && source) {
        const auto count = Index((*source)->sorts.len().to_primitive());
        for (const auto &group : (*source)->sorts.as_slice()) {
            const auto key = group.key.as_str();
            const auto scope = cx::group(cx::Key { key });
            const auto active = selection && selection->group == rstd::addressof(group);
            rows.push(selector_row(key, translations->translate(group.label, locale.as_str()), group.default_key(), active, index++, count, inputs.sort, close));
        }
    } else if (kind == Dialog::SortChoices && selection) {
        const auto &choices = selection->group->choices;
        const auto count = Index(choices.len().to_primitive());
        for (const auto &choice : choices.as_slice()) {
            const auto key = choice.key.as_str();
            const auto scope = cx::group(cx::Key { key });
            const auto active = selection->choice == rstd::addressof(choice);
            rows.push(selector_row(key, translations->translate(choice.label, locale.as_str()), key, active, index++, count, inputs.sort, close));
        }
    }
    auto group = mat::dropdown_menu_group({
        .items = rstd::move(rows),
        .options = { .item_spacing = 2 },
    });
    return mat::dropdown_menu({
        .expanded = true,
        .anchor = rstd::move(anchor),
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .content =
            [items = cx::column({ rstd::move(group) })] {
                return items;
            },
    });
}

struct ToolbarFields {
    bool search;
    // Room the actions next to the fields need to stay out of their overflow menu.
    Scalar reserve;

    auto measure(vui::LayoutMeasureContext &context, vui::LayoutConstraints limits) -> Result<Size, vui::UiError> {
        const auto count = context.child_count();
        const auto selectors = count - usize(search);
        const auto gaps = toolbar_gap * count.to_primitive();
        const auto budget = max(Scalar(0), limits.max_width.unwrap_or(0) - gaps);
        const auto search_share = search ? min(search_width, budget / (1 + selectors.to_primitive() * .75)) : 0;
        const auto share = selectors > usize() ? (budget - search_share) / selectors.to_primitive() : 0;

        // Reserve each selector's share before offering unused space to longer labels.
        Vec<Scalar> widths;
        Scalar spare = budget - search_share;
        for (usize i; i < selectors; ++i) {
            auto natural = context.measure_intrinsic_child(i);
            if (!natural)
                return Err(natural.unwrap_err());
            const auto width = min(share, natural->width);
            widths.push(Scalar(width));
            spare -= width;
        }
        Scalar used = gaps;
        for (usize i; i < count; ++i) {
            const auto width = i < selectors ? widths[i] : search_share;
            const auto limit = width + max(Scalar(0), spare);
            // The search field starts at search_width and takes the room the actions leave.
            const auto grow = max(Scalar(0), spare - reserve);
            const auto field = min(limit, max(min(search_width, limit), min(search_max_width, width + grow)));
            auto child = context.measure_child(i, i < selectors ? vui::LayoutConstraints { Some(Scalar(limit)), limits.max_height } : vui::LayoutConstraints { Some(Scalar(field)), limits.max_height, field });
            if (!child)
                return Err(child.unwrap_err());
            spare += width - child->width;
            used += child->width;
        }
        return Ok(Size { used, toolbar_height });
    }

    auto arrange(vui::LayoutArrangeContext &context, Size size) -> Result<empty, vui::UiError> {
        Scalar x {};
        for (usize i; i < context.child_count(); ++i) {
            auto child = context.desired_child(i);
            if (!child)
                return Err(child.unwrap_err());
            auto placed = context.arrange_child(i, { x, (size.height - child->height) / 2, child->width, child->height });
            if (!placed)
                return placed;
            x += child->width + toolbar_gap;
        }
        return Ok(empty {});
    }

    auto prepare(cx::PrepareContext &context, Option<vui::UiId> previous, vui::NodeStyle style)
        -> cx::ComposeResult<vui::UiNodeRef> {
        const auto node = previous ? context.edit().existing(*previous) : context.edit().create(vui::LayoutKind::Custom, style);
        context.style(node, style);
        context.edit().layout(node, *this);
        return Ok(node);
    }
};

[[vui::compose]]
auto selector_chip(String label, String name, cx::NodeRef anchor, DialogState dialog, Dialog open,
                   bool enabled = true) -> cx::Element {
    // The chip shows only the current choice; screen readers get what is being chosen as the name.
    auto semantics = name.is_empty() ? vui::SemanticsPatch {}
                                     : vui::SemanticsPatch { .label = Some(rstd::move(name)), .value = Some(label.clone()) };
    return mat::assist_chip(
               {
                   .label = rstd::move(label),
                   .on_click = mat::ClickAction { [dialog, open] {
                       (void)dialog.set(open);
                   } },
                   .enabled = enabled,
                   .content_padding = Some(vui::Insets { 12, 0, 8, 0 }),
                   .spacing = Some(Scalar(4)),
                   .trailing = Some(mat::ChipSlot { [](const mat::ChipContentScope &scope) {
                       return dropdown_mark(scope.icon_size, scope.color);
                   } }),
               })
        .reference(rstd::move(anchor))
        .modifier(cx::Modifier {}.then(cx::semantics(rstd::move(semantics))));
}

[[vui::compose]]
auto toolbar(Size size, DiscoverSnapshot::Ptr snapshot, const Option<Arc<DiscoverSource>> &source,
             const Option<DiscoverSortSelection> &selection, PluginTranslations::Ptr translations, const String &locale,
             const DiscoverPageInputs &inputs, DialogState dialog,
             const Option<cx::NodeRef> &source_anchor, const Option<cx::NodeRef> &sort_anchor,
             const Option<cx::NodeRef> &choice_anchor)
    -> cx::Element {
    const auto &data = *snapshot;
    const bool browse = source && !(*source)->needs_login;
    const auto *choice = selection ? selection->choice : nullptr;
    const bool search_shown = !data.artist_scoped || (source && (*source)->supports_search);
    const bool search_enabled = browse && (*source)->supports_search;
    Vec<cx::Element> fields;
    if (source_anchor) {
        fields.push(selector_chip(source ? (*source)->label.clone() : tr::source(),
                                  source ? tr::source() : String {},
                                  *source_anchor,
                                  dialog,
                                  Dialog::Sources)
                        .key(cx::Key { "discover-source"_str }));
    }
    if (sort_anchor) {
        auto label = selection ? translations->translate(selection->group->label, locale.as_str()) : tr::sort();
        fields.push(selector_chip(rstd::move(label), selection ? tr::sort() : String {}, *sort_anchor, dialog, Dialog::Sort, browse)
                        .key(cx::Key { "discover-sort"_str }));
    }
    if (choice_anchor && choice) {
        fields.push(selector_chip(translations->translate(choice->label, locale.as_str()),
                                  translations->translate(selection->group->label, locale.as_str()),
                                  *choice_anchor,
                                  dialog,
                                  Dialog::SortChoices,
                                  browse)
                        .key(cx::Key { "discover-sort-choice"_str }));
    }
    if (search_shown) {
        const auto edit = cx::remember_ref<vui::TextEdit>([initial = data.query.clone()] {
            return vui::TextEdit::create(initial.as_str()).unwrap();
        });
        const auto input = cx::require(edit.get());
        fields.push(
            mat::search_chip({
                                 .query = input->clone(),
                                 .placeholder = l10n::library::search_placeholder(),
                                 .semantic_label = tr::search(),
                                 .on_edit = Some(mat::SearchChipEditAction(inputs.search)),
                                 .edit_idle_ns = vui::Serial(1'000'000'000),
                                 .enabled = search_enabled,
                             })
                .hit_self(false)
                .key(cx::Key { "discover-search"_str }));
    }

    const bool filtered = !data.filters.required.is_empty() || !data.filters.excluded.is_empty();
    Vec<mat::ButtonGroupItem> actions;
    actions.push(library_toolbar_item(WallpaperToolbarIcon::ManageAccounts, l10n::manage::manage(), mat::ClickAction { [source = source.clone(), open_manage = inputs.open_manage] {
                                          if (source)
                                              open_manage((*source).clone());
                                      } },
                                      false,
                                      bool(source)));
    actions.push(library_toolbar_item(WallpaperToolbarIcon::Tweak, l10n::library::browse_tweak(), inputs.tweak, inputs.tweak_open));
    actions.push(library_toolbar_item(WallpaperToolbarIcon::Filter, tr::filters(), inputs.open_filters, filtered, browse && !(*source)->filters.is_empty()));
    actions.push(library_toolbar_item(WallpaperToolbarIcon::Refresh, tr::refresh(), inputs.refresh, false, browse && !data.loading));

    const auto reserve = Scalar(actions.len().to_primitive()) * (toolbar_height + toolbar_gap);
    const auto field_limit = max(Scalar(0), size.width - 2 * toolbar_inset - toolbar_height);
    auto modifier = cx::Modifier {}.size(size.width, toolbar_top + toolbar_height).padding(vui::Insets { toolbar_inset, toolbar_top, toolbar_inset, 0 });
    return cx::row({ .modifier = rstd::move(modifier), .hit_self = false }, [&](cx::RowScope &row) {
        row.add(cx::element(ToolbarFields { search_shown, reserve },
                            { .style = { .layout = { .max_width = Some(Scalar(field_limit)) }, .hit_self = false } },
                            rstd::move(fields)));
        row.add(cx::stack({ .modifier = row.weight(1), .hit_self = false },
                          { library_toolbar_actions(rstd::move(actions)) }));
    });
}

[[vui::compose]]
auto feedback_button(mat::ButtonSlots slots, mat::ClickAction clicked, mat::ButtonVariant variant)
    -> cx::Element {
    const auto theme = mat::current_theme();
    const auto metrics = mat::button_metrics(theme, mat::ButtonSize::Small, bool(slots.leading));
    auto style = mat::button_style(theme, variant);
    style.minimum_width = 64;
    style.container_height = metrics.height;
    style.minimum_interactive_size = metrics.height;
    style.content_padding = { 24, metrics.padding.top, 24, metrics.padding.bottom };
    style.outline_width = metrics.outline_width;
    return mat::button({
                           .label = rstd::move(slots.label),
                           .on_click = clicked,
                           .variant = variant,
                           .style = Some(rstd::move(style)),
                           .size = Some(mat::ButtonSize::Small),
                           .shapes = Some(mat::ButtonShapes(metrics.shapes)),
                           .leading = rstd::move(slots.leading),
                       })
        .align_x(Alignment::Center);
}

auto feedback_label(ref<str> value, const mat::Theme &theme, mat::TypographyRole role, bool centered,
                    Scalar width, Option<Index> limit = {}) -> cx::Element {
    Option<vui::TextFormatValue> style;
    if (!centered) {
        auto format = theme.typography.get(role).format();
        format.tab_stop_distance = Some(Scalar(80));
        style = Some(vui::TextFormatValue(format));
    }
    const auto color = role == mat::TypographyRole::TitleMedium ? theme.colors.on_surface : theme.colors.on_surface_variant;
    return mat::text({
        .value = String::make(value),
        .role = role,
        .color = Some(vui::Color(color)),
        .modifier = cx::Modifier {}.width(width),
        .alignment = Some(centered ? vui::TextAlignment::Center : vui::TextAlignment::Start),
        .max_lines = limit,
        .overflow = limit ? Some(vui::TextOverflow::Ellipsis) : None<vui::TextOverflow>(),
        .wrap = Some(centered ? vui::TextWrap::Word : vui::TextWrap::WordOrCharacter),
        .style = rstd::move(style),
    });
}

[[vui::compose]]
auto empty_feedback(Size size, DiscoverSnapshot::Ptr snapshot, const Option<Arc<DiscoverSource>> &source,
                    PluginTranslations::Ptr translations, ref<str> locale,
                    const DiscoverPageInputs &inputs) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto width = min(Scalar(420), max(Scalar(0), size.width - 48));
    const auto &data = *snapshot;
    Vec<cx::Element> content;
    const auto needs_login = source && (*source)->needs_login;
    if ((data.loading && !needs_login) || (!data.loaded && data.sources.is_empty() && data.error.is_empty())) {
        content.push(mat::loading_indicator({ .size = Some(Scalar(48)), .label = Some(tr::loading()), .active_size = Some(Scalar(40)), .fit = mat::LoadingIndicatorFit::Radial })
                         .align_x(Alignment::Center));
    } else if (needs_login) {
        const auto &provider = **source;
        const auto *action = provider.browse_login();
        auto title = action ? translations->translate(action->label, locale) : String {};
        auto hint = action ? translations->translate(action->browse_description, locale) : String {};
        if (hint.is_empty() && action)
            hint = translations->translate(action->description, locale);
        auto caption = action ? translations->translate(action->browse_label, locale) : String {};
        if (title.is_empty())
            title = l10n::manage::log_in_to(provider.display_name(*translations, locale).as_str());
        if (hint.is_empty())
            hint = l10n::manage::log_in_hint();
        if (caption.is_empty())
            caption = l10n::manage::log_in();
        content.push(icons::render(icons::person(), 40, theme.colors.on_surface_variant)
                         .align_x(Alignment::Center));
        content.push(feedback_label(title.as_str(), theme, mat::TypographyRole::TitleMedium, true, width));
        content.push(feedback_label(hint.as_str(), theme, mat::TypographyRole::BodyMedium, true, width, Some(Index(4))));
        if (action && action->kind == RemoteActionKind::Browser) {
            const auto &management = cx::read(inputs.management);
            const auto &preferences = cx::read(inputs.tweak_preferences);
            auto preferred = preferences->browser_helper(provider.id.as_str(), action->id.as_str());
            content.push(browser_login_button((*source).clone(), action->id.as_str(), rstd::move(caption), snapshot.clone(), translations.clone(), String::make(preferred), management->ready && !management->invoking && action->enabled, true, { inputs.invoke_browser, inputs.refresh_helpers, inputs.select_browser_helper }));
        } else {
            content.push(feedback_button({ .label = rstd::move(caption) }, mat::ClickAction { [provider = (*source).clone(), open_manage = inputs.open_manage] {
                                             open_manage(provider.clone());
                                         } },
                                         mat::ButtonVariant::FilledTonal));
        }
    } else if (!data.error.is_empty()) {
        const auto failure = cx::group(cx::Key { vui::Serial(data.search_error_serial.to_primitive()) });
        content.push(feedback_label(tr::load_failed().as_str(), theme, mat::TypographyRole::TitleMedium, true, width));
        content.push(feedback_button({ .label = tr::retry() }, inputs.retry, mat::ButtonVariant::Elevated));
        if (data.search_failed) {
            const auto expanded = cx::state(false);
            const auto show = expanded.get();
            content.push(feedback_button({ .label = tr::error_details(), .leading = Some(icons::slot(show ? icons::expand_less() : icons::expand_more())) },
                                         mat::ClickAction { [expanded, show] {
                                             (void)expanded.set(!show);
                                         } },
                                         mat::ButtonVariant::Text));
            if (show) {
                content.push(feedback_label(error_text(data.error.as_str()).as_str(), theme, mat::TypographyRole::BodySmall, false, width, Some(Index(12))));
                auto copy = feedback_button({ .label = tr::error_copy(), .leading = Some(icons::slot(icons::content_copy())) },
                                            mat::ClickAction { [] {} },
                                            mat::ButtonVariant::Text);
                content.push(cx::with_clipboard_write(rstd::move(copy), data.error.clone(), cx::ClipboardWriteCompletion { [copied = inputs.copied](Result<empty, vui::ClipboardError> result) {
                                                          if (result.is_ok())
                                                              copied();
                                                      } }));
            }
        }
    } else if (!source) {
        content.push(feedback_label(tr::unavailable().as_str(), theme, mat::TypographyRole::TitleMedium, true, width));
    } else {
        content.push(feedback_label(tr::empty().as_str(), theme, mat::TypographyRole::BodyLarge, true, width));
    }
    return cx::stack({ .modifier = cx::Modifier {}.size(size), .hit_self = false }, [&](cx::StackScope &pane) {
        pane.add(cx::column({ .modifier = pane.align(Alignment::Center, Alignment::Center).width(width),
                              .gap = 12,
                              .hit_self = false },
                            rstd::move(content)));
    });
}

} // namespace

export [[vui::compose]]
auto discover_page(Size size, const DiscoverPageInputs &inputs, const Option<DiscoverSnapshot::Row> &selected)
    -> cx::Element {
    if (size.width < 2 * inset || size.height < 120)
        return {};
    const auto snapshot = cx::snapshot(inputs.snapshot);
    const auto &data = snapshot.value();
    if (!data)
        return {};
    const auto artist_identity = cx::group(cx::Key { data->artist_id.as_str() });
    const auto source = source_for(*data);
    const auto selection = source ? (*source)->find_sort(data->sort_key.as_str()) : None<DiscoverSortSelection>();
    const auto translations = cx::snapshot(inputs.translations);
    const auto locale = cx::current_locale().message_locale;
    const bool has_rows = !data->rows.is_empty();
    const bool search_progress = has_rows && data->searching && size.width > 2 * toolbar_inset;
    const auto viewport = max(Scalar(0), size.height - toolbar_top - toolbar_height - (search_progress ? search_indicator_height : 0));
    const auto grid_key = rstd::format("discover-scroll/{}", data->source_id.as_str());
    const auto dialog_key = rstd::format("discover-dialog/{}", data->source_id.as_str());
    const auto grid = cx::remember_saveable_lazy_state(cx::Key { grid_key.as_str() });
    const auto dialog = cx::state(cx::Key { dialog_key.as_str() }, Dialog::None);
    Option<cx::NodeRef> source_anchor, sort_anchor, choice_anchor;
    if (!data->artist_scoped && data->sources.len() > usize(1))
        source_anchor.insert(cx::node());
    if (source && !(*source)->sorts.is_empty())
        sort_anchor.insert(cx::node());
    if (selection && selection->choice)
        choice_anchor.insert(cx::node());
    const auto shown = dialog.get();
    const auto scale = cx::read(inputs.scale);
    auto children = cx::elements({ toolbar(size, data.clone(), source, selection, translations.value().clone(), locale, inputs, dialog, source_anchor, sort_anchor, choice_anchor) });
    if (search_progress) {
        auto indicator = mat::linear_progress_indicator({ .extent = Some(Scalar(size.width - 2 * toolbar_inset)),
                                                          .thickness = Some(Scalar(search_indicator_height)),
                                                          .label = tr::loading() });
        children.push(rstd::move(indicator).align_x(Alignment::Center).key(cx::Key { "discover-search-progress"_str }));
    }
    if (has_rows) {
        const auto installations = cx::snapshot(inputs.installations);
        auto gallery = discover_gallery({ size.width, viewport }, data.clone(), grid, inputs.images, scale, inputs.more, inputs.open, installations.value().clone(), inputs.view_options, cx::read(inputs.tweak_preferences), selected);
        auto results = cx::stack({ .modifier = cx::Modifier {}.size(size.width, viewport), .hit_self = false },
                                 [&](cx::StackScope &pane) {
                                     pane.add(rstd::move(gallery));
                                     if (data->search_failed && !data->searching)
                                         pane.add(cx::column({ .modifier = pane.align(Alignment::Center, Alignment::End).padding(16),
                                                               .hit_self = false },
                                                             { feedback_button({ .label = tr::retry() }, inputs.retry, mat::ButtonVariant::Elevated) })
                                                      .key(cx::Key { "discover-retry"_str }));
                                 });
        children.push(rstd::move(results).key(cx::Key { "discover-results"_str }));
    } else {
        children.push(empty_feedback({ size.width, viewport }, data.clone(), source, translations.value().clone(), locale.as_str(), inputs));
    }
    auto page = cx::column({ .modifier = cx::Modifier {}.size(size), .hit_self = false }, rstd::move(children));
    Vec<cx::Element> overlays;
    if (shown != Dialog::None) {
        const auto scope = cx::group(cx::Key { vui::Serial(shown) });
        const auto &anchor = shown == Dialog::Sources ? source_anchor : shown == Dialog::Sort ? sort_anchor
                                                                                              : choice_anchor;
        if (anchor)
            overlays.push(selectors(*anchor, shown, data.clone(), source.clone(), selection, translations.value().clone(), locale, inputs, dialog));
    }
    return cx::window_popup_host(rstd::move(page), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
