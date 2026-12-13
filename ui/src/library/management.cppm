export module waywallen.vui_ui:library.management;
import :backend.plugin_translation;
import :desktop.external_link;
import :l10n.library;
import :library.filter_settings;
import :icons.slots;
import :library.management_state;
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::make_rc;
using rstd::rc::Rc;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using ChooseLibraryFolder = cx::Action<cx::EffectLease(String, cx::Action<void(String)>)>;

export struct LibraryManagementInputs {
    vui::state::Value<LibraryManagementSnapshot::Ptr> snapshot;
    vui::state::Value<BrowserFilterSnapshot::Ptr> browser;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<u64(LibraryManagementIntent)> submit;
    cx::Action<void(i64)> toggle_hidden;
    cx::Action<void(String)> open_folder;
    cx::Action<void(String)> notify;
    Rc<const ChooseLibraryFolder> choose_folder;
};

namespace {
namespace words = l10n::library;
using Operation = LibraryManagementOperation;
using ReceiveText = cx::Action<void(String)>;
using StoreSetting = cx::Action<void(ref<str>, ref<str>)>;

struct Route {
    bool adding {};
    Option<LibraryManagementEntry::Ptr> editing;

    Route() = default;
    Route(bool add, Option<LibraryManagementEntry::Ptr> edit = {}) : adding(add), editing(rstd::move(edit)) {}
    Route(const Route &other) : adding(other.adding), editing(other.editing.clone()) {}
    auto operator==(const Route &other) const -> bool {
        return adding == other.adding && bool(editing) == bool(other.editing) &&
               (!editing || LibraryManagementEntry::Ptr::ptr_eq(*editing, *other.editing));
    }
};

struct Draft {
    LibraryManagementValues values = LibraryManagementValues::make();
    u64 revision {};
};

struct FolderChoice {
    cx::EffectLease request;
    u64 generation {};
    bool active {};
};

auto folder_activity(Rc<FolderChoice> page) -> cx::ActivePageEffect {
    return cx::ActivePageEffect { [page](cx::CommittedContext &) mutable -> cx::ComposeResult<cx::EffectLease> {
        page.get()->active = true;
        return Ok(cx::EffectLease([page]() mutable {
            page.get()->active = false;
            ++page.get()->generation;
            page.get()->request.close();
        }));
    } };
}

void choose_folder(String title, const Rc<const ChooseLibraryFolder> &picker, Rc<FolderChoice> page,
                   ReceiveText receive) {
    if (!picker || !page->active)
        return;
    const auto generation = ++page.get()->generation;
    page.get()->request.close();
    page.get()->request = (*picker)(rstd::move(title),
                                    ReceiveText { [owner = page.downgrade(), generation, receive](String path) {
                                        auto page = owner.upgrade();
                                        if (!page || !(*page)->active || (*page)->generation != generation)
                                            return;
                                        receive(rstd::move(path));
                                    } });
}

auto stretch() -> vui::LayoutStyle { return { .horizontal = Alignment::Stretch }; }

auto label(ref<str> value, mat::TypographyRole role, vui::Color color, const mat::Theme &theme) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(value).format(format).color(color);
}

auto spacer(Scalar height) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.height(height).hit_self(false).build());
}

[[vui::compose]]
auto action_button(String caption, mat::VectorIcon glyph, mat::ClickAction click, bool enabled = true, bool filled = false)
    -> cx::Element {
    return mat::tooltip_box({
        .anchor = mat::icon_button({
            .label = caption.clone(),
            .on_click = click,
            .enabled = enabled,
            .content = icons::slot(glyph, filled),
        }),
        .content = mat::TooltipContent { [caption = rstd::move(caption)] [[vui::compose]] (
                                             const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = caption.clone() });
        } },
    });
}

