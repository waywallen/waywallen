export module waywallen.vui_ui:library.detail_presets;
import :icons.slots;
import :l10n.detail_presets;
import :library.detail_feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::min;
using rstd::rc::make_rc;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Index;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx    = vui::compose;
namespace mat   = vui::material3;
namespace words = waywallen::vui_ui::l10n::detail_presets;

namespace waywallen::vui_ui
{
export struct WallpaperPresetMenu {
    cx::ContentFor<mat::ClickAction> entries;
    mat::ClickAction                load;
    bool                            enabled {};
};

export struct WallpaperPresetControls {
    Rc<WallpaperPresetMenu> menu;
    bool                    properties_blocked {};
};

export struct WallpaperPresetNotice {
    String message;
    bool   error {}, long_duration {};
};

namespace
{
using Command   = cx::Action<void(WallpaperPresetCommand)>;
using Notify    = cx::Action<void(WallpaperPresetNotice)>;
using Operation = WallpaperPresetOperation;
using Role      = mat::TypographyRole;

auto preset_controls_local() -> const cx::CompositionLocal<WallpaperPresetControls>& {
    static const auto local =
        cx::CompositionLocal<WallpaperPresetControls> { WallpaperPresetControls {} };
    return local;
}

enum class Page
{
    Closed,
    Manage,
    Save,
    Apply,
    Update,
    Rename,
    Delete
};

struct DialogState {
    cx::State<Page>   page;
    cx::State<i64>    item;
    cx::State<String> name, error;
    cx::State<u64>    form;
    cx::State<bool>   return_to_list;

    void open(Page operation, i64 id = {}, ref<str> caption = {}, bool back = false) const {
        (void)item.set(id);
        (void)name.set(String::make(caption));
        (void)error.set(String {});
        (void)return_to_list.set(back);
        (void)form.update([](u64 current) {
            return current + u64(1);
        });
        (void)page.set(operation);
    }

    void close() const { open(Page::Closed); }