[[vui::compose]]
auto header(String title, mat::ClickAction back, Option<mat::ButtonSlot> actions = {}) -> cx::Element {
    const auto theme = mat::current_theme();
    return mat::top_app_bar({
        .title = rstd::move(title),
        .options = { .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [back](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = words::back(),
                .on_click = back,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
        .actions = rstd::move(actions),
    });
}

[[vui::compose]]
auto body_scroll(cx::Element child, Scalar side, Scalar top, Scalar bottom, bool compact) -> cx::Element {
    const auto edge = [side] {
        return cx::native(vui::LayoutKind::Leaf)
            .style(NodeStyleBuilder {}.width(side).hit_self(false).build());
    };
    auto inner = cx::Column { spacer(top), rstd::move(child), spacer(bottom) }.layout(stretch()).weight(1);
    return cx::scroll_view(cx::Row { edge(), rstd::move(inner), edge() }.layout(stretch()),
                           { .motion = { .enabled = true, .synchronous_drag = true },
                             .viewport_layout = { .fit_width = true, .fit_height = !compact } })
        .layout(stretch());
}

auto hidden_in(slice<i64> hidden, i64 id) -> bool {
    for (auto candidate : hidden)
        if (candidate == id)
            return true;
    return false;
}

[[vui::compose]]
auto library_row(LibraryManagementEntry::Ptr entry, const LibraryManagementInputs &inputs,
                 bool hidden, bool visibility_ready, bool relocate_ready, bool remove_ready, bool edit_ready,
                 cx::State<Route> route, Rc<FolderChoice> folder) -> cx::Element {
    const auto theme = mat::current_theme();
    auto colors = mat::list_item_colors(theme);
    colors.normal.container = theme.colors.surface_container;
    auto shapes = mat::list_item_shapes(theme);
    shapes.normal = shapes.hovered = shapes.pressed = mat::ShapeSpec::rounded(8);
    const bool can_pick = bool(inputs.choose_folder);
    auto uri = containing_folder_uri(entry->path.as_str(), true);
    const auto can_open = uri.is_some();
    auto slots = mat::ListItemArgs {
        .headline = entry->name.clone(),
        .supporting = words::manage_plugin(entry->plugin.as_str()),
        .leading = Some(mat::ListItemSlot { [](const mat::ListItemScope &scope) {
            return icons::render(icons::folder(), 24, scope.color);
        } }),
        .trailing = Some(mat::ListItemSlot { [entry = entry.clone(),
                                              inputs,
                                              folder,
                                              hidden,
                                              visibility_ready,
                                              relocate_ready,
                                              remove_ready,
                                              can_pick,
                                              can_open,
                                              folder_uri =
                                                  make_rc<String>(rstd::move(uri).unwrap_or(
                                                      String {}))] [[vui::compose]] (
                                                 const mat::ListItemScope &) {
            return cx::Row {
                action_button(
                    words::manage_change_folder(),
                    icons::folder(),
                    mat::ClickAction { [inputs, folder, id = entry->id, words = words::messages()] {
                        choose_folder(words.manage_choose_folder(),
                                      inputs.choose_folder,
                                      folder,
                                      ReceiveText { [submit = inputs.submit, id](String path) {
                                          (void)submit({ .operation = Operation::Relocate,
                                                         .id = id,
                                                         .path = rstd::move(path) });
                                      } });
                    } },
                    relocate_ready && can_pick),
                action_button(words::manage_open_folder(),
                              icons::folder_open(),
                              mat::ClickAction { [open = inputs.open_folder, folder_uri] {
                                  if (folder_uri)
                                      open(folder_uri->clone());
                              } },
                              can_open),
                action_button(hidden ? words::manage_show_source() : words::manage_hide_source(),
                              hidden ? icons::visibility_off() : icons::visibility(),
                              mat::ClickAction { [toggle = inputs.toggle_hidden, id = entry->id] {
                                  toggle(id);
                              } },
                              visibility_ready),
                action_button(words::manage_remove(),
                              icons::icon_delete(),
                              mat::ClickAction { [submit = inputs.submit, id = entry->id] {
                                  (void)submit({ .operation = Operation::Remove, .id = id });
                              } },
                              remove_ready),
            }
                .hit_self(false);
        } }),
        .footer = Some(mat::ListItemSlot { [entry = entry.clone(), theme] [[vui::compose]] (
                                               const mat::ListItemScope &scope) {
            auto inset = cx::native(vui::LayoutKind::Leaf)
                             .style(NodeStyleBuilder {}.width(40).hit_self(false).build());
            return cx::Row { rstd::move(inset), label(entry->path.as_str(), mat::TypographyRole::BodyMedium, scope.color, theme).weight(1) }.layout(stretch());
        } }),
        .content = Some(
            mat::ListItemSlot { [entry = entry.clone(), theme](const mat::ListItemScope &scope) {
                auto format = theme.typography.get(mat::TypographyRole::BodyLarge).format();
                format.wrap = vui::TextWrap::WordOrCharacter;
                format.max_lines = 3;
                format.overflow = vui::TextOverflow::Ellipsis;
                return cx::text(entry->name.as_str()).format(format).color(scope.color);
            } }),
    };
    slots.on_click = mat::ClickAction { [route, entry = entry.clone(), edit_ready] {
        if (edit_ready)
            (void)route.set(Route { false, Some(entry.clone()) });
    } };
    slots.colors = Some(rstd::move(colors));
    slots.shapes = Some(rstd::move(shapes));
    return mat::list_item(rstd::move(slots)).layout(stretch());
}

[[vui::compose]]
auto manager_rows(const LibraryManagementInputs &inputs, cx::State<Route> route, bool compact) -> cx::Element {
    const auto view = cx::read(inputs.snapshot);
    const auto browser = cx::read(inputs.browser);
    const auto theme = mat::current_theme();
    const auto state_ready = browser->loaded && !browser->saving;
    const auto hidden = browser->hidden_libraries();
    const auto folder = *cx::require(cx::remember_ref<Rc<FolderChoice>>([] {
                                         return make_rc<FolderChoice>();
                                     }).get());
    cx::on_page_active({}, folder_activity(folder));
    Vec<cx::Element> rows;
    for (const auto &entry : view->libraries) {
        const auto key = cx::group(cx::Key { vui::Serial(entry->id.to_primitive()) });
        rows.push(library_row(entry.clone(), inputs, hidden_in(hidden, entry->id), state_ready, view->connected && !view->busy(Operation::Relocate), view->connected && !view->busy(Operation::Remove), view->connected && !view->busy(Operation::Remove) && !view->loading_sources, route, folder));
    }
    if (view->initialized && browser->loaded)
        for (auto id : hidden) {
            bool present {};
            for (const auto &entry : view->libraries)
                if (entry->id == id) {
                    present = true;
                    break;
                }
            if (present)
                continue;
            const auto key = cx::group(cx::Key { vui::Serial(id.to_primitive()) });
            rows.push(
                mat::list_item(
                    {
                        .headline = words::manage_gone(id),
                        .trailing = Some(mat::ListItemSlot {
                            [toggle = inputs.toggle_hidden, id, state_ready] [[vui::compose]] (
                                const mat::ListItemScope &) {
                                return action_button(words::manage_clear_hidden(),
                                                     icons::close(),
                                                     mat::ClickAction { [toggle, id] {
                                                         toggle(id);
                                                     } },
                                                     state_ready);
                            } }),
                    })
                    .layout(stretch()));
        }
    if (view->initialized && rows.is_empty())
        rows.push(label(words::manage_no_libraries().as_str(), mat::TypographyRole::BodyMedium, theme.colors.on_surface_variant, theme).layout({ .horizontal = Alignment::Center }));
    return body_scroll(cx::column(rstd::move(rows)).layout({ .gap = 8, .horizontal = Alignment::Stretch }),
                       12,
                       8,
                       8,
                       compact);
}

[[vui::compose]]
auto watch_list_receipt(const LibraryManagementInputs &inputs, Operation operation) -> cx::Element {
    const auto &view = cx::read(inputs.snapshot);
    auto receipt = view->receipt(operation);
    auto handled = cx::state(receipt ? (*receipt)->ticket : u64());
    if (!receipt || handled.get() == (*receipt)->ticket)
        return {};
    cx::on_commit([handled,
                   operation,
                   result = (*receipt).clone(),
                   notify = inputs.notify,
                   words = words::messages()](cx::CommittedContext &) -> cx::ComposeResult<empty> {
        if (!result->accepted && !result->error.is_empty())
            notify(result->error.clone());
        if (result->accepted && operation == Operation::AutoDetect && result->added == usize())
            notify(words.manage_no_new());
        return handled.set(result->ticket);
    });
    return {};
}

[[vui::compose]]
auto manager_page(const LibraryManagementInputs &inputs, cx::State<Route> route, mat::ClickAction close, bool compact)
    -> cx::Element {
    const auto &view = cx::read(inputs.snapshot);
    const bool detect_enabled = view->connected && !view->busy(Operation::AutoDetect);
    auto toolbar = mat::ButtonSlot { [route, submit = inputs.submit, detect_enabled] [[vui::compose]] (const mat::ButtonContentScope &) {
        return cx::Row {
            action_button(words::manage_detect(), icons::image_search(), mat::ClickAction { [submit] {
                              (void)submit({ .operation = Operation::AutoDetect });
                          } },
                          detect_enabled),
            action_button(words::manage_add_action(), icons::add(), mat::ClickAction { [route] {
                              (void)route.set(Route { true });
                          } }),
        }
            .hit_self(false);
    } };
    return cx::Column { watch_list_receipt(inputs, Operation::AutoDetect), watch_list_receipt(inputs, Operation::Remove), watch_list_receipt(inputs, Operation::Relocate), header(words::manage_title(), close, Some(rstd::move(toolbar))), manager_rows(inputs, route, compact) }.layout(stretch());
}

auto setting_value(const Draft &state, const LibraryManagementSetting &setting) -> ref<str> {
    auto value = state.values.get(setting.key);
    return value ? (*value)->as_str() : setting.default_value.as_str();
}

[[vui::compose]]
auto setting_text_input(String value, String title, String key, StoreSetting save, bool enabled) -> cx::Element {
    const auto remembered = cx::remember_ref<vui::TextEdit>([initial = value.clone()] {
        return vui::TextEdit::create(initial.as_str()).unwrap();
    });
    const auto model = cx::require(remembered.get());
    const auto model_state = cx::snapshot(model->value());
    const auto &editor = model_state.value();
    if (!editor.composing && editor.text.text() != value.as_str()) {
        cx::on_commit([save, key = key.clone(), text = String::make(editor.text.text())](cx::CommittedContext &) -> cx::ComposeResult<empty> {
            save(key.as_str(), text.as_str());
            return Ok(empty {});
        });
    }
    return mat::text_field({
                               .model = model->clone(),
                               .placeholder = rstd::move(title),
                               .variant = mat::TextFieldVariant::Outlined,
                               .enabled = enabled,
                               .size = mat::TextFieldSize::ExtraSmall,
                           })
        .layout(stretch());
}

[[vui::compose]]
auto setting_fields(Option<LibraryManagementSource::Ptr> source, Rc<const Draft> state, StoreSetting save,
                    PluginTranslations::Ptr translations, String locale, vui::state::Value<u64> revision,
                    bool enabled) -> cx::Element {
    if (!source)
        return {};
    (void)cx::snapshot(revision);
    const auto theme = mat::current_theme();
    Vec<cx::Element> items;
    for (const auto &entry : (*source)->settings) {
        const auto row = cx::group(cx::Key { entry.key.as_str() });
        auto title = translations->translate(entry.label, locale.as_str());
        auto description = translations->translate(entry.description, locale.as_str());
        if (title.is_empty())
            title = entry.key.clone();
        auto value = setting_value(*state, entry);
        cx::Element field;
        if (!entry.choices.is_empty()) {
            Vec<mat::ComboBoxItem> choices;
            Option<cx::Key> selected;
            usize index {};
            Vec<String> keys;
            for (const auto &choice : entry.choices) {
                auto name = index < entry.choice_labels.len() ? translations->translate(entry.choice_labels[index], locale.as_str())
                                                              : String {};
                if (name.is_empty())
                    name = choice.clone();
                if (choice.as_str() == value)
                    selected = Some(cx::Key { choice.as_str() });
                choices.push({ cx::Key { choice.as_str() }, rstd::move(name) });
                keys.push(choice.clone());
                ++index;
            }
            if (!selected)
                selected = Some(cx::Key { entry.choices[usize()].as_str() });
            field = mat::combo_box({
                                       .label = title.clone(),
                                       .items = rstd::move(choices),
                                       .selected = rstd::move(selected),
                                       .on_selected =
                                           cx::Action<void(cx::Key)> {
                                               [key = entry.key.clone(),
                                                keys = make_rc<Vec<String>>(rstd::move(keys)),
                                                save](cx::Key choice) {
                                                   for (const auto &value : *keys)
                                                       if (choice == cx::Key { value.as_str() }) {
                                                           save(key.as_str(), value.as_str());
                                                           break;
                                                       }
                                               } },
                                       .enabled = enabled,
                                       .show_label = false,
                                   })
                        .layout(stretch());
        } else if (entry.type == control::E_SettingValueType::v_SETTING_VALUE_TYPE_BOOL) {
            field = mat::switch_control({
                .label = title.clone(),
                .checked = value == "true"_str,
                .on_change = cx::Action<void(bool)> { [key = entry.key.clone(), save](bool next) {
                    save(key.as_str(), next ? "true"_str : "false"_str);
                } },
                .enabled = enabled,
            });
        } else
            field = setting_text_input(String::make(value), title.clone(), entry.key.clone(), save, enabled);
        items.push(cx::Column { label(title.as_str(), mat::TypographyRole::TitleSmall, theme.colors.on_surface, theme),
                                rstd::move(field),
                                description.is_empty() ? cx::Element {} : label(description.as_str(), mat::TypographyRole::BodySmall, theme.colors.on_surface_variant, theme) }
                       .layout({ .gap = 4, .horizontal = Alignment::Stretch }));
    }
    return cx::column(rstd::move(items)).layout(stretch());
}

[[vui::compose]]
auto form_fields(const LibraryManagementInputs &inputs, bool compact, mat::ClickAction done,
                 const Option<LibraryManagementEntry::Ptr> &editing) -> cx::Element {
    const bool adding = !editing;
    const auto operation = adding ? Operation::Add : Operation::Edit;
    const auto &view = cx::read(inputs.snapshot);
    const auto &translations = cx::read(inputs.translations);
    const auto locale = cx::current_locale().message_locale;
    const auto theme = mat::current_theme();
    auto chosen = cx::state(editing ? (*editing)->plugin.clone() : String {});
    const auto selected = chosen.get();
    auto source = view->source(selected.as_str());
    const auto path = cx::require(cx::remember_ref<vui::TextEdit>([] {
                                      return vui::TextEdit::create(""_str).unwrap();
                                  }).get());
    const auto name = cx::require(cx::remember_ref<vui::TextEdit>([editing = editing.clone()] {
                                      return vui::TextEdit::create(editing ? (*editing)->name.as_str() : ""_str).unwrap();
                                  }).get());
    const auto path_state = cx::snapshot(path->value());
    const auto &path_value = path_state.value();
    const auto name_state = cx::snapshot(name->value());
    const auto &name_value = name_state.value();
    const auto route = cx::group(cx::Key { selected.as_str() });
    const auto draft = *cx::require(cx::remember_ref<Rc<Draft>>([editing = editing.clone()] {
                                        auto value = make_rc<Draft>();
                                        if (editing)
                                            value.get()->values = (*editing)->settings.clone();
                                        return value;
                                    }).get());
    auto revision = cx::state(u64());
    (void)cx::snapshot(revision.value());
    auto save = StoreSetting { [draft = draft.clone(), revision](ref<str> key, ref<str> value) mutable {
        (void)draft.get()->values.insert(String::make(key), String::make(value));
        (void)revision.set(++draft.get()->revision);
    } };
    auto ticket = cx::state(u64());
    auto restore_path = cx::state(String {});
    const auto pending = ticket.get();
    const auto receipt = view->receipt(operation);
    String error;
    if (pending != u64() && receipt && (*receipt)->ticket == pending) {
        if ((*receipt)->accepted)
            cx::on_commit([done, ticket](cx::CommittedContext &) -> cx::ComposeResult<empty> {
                done();
                return ticket.set(u64());
            });
        else if ((!adding || restore_path.get().as_str() == path_value.text.text()))
            error = (*receipt)->error.clone();
    }
    const bool busy = view->busy(operation);
    bool changed = editing && name_value.text.text().trim() != (*editing)->name.as_str();
    if (editing && source)
        for (const auto &field : (*source)->settings) {
            auto original = (*editing)->settings.get(field.key);
            changed |= setting_value(*draft, field) != (original ? (*original)->as_str() : field.default_value.as_str());
        }
    const bool enabled = !busy && view->connected;
    const bool can_submit = enabled && (adding ? !path_value.text.text().is_empty() && source.is_some()
                                               : changed && !name_value.text.text().trim().is_empty());
    const auto submit = mat::ClickAction { [inputs, ticket, restore_path, draft, operation, can_submit, id = editing ? (*editing)->id : i64(), selected = make_rc<String>(selected.clone()), path_view = path->value(), name_view = name->value(), source = source.clone()] {
        if (!can_submit)
            return;
        const auto folder = vui::state::read(path_view);
        const auto title = vui::state::read(name_view);
        if (!folder || !title || folder->value().composing || title->value().composing)
            return;
        auto values = draft->values.clone();
        if (operation == Operation::Edit && source)
            for (const auto &setting : (*source)->settings)
                if (!values.get(setting.key))
                    (void)values.insert(setting.key.clone(), setting.default_value.clone());
        auto path = String::make(folder->value().text.text());
        (void)restore_path.set(path.clone());
        (void)ticket.set(inputs.submit({ .operation = operation, .id = id, .name = String::make(title->value().text.text()), .path = rstd::move(path), .plugin = selected->clone(), .settings = rstd::move(values) }));
    } };
    Vec<cx::Element> rows;
    if (adding) {
        const auto folder = *cx::require(cx::remember_ref<Rc<FolderChoice>>([] {
                                             return make_rc<FolderChoice>();
                                         }).get());
        cx::on_page_active({}, folder_activity(folder));
        rows.push(label(words::manage_select_plugin().as_str(), mat::TypographyRole::TitleSmall, theme.colors.on_surface, theme));
        Vec<cx::Element> chips;
        for (const auto &option : view->sources) {
            const auto key = cx::group(cx::Key { option->name.as_str() });
            chips.push(mat::filter_chip({
                .label = option->name.clone(),
                .selected = option->name.as_str() == selected.as_str(),
                .on_click = mat::ClickAction { [chosen, option = option.clone()] {
                    (void)chosen.set(option->name.clone());
                } },
                .enabled = enabled,
            }));
        }
        rows.push(cx::flow_row(rstd::move(chips), { .column_spacing = 8, .row_spacing = 8 }).layout(stretch()));
        rows.push(mat::list_item_divider().layout(stretch()));
        auto placeholder = source ? translations->translate((*source)->library_label, locale.as_str()) : String {};
        auto hint = source ? translations->translate((*source)->library_hint, locale.as_str()) : String {};
        auto path_field =
            mat::text_field({
                                .model = path->clone(),
                                .placeholder = placeholder.is_empty() ? words::manage_path()
                                                                      : rstd::move(placeholder),
                                .error = error.clone(),
                                .variant = mat::TextFieldVariant::Outlined,
                                .enabled = enabled,
                                .is_error = !error.is_empty(),
                                .size = mat::TextFieldSize::ExtraSmall,
                            })
                .align_y(Alignment::Center)
                .weight(1);
        auto pick = action_button(
            words::manage_choose_folder(),
            icons::folder(),
            mat::ClickAction { [picker = inputs.choose_folder,
                                folder,
                                words = words::messages(),
                                editor = make_rc<vui::TextEdit>(path->clone())] {
                choose_folder(words.manage_choose_folder(),
                              picker,
                              folder,
                              ReceiveText { [editor = editor.clone()](String chosen) mutable {
                                  (void)editor.get()->set_text(chosen.as_str());
                              } });
            } },
            enabled && bool(inputs.choose_folder));
        rows.push(cx::Row { rstd::move(path_field), rstd::move(pick) }.layout({ .gap = 8, .horizontal = Alignment::Stretch }));
        if (!hint.is_empty())
            rows.push(label(hint.as_str(), mat::TypographyRole::BodySmall, theme.colors.on_surface_variant, theme));
        if (!view->source_error.is_empty())
            rows.push(label(view->source_error.as_str(), mat::TypographyRole::BodySmall, theme.colors.error, theme));
        if (source && !(*source)->settings.is_empty())
            rows.push(setting_fields(source.clone(), draft.to_const(), save, translations.clone(), locale.clone(), revision.value(), enabled));
        rows.push(mat::text_field({
                                      .model = name->clone(),
                                      .placeholder = words::manage_optional_name(),
                                      .supporting = words::manage_name_hint(),
                                      .variant = mat::TextFieldVariant::Outlined,
                                      .enabled = enabled,
                                      .size = mat::TextFieldSize::ExtraSmall,
                                  })
                      .layout(stretch()));
    } else {
        rows.push(mat::text_field({
                                      .model = name->clone(),
                                      .placeholder = words::manage_name(),
                                      .on_submit = Some(cx::TextFieldSubmitAction {
                                          [submit](const vui::TextEditState &) {
                                              submit();
                                          } }),
                                      .variant = mat::TextFieldVariant::Outlined,
                                      .enabled = enabled,
                                      .size = mat::TextFieldSize::ExtraSmall,
                                  })
                      .layout(stretch()));
        if (source && !(*source)->settings.is_empty())
            rows.push(setting_fields(source.clone(), draft.to_const(), save, translations.clone(), locale.clone(), revision.value(), enabled));
        if (!error.is_empty())
            rows.push(label(error.as_str(), mat::TypographyRole::BodyMedium, theme.colors.error, theme));
    }
    rows.push(
        mat::busy_button({
                             .label = adding ? words::manage_add_title() : words::manage_apply(),
                             .on_click = submit,
                             .state = { .busy = busy },
                             .enabled = can_submit,
                         })
            .layout(stretch()));
    return body_scroll(cx::column(rstd::move(rows)).layout({ .gap = adding ? 16.f : 12.f, .horizontal = Alignment::Stretch }),
                       adding ? 12 : 16,
                       adding ? 0 : 12,
                       16,
                       compact);
}
} // namespace

export [[vui::compose]]
auto library_management_dialog(vui::Size window, const LibraryManagementInputs &inputs, mat::ClickAction close)
    -> cx::Element {
    const auto theme = mat::current_theme();
    const auto compact = window.width < mat::adaptive::MediumWidthLowerBound;
    auto route = cx::state(Route {});
    const auto &next = route.get();
    auto back = mat::ClickAction { [route] {
        (void)route.set(Route {});
    } };
    const auto manager_id = *cx::require(cx::remember_ref<vui::PageId>([] {
                                             return vui::new_page_id();
                                         }).get());
    auto pages = make_rc<Vec<cx::PageEntry>>();
    pages.get()->push({ manager_id, cx::Content { [inputs, route, close, compact] [[vui::compose]] {
                            return manager_page(inputs, route, close, compact);
                        } },
                        cx::PageRetention::KeepMounted });
    if (next.adding || next.editing) {
        const auto page_id = *cx::require(cx::remember_ref<vui::PageId>([] {
                                              return vui::new_page_id();
                                          }).get());
        pages.get()->push({ page_id, cx::Content { [inputs, next, back, close, compact] [[vui::compose]] {
                                return cx::Column {
                                    header(next.adding ? words::manage_add_title() : words::manage_edit_title(), back),
                                    form_fields(inputs, compact, next.adding ? close : back, next.editing),
                                }
                                    .layout(stretch());
                            } } });
    }
    auto content = mat::combo_box_host({
        .content = cx::Content { [pages = pages.to_const(), back] [[vui::compose]] {
            return mat::tooltip_host({
                .content = cx::Content { [pages, back] [[vui::compose]] {
                    return cx::nav_display({ pages, {} },
                                           cx::PopAction { [back](const cx::PopRequest &) {
                                               back();
                                               return cx::PopDecision::Accepted;
                                           } });
                } },
            });
        } },
    });
    return window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .width = compact ? None<Scalar>() : Some(Scalar(480)),
                     .max_height = compact ? None<Scalar>() : Some(Scalar(window.height * .8)),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(words::manage_title()) },
        .content =
            [item = rstd::move(content)] {
                return item;
            },
    });
}
} // namespace waywallen::vui_ui