    void finish(bool has_items) const {
        const auto back = vui::state::read(return_to_list.value());
        if (has_items && back && back->value())
            open(Page::Manage);
        else
            close();
    }
};

[[vui::compose]] auto title(Page page) -> String {
    switch (page) {
    case Page::Save: return words::save();
    case Page::Apply: return words::apply();
    case Page::Update: return words::update();
    case Page::Rename: return words::rename();
    case Page::Delete: return words::remove();
    case Page::Manage: return words::manage();
    case Page::Closed: return {};
    }
    return {};
}

[[vui::compose]] auto explanation(Page page, ref<str> name) -> String {
    switch (page) {
    case Page::Apply: return words::confirm_apply(name);
    case Page::Update: return words::confirm_update(name);
    case Page::Delete: return words::confirm_remove(name);
    default: return {};
    }
}

auto operation(Page page) -> Operation {
    switch (page) {
    case Page::Save: return Operation::Save;
    case Page::Apply: return Operation::Apply;
    case Page::Update: return Operation::Update;
    case Page::Rename: return Operation::Rename;
    case Page::Delete: return Operation::Delete;
    default: return Operation::List;
    }
}

auto body_text(ref<str> text, const mat::Theme& theme, bool error = false, bool single_line = false)
    -> cx::Element {
    auto format = theme.typography.get(Role::BodyMedium).format();
    format.wrap = single_line ? vui::TextWrap::None : vui::TextWrap::WordOrCharacter;
    if (single_line) {
        format.max_lines = 1;
        format.overflow  = vui::TextOverflow::Ellipsis;
    }
    return cx::text(text).format(format).color(error ? theme.colors.error
                                                     : theme.colors.on_surface);
}

[[vui::compose]]
auto icon_action(String caption, mat::VectorIcon glyph, mat::ClickAction action, bool enabled)
    -> cx::Element {
    const auto theme = mat::current_theme();
    auto       style = mat::icon_button_style(
        theme, mat::IconButtonVariant::Standard, mat::ButtonSize::ExtraSmall);
    style.minimum_interactive_size = 40;
    auto button = mat::icon_button({
                                       .label    = caption.clone(),
                                       .on_click = action,
                                       .enabled  = enabled,
                                       .size     = mat::ButtonSize::ExtraSmall,
                                       .style    = Some(style),
                                       .content  = icons::slot(glyph),
                                   })
                      .style(NodeStyleBuilder {}.vertical(Alignment::Center).build());
    return mat::tooltip_box({
        .anchor  = rstd::move(button),
        .options = { .passive_hover = true },
        .content = mat::TooltipContent { [caption = rstd::move(caption)](const mat::TooltipScope&) {
            return mat::plain_tooltip({ .label = caption.clone() });
        } },
    });
}

[[vui::compose]]
auto management_list(WallpaperPresetView::Ptr view, const DialogState& dialog, bool ready,
                     bool busy) -> cx::Element {
    const auto       theme = mat::current_theme();
    Vec<cx::Element> rows;
    for (const auto& item : view->items) {
        const auto key    = cx::group(cx::Key { vui::Serial(item.id.to_primitive()) });
        auto       action = [&](Page page) {
            return mat::ClickAction { [dialog, page, id = item.id, caption = item.name.clone()] {
                dialog.open(page, id, caption.as_str(), true);
            } };
        };
        rows.push(
            cx::Row {
                body_text(item.name.as_str(), theme, false, true)
                    .style(NodeStyleBuilder {}.vertical(Alignment::Center).build())
                    .weight(1),
                icon_action(words::update_current(),
                            icons::update(),
                            action(Page::Update),
                            ready && ! busy),
                icon_action(words::rename(), icons::edit(), action(Page::Rename), ! busy),
                icon_action(words::remove(), icons::icon_delete(), action(Page::Delete), ! busy),
            }
                .style(
                    NodeStyleBuilder {}.height(40).horizontal(Alignment::Stretch).gap(4).build()));
    }
    const auto height = min(Scalar(240), Scalar(rows.len().to_primitive()) * 40);
    const auto anchor = cx::node();
    auto       viewport =
        cx::scroll_view(cx::column(rstd::move(rows)),
                        { .motion          = { .enabled = true, .synchronous_drag = true },
                          .viewport_layout = { .fit_width = true } })
            .style(NodeStyleBuilder {}.height(height).horizontal(Alignment::Stretch).build())
            .reference(anchor);
    return mat::interactive_scrollbar({ .viewport = rstd::move(viewport), .scroll = anchor });
}

[[vui::compose]]
auto naming_field(Rc<vui::TextEdit> editor, mat::ClickAction submit, bool busy) -> cx::Element {
    return mat::text_field({
                               .model       = editor->clone(),
                               .placeholder = words::preset_name(),
                               .on_submit   = Some(
                                   cx::TextFieldSubmitAction { [submit](const vui::TextEditState&) {
                                       submit();
                                   } }),
                               .variant = mat::TextFieldVariant::Outlined,
                               .enabled = ! busy,
                               .input   = { .propagate_escape = true },
                               .size    = mat::TextFieldSize::ExtraSmall,
                           })
        .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build());
}

[[vui::compose]]
auto preset_dialog(WallpaperPresetView::Ptr view, const DialogState& dialog, Page page, bool ready,
                   bool busy, Command send, mat::ClickAction refresh) -> cx::Element {
    const auto theme       = mat::current_theme();
    const bool manage      = page == Page::Manage;
    const bool naming      = page == Page::Save || page == Page::Rename;
    const bool uses_values = page == Page::Save || page == Page::Apply || page == Page::Update;
    const auto item        = dialog.item.get();
    const auto name        = dialog.name.get();
    auto       edit_slot   = Rc<vui::TextEdit> {};
    bool       valid_name  = true;
    if (naming) {
        const auto remembered = cx::remember_ref<Rc<vui::TextEdit>>([seed = name.clone(), page] {
            auto editor = vui::TextEdit::create(page == Page::Rename ? seed.as_str() : ""_str).unwrap();
            if (page == Page::Rename) (void)editor.select_all();
            return make_rc<vui::TextEdit>(rstd::move(editor));
        });
        edit_slot             = cx::require(remembered.get())->clone();
        const auto draft      = cx::snapshot(edit_slot->value());
        const auto text       = draft.value().text.text().trim();
        valid_name            = ! draft.value().composing && ! text.is_empty() &&
                                (page != Page::Rename || text != name.as_str());
    }
    const bool can_submit = ! manage && ! busy && (! uses_values || ready) && valid_name &&
                            (page == Page::Save || item > i64());
    auto       cancel = mat::ClickAction { [dialog, has_items = ! view->items.is_empty(), busy] {
        if (! busy) dialog.finish(has_items);
    } };
    auto submit =
        mat::ClickAction { [dialog, can_submit, page, item, editor = edit_slot.clone(), send] {
            if (! can_submit) return;
            String value;
            if (editor) {
                const auto draft = vui::state::read(editor->value());
                if (! draft || draft->value().composing ||
                    draft->value().text.text().trim().is_empty())
                    return;
                value = String::make(draft->value().text.text().trim());
            }
            (void)dialog.error.set(String {});
            send({ .operation = operation(page),
                   .preset_id = item,
                   .name      = rstd::move(value),
                   .overwrite = page == Page::Apply });
        } };
    Vec<cx::Element> content;
    const auto       error = cx::snapshot(dialog.error.value());
    if (! error.value().is_empty()) content.push(body_text(error.value().as_str(), theme, true));
    if (manage)
        content.push(management_list(view.clone(), dialog, ready, busy));
    else if (naming)
        content.push(naming_field(rstd::move(edit_slot), submit, busy));
    else
        content.push(body_text(explanation(page, name.as_str()).as_str(), theme));
    if (! ready && ! busy)
        content.push(mat::button({
            .label    = words::refresh(),
            .on_click = refresh,
            .variant  = mat::ButtonVariant::Filled,
        }));
    auto body    = cx::column(rstd::move(content)).gap(8);
    auto caption = title(page);
    auto                affirmative = manage ? mat::button({
                                                   .label    = words::close(),
                                                   .on_click = cancel,
                                                   .enabled  = ! busy,
                                                   .variant  = mat::ButtonVariant::Text,
                                               })
                                             : mat::button({
                                                   .label    = caption.clone(),
                                                   .on_click = submit,
                                                   .enabled  = can_submit,
                                                   .variant  = mat::ButtonVariant::Text,
                                               });
    cx::OptionalContent dismiss;
    if (! manage)
        dismiss = [cancel, busy] {
            return mat::button({
                .label    = words::cancel(),
                .on_click = cancel,
                .enabled  = ! busy,
                .variant  = mat::ButtonVariant::Text,
            });
        };
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [dialog, busy](vui::PopupCloseReason) {
                if (! busy) dialog.close();
            } },
        .options = { .escape = busy ? vui::EscapePolicy::Ignore : vui::EscapePolicy::RequestClose,
                     .outside_press = vui::OutsidePressPolicy::Ignore,
                     .width         = manage ? Some(Scalar(380)) : Some(Scalar(320)) },
        .title   = Some(mat::DialogSlot {
            [caption = rstd::move(caption)](const mat::DialogContentStyle& style) {
                return cx::text(caption.as_str()).format(style.text.view()).color(style.color);
            } }),
        .content = Some(mat::DialogSlot { [body](const mat::DialogContentStyle&) {
            return body;
        } }),
        .dismiss_button = rstd::move(dismiss),
        .confirm_button =
            [item = rstd::move(affirmative)] {
                return item;
            },
    });
}

auto preset_menu_entries(WallpaperPresetView::Ptr view, const DialogState& dialog, bool ready,
                         bool busy, Command send) -> cx::ContentFor<mat::ClickAction> {
    return cx::ContentFor<mat::ClickAction> {
        [view = rstd::move(view), dialog, ready, busy, send] [[vui::compose]] (mat::ClickAction dismiss) {
            Vec<cx::Element> items;
            if (busy || ! view->loaded || view->list_failed) {
                const bool retry = ! busy && view->list_failed;
                items.push(mat::dropdown_menu_item({
                    .label    = retry ? words::retry() : words::loading(),
                    .on_click = mat::ClickAction { [send] {
                        send({ .operation = Operation::List });
                    } },
                    .enabled  = retry,
                }));
            } else {
                const auto count = Index(view->items.len().to_primitive());
                for (Index i {}; i < count; ++i) {
                    const auto& item  = view->items[usize(i)];
                    const auto  group = cx::group(cx::Key { vui::Serial(item.id.to_primitive()) });
                    items.push(mat::dropdown_menu_item({
                        .label    = item.name.clone(),
                        .on_click = mat::ClickAction { [send, dismiss, id = item.id] {
                            dismiss();
                            send({ .operation = Operation::Apply, .preset_id = id });
                        } },
                        .enabled  = ready,
                        .position = { i, count },
                    }));
                }
                if (count) items.push(mat::dropdown_menu_divider());
                items.push(mat::dropdown_menu_item({
                    .label    = words::menu_save(),
                    .on_click = mat::ClickAction { [dismiss, dialog] {
                        dismiss();
                        dialog.open(Page::Save);
                    } },
                    .enabled  = ready,
                    .leading  = Some(icons::slot(icons::save())),
                }));
                if (count)
                    items.push(mat::dropdown_menu_item({
                        .label    = words::menu_manage(),
                        .on_click = mat::ClickAction { [dismiss, dialog] {
                            dismiss();
                            dialog.open(Page::Manage);
                        } },
                        .leading  = Some(icons::slot(icons::settings())),
                    }));
            }
            return mat::dropdown_menu_group({ .items = rstd::move(items) });
        } };
}
} // namespace

export [[vui::compose]] auto current_wallpaper_preset_controls() -> WallpaperPresetControls {
    return cx::read(preset_controls_local());
}

export [[vui::compose]]
auto wallpaper_preset_trigger(const WallpaperPresetMenu& menu, cx::State<bool> expanded,
                              bool open) -> cx::Element {
    const auto anchor = cx::node();
    const auto dismiss = mat::ClickAction { [expanded] { (void)expanded.set(false); } };
    auto       trigger =
        mat::assist_chip(
            {
                .label                    = words::presets(),
                .on_click                 = mat::ClickAction { [expanded, load = menu.load] {
                    const auto current = vui::state::read(expanded.value());
                    if (! current) return;
                    const bool opening = ! current->value();
                    (void)expanded.set(opening);
                    if (opening) load();
                } },
                .enabled                  = menu.enabled,
                .spacing                  = Some(Scalar(4)),
                .minimum_interactive_size = Some(Scalar(32)),
                .trailing = Some(mat::ChipSlot { [](const mat::ChipContentScope& scope) {
                    return icons::render(icons::arrow_drop_down(), scope.icon_size, scope.color);
                } }),
            })
            .reference(anchor);
    auto entries = cx::Content { [items = menu.entries, dismiss] [[vui::compose]] {
        return items(dismiss);
    } };
    return mat::hosted_dropdown_menu({
        .expanded           = open,
        .anchor             = anchor,
        .on_dismiss_request = dismiss,
        .options            = { .max_height                  = Some(Scalar(360)),
                                .max_width                   = Some(Scalar(260)),
                                .outside_press_anchor_inside = true },
        .body               = rstd::move(trigger),
        .content            = rstd::move(entries),
    });
}

export [[vui::compose]]
auto detail_presets(DetailSnapshot::Ptr state, bool active, bool connected, Command send,
                    mat::ClickAction refresh, Notify notice, cx::Content content) -> cx::Element {
    WallpaperPresetControls controls {};
    Vec<cx::Element>        overlays;
    if (active && state->row) {
        const auto        key = cx::group(cx::Key { vui::Serial(state->selection.to_primitive()) });
        const auto        view     = state->presets.clone();
        const auto        pending  = cx::state(false);
        const auto        handled  = cx::state(view->receipt ? view->receipt->serial : u64());
        const DialogState dialog { cx::state(Page::Closed), cx::state(i64()), cx::state(String {}),
                                   cx::state(String {}),    cx::state(u64()), cx::state(false) };
        const auto        page   = dialog.page.get();
        const auto        serial = dialog.form.get();
        const bool        busy   = view->busy || pending.get();
        const bool        ready =
            connected && state->loaded && ! state->loading && state->error.is_empty();
        if (view->receipt && view->receipt->serial != handled.get()) {
            auto caption = view->receipt->succeeded ? (view->receipt->renderer_update_failed
                                                           ? words::applied_renderer_failed()
                                                           : words::applied())
                           : view->receipt->error.is_empty() ? words::failed()
                                                             : view->receipt->error.clone();
            cx::on_commit(
                [view = view.clone(),
                 dialog,
                 handled,
                 pending,
                 notice,
                 caption = rstd::move(caption)](cx::CommittedContext&) -> cx::ComposeResult<empty> {
                    const auto& receipt = *view->receipt;
                    (void)pending.set(false);
                    if (receipt.operation != Operation::List) {
                        const auto current    = vui::state::read(dialog.page.value());
                        const bool has_dialog = current && current->value() != Page::Closed;
                        if (! receipt.succeeded) {
                            if (has_dialog)
                                (void)dialog.error.set(caption.clone());
                            else
                                notice({ .message       = caption.clone(),
                                         .error         = true,
                                         .long_duration = true });
                        } else if (receipt.operation == Operation::Apply &&
                                   receipt.confirmation_required) {
                            for (const auto& item : view->items)
                                if (item.id == receipt.preset_id) {
                                    dialog.open(Page::Apply, item.id, item.name.as_str());
                                    break;
                                }
                        } else {
                            if (receipt.operation == Operation::Apply)
                                notice({ .message       = caption.clone(),
                                         .long_duration = receipt.renderer_update_failed });
                            if (has_dialog) dialog.finish(! view->items.is_empty());
                        }
                    }
                    return handled.set(receipt.serial);
                });
        }
        const auto request =
            Command { [connected, pending, busy, send](WallpaperPresetCommand command) {
                const auto in_flight = vui::state::read(pending.value());
                if (! connected || busy || ! in_flight || in_flight->value()) return;
                (void)pending.set(true);
                send(rstd::move(command));
            } };
        controls = WallpaperPresetControls {
            make_rc<WallpaperPresetMenu>(WallpaperPresetMenu {
                preset_menu_entries(view.clone(), dialog, ready, busy, request),
                mat::ClickAction { [request] { request({ .operation = Operation::List }); } },
                ready && !busy && page == Page::Closed }),
            busy || page != Page::Closed };
        if (page != Page::Closed && connected) {
            overlays.push(
                mat::tooltip_host(
                    {
                        .content =
                            cx::Content {
                                [view = view.clone(), dialog, page, ready, busy, request, refresh]
                                [[vui::compose]] {
                                    return preset_dialog(
                                        view.clone(), dialog, page, ready, busy, request, refresh);
                                } },
                    })
                    .key(cx::Key { vui::Serial(serial.to_primitive()) }));
        }
    }
    auto body = cx::provide({ preset_controls_local().provides(rstd::move(controls)) },
                            rstd::move(content));
    return cx::window_popup_host(rstd::move(body), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
