export module waywallen.vui_ui:discover.manage_page;
import :backend.plugin_translation;
import :desktop.external_link;
import :discover.browser_login_button;
import :discover.manage_feed;
import :icons.slots;
import :discover.model;
import :discover.tweak_state;
import :images.thumbnails;
import :l10n.library;
import :l10n.manage;
import :ui.rich_text;
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;
import vui.svg;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::sync::Arc;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx      = vui::compose;
namespace mat     = vui::material3;
namespace strings = waywallen::vui_ui::l10n::manage;

namespace waywallen::vui_ui
{
export struct RemoteManageActions {
    mat::ClickAction                     close, refresh_helpers, cancel_login;
    cx::Action<void(ref<str>, ref<str>)> edit;
    cx::Action<void(RemoteManageIntent)> invoke;
    cx::Action<void(ref<str>)>           open_link;
    vui::state::Value<DiscoverTweakState::Ptr> browser_preferences;
    SelectBrowserHelper                  select_browser_helper;
};

export auto remote_manage_notice(RemoteManageNotice notice, const PluginTranslations& translations,
                                 ref<str> locale) -> String {
    const auto messages = strings::messages(locale);
    auto text = translations.translate(notice.text, locale);
    if (notice.kind == RemoteManageNoticeKind::SignedIn)
        return text.is_empty() ? messages.signed_in() : messages.signed_in_as(text.as_str());
    if (! text.is_empty()) return text;
    switch (notice.kind) {
    case RemoteManageNoticeKind::LoadFailed: return messages.load_failed();
    case RemoteManageNoticeKind::SaveFailed: return messages.save_failed();
    case RemoteManageNoticeKind::ActionFailed: return messages.action_failed();
    case RemoteManageNoticeKind::SignInFailed: return messages.sign_in_failed();
    case RemoteManageNoticeKind::SignInExpired: return messages.sign_in_expired();
    case RemoteManageNoticeKind::SignedIn: break;
    }
    return {};
}

namespace
{
using Role    = mat::TypographyRole;
using Variant = mat::ButtonVariant;

struct Labels {
    using Ptr = Arc<Labels>;
    PluginTranslations::Ptr translations;
    String                  locale;
    mat::Theme              theme;

    auto value(const PluginText& label) const -> String {
        return translations->translate(label, locale.as_str());
    }
};

auto spacer(Scalar height) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf)
        .style(NodeStyleBuilder {}.height(height).hit_test_visible(false).build());
}

auto wrap(ref<str> value, const mat::Theme& theme, Role role, bool secondary = false,
          bool centered = false) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::Word;
    if (centered) format.alignment = vui::TextAlignment::Center;
    return cx::text(value).format(format).color(secondary ? theme.colors.on_surface_variant
                                                          : theme.colors.on_surface);
}

auto account_title(const DiscoverSource& source, const Labels& labels) -> String {
    if (! source.statuses.is_empty() && ! source.statuses[usize()].group.is_empty())
        return labels.value(source.statuses[usize()].group_label);
    if (! source.actions.is_empty() && ! source.actions[usize()].group.is_empty())
        return labels.value(source.actions[usize()].group_label);
    return strings::messages(labels.locale.as_str()).account_login();
}

auto group_title(String title, const mat::Theme& theme) -> cx::Element {
    return cx::Column {
        spacer(16),
        cx::Row { cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(4).build()),
                  wrap(title.as_str(), theme, Role::TitleSmall, true) },
        spacer(6)
    };
}

[[vui::compose]] auto avatar(ThumbnailStore* images, ref<str> url, Scalar scale) -> cx::Element {
    constexpr Scalar edge  = 32;
    auto             image = thumbnail(
        images, url, {}, edge * scale, {}, vui::ImageFit::Cover, Some(Size { edge, edge }));
    return cx::Stack { rstd::move(image) }.style(
        NodeStyleBuilder {}
            .width(edge)
            .height(edge)
            .clip({ true, { 0, 0, edge, edge }, edge * .5 })
            .vertical(Alignment::Center)
            .build());
}

auto settings_label(const RemoteSetting& setting, const Labels& labels) -> String {
    auto label = labels.value(setting.label);
    if (! label.is_empty() && (setting.label.message || ! label.as_str().contains("."_str) ||
                               label.as_str().contains(" "_str)))
        return label;
    if (! setting.key.as_str().is_ascii()) return setting.key.clone();
    String human;
    bool   upper = true;
    for (auto byte : setting.key.as_str().as_bytes()) {
        if (byte == u8('_')) {
            human.push_ascii(u8(' '));
            upper = true;
        } else {
            human.push_ascii(upper && rstd::ascii::is_lower(byte) ? byte - u8('a' - 'A') : byte);
            upper = false;
        }
    }
    return human;
}

struct ManagedText {
    vui::TextEdit model;
    String        published, draft;
};

[[vui::compose]]
auto text_setting(String setting_key, String label, String value, bool enabled,
                  const RemoteManageActions& actions) -> cx::Element {
    const auto  remembered = cx::remember_ref<rstd::rc::Rc<ManagedText>>([initial = value.clone()] {
        return rstd::rc::make_rc<ManagedText>(ManagedText {
            vui::TextEdit::create(initial.as_str()).unwrap(), initial.clone(), initial.clone() });
    });
    const auto  state      = cx::require(remembered.get())->clone();
    const auto  current    = cx::snapshot(state->model.value());
    const auto& input      = current.value();
    if (enabled && ! input.composing &&
        (value != state->published || input.text.text() != state->draft.as_str())) {
        cx::on_commit(
            [state    = state.clone(),
             incoming = rstd::move(value),
             edited   = String::make(input.text.text()),
             key      = rstd::move(setting_key),
             write    = actions.edit](cx::CommittedContext&) mutable -> cx::ComposeResult<empty> {
                if (state->draft != edited) {
                    state.get()->draft     = edited.clone();
                    state.get()->published = rstd::move(incoming);
                    write(key.as_str(), edited.as_str());
                } else if (state->published != incoming) {
                    state.get()->draft     = incoming.clone();
                    state.get()->published = rstd::move(incoming);
                    (void)state.get()->model.set_text(state->published.as_str());
                }
                return Ok(empty {});
            });
    }
    return mat::text_field({
        .model          = state->model.clone(),
        .placeholder    = label.clone(),
        .semantic_label = rstd::move(label),
        .variant        = mat::TextFieldVariant::Outlined,
        .enabled        = enabled,
        .input          = { .propagate_escape = true },
        .size           = mat::TextFieldSize::ExtraSmall,
    });
}

auto numeric(ref<str> text, Scalar fallback) -> Scalar {
    const auto value = rstd::from_str<f64>(text);
    return value && value->is_finite() ? value->to_primitive() : fallback;
}

[[vui::compose]]
auto setting_field(DiscoverSnapshot::Source source, usize index, RemoteManageSnapshot::Ptr state,
                   Labels::Ptr labels, const RemoteManageActions& actions) -> cx::Element {
    const auto& item    = source->settings[index];
    const auto& theme   = labels->theme;
    const auto  key     = item.key.as_str();
    const auto  saved   = state->values.get(key);
    const auto  value   = saved ? (*saved)->as_str() : item.default_value.as_str();
    const bool  enabled = state->ready && state->loaded;
    const auto  label   = settings_label(item, *labels);
    const auto  lo      = numeric(item.min.as_str(), 0);
    const auto  hi      = numeric(item.max.as_str(), 1);
    const bool integer = item.kind == RemoteSettingKind::U32 || item.kind == RemoteSettingKind::I32;
    const bool ranged  = ! item.min.is_empty() && ! item.max.is_empty() && hi > lo &&
                         (item.kind == RemoteSettingKind::F32 || (integer && hi - lo <= 1000));
    Vec<cx::Element> body;
    if (! item.choices.is_empty() || item.kind == RemoteSettingKind::Bool || ranged)
        body.push(wrap(label.as_str(), theme, Role::LabelLarge));
    if (! item.choices.is_empty()) {
        Vec<mat::ComboBoxItem> choices;
        usize                  selected;
        bool                   found = false;
        for (const auto& choice : item.choices.as_slice()) {
            if (choice.value.as_str() == value) {
                selected = choices.len();
                found    = true;
            }
            choices.push({ cx::Key { vui::Serial(choices.len().to_primitive()) },
                           labels->value(choice.label) });
        }
        Vec<String> values;
        for (const auto& choice : item.choices.as_slice()) values.push(choice.value.clone());
        auto options = rstd::rc::make_rc<Vec<String>>(rstd::move(values));
        body.push(mat::combo_box({
            .label    = label.clone(),
            .items    = rstd::move(choices),
            .selected = Some(cx::Key { vui::Serial((found ? selected : usize()).to_primitive()) }),
            .on_selected =
                cx::Action<void(cx::Key)> {
                    [options, key = item.key.clone(), edit = actions.edit](cx::Key chosen) {
                        for (usize i; i < options->len(); ++i)
                            if (chosen == cx::Key { vui::Serial(i.to_primitive()) }) {
                                edit(key.as_str(), (*options)[i].as_str());
                                break;
                            }
                    } },
            .enabled    = enabled,
            .show_label = false,
        }));
    } else if (item.kind == RemoteSettingKind::Bool) {
        body.push(cx::Row { mat::switch_control({
            .label     = label.clone(),
            .checked   = value == "true"_str,
            .on_change = cx::Action<void(bool)> { [key  = item.key.clone(),
                                                   edit = actions.edit](bool checked) {
                edit(key.as_str(), checked ? "true"_str : "false"_str);
            } },
            .enabled   = enabled,
        }) });
    } else if (ranged) {
        const auto n    = max(lo, min(hi, numeric(value, lo)));
        const auto step = numeric(item.step.as_str(), integer ? 1. : .01);
        body.push(cx::Row {
            mat::slider({
                            .label     = label.clone(),
                            .value     = n,
                            .on_change = mat::ValueAction { [key  = item.key.clone(),
                                                             edit = actions.edit,
                                                             integer](Scalar changed) {
                                auto selected = integer ? rstd::format("{:.0f}", changed)
                                                        : rstd::format("{}", changed);
                                edit(key.as_str(), selected.as_str());
                            } },
                            .input = { .minimum = lo, .maximum = hi, .step = step > 0 ? step : 0. },
                            .style = Some(mat::slider_style(theme, mat::SliderSize::Small)),
                            .enabled = enabled,
                        })
                .weight(1),
            wrap((integer ? rstd::format("{:.0f}", n) : rstd::format("{:.2f}", n)).as_str(),
                 theme,
                 Role::BodySmall,
                 true),
        }
                      .gap(8));
    } else {
        body.push(
            text_setting(item.key.clone(), label.clone(), String::make(value), enabled, actions));
    }
    auto description = labels->value(item.description);
    if (! description.is_empty())
        body.push(rich_label(rstd::move(description), theme.typography.get(Role::BodySmall),
            theme.colors.on_surface_variant, RichTextSource::AutoLink));
    return cx::Column { spacer(8),
                        cx::column(rstd::move(body))
                            .gap(4)
                            .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()),
                        spacer(8) };
}

auto invocation(DiscoverSnapshot::Source source, ref<str> action_id, String helper,
                const RemoteManageActions& actions) -> mat::ClickAction {
    return mat::ClickAction { [source = rstd::move(source),
                               action = String::make(action_id),
                               helper = rstd::move(helper),
                               invoke = actions.invoke] {
        invoke({ source.clone(), action.clone(), helper.clone() });
    } };
}

[[vui::compose]]
auto account_card(DiscoverSnapshot::Source source, DiscoverSnapshot::Ptr browser,
                  RemoteManageSnapshot::Ptr state, Labels::Ptr labels, Scalar width,
                  ThumbnailStore* images, Scalar scale, cx::State<String> form,
                  const RemoteManageActions& actions) -> cx::Element {
    const auto&      theme = labels->theme;
    Vec<cx::Element> items;
    bool             first = true;
    for (const auto& status : source->statuses.as_slice()) {
        auto key         = cx::group(cx::Key { status.id.as_str() });
        auto caption     = labels->value(status.label);
        auto value       = labels->value(status.value);
        auto format      = theme.typography.get(Role::BodyMedium).format();
        format.alignment = vui::TextAlignment::End;
        format.wrap      = vui::TextWrap::WordOrCharacter;
        auto row =
            cx::elements({ wrap(caption.as_str(), theme, Role::BodyMedium, true),
                           cx::native(vui::LayoutKind::Leaf).weight(1).hit_test_visible(false) });
        if (first && is_external_web_url(source->avatar_url.as_str()))
            row.push(avatar(images, source->avatar_url.as_str(), scale));
        row.push(cx::text(value.as_str())
                     .format(format)
                     .color(theme.colors.on_surface)
                     .style(NodeStyleBuilder {}
                                .max_width(width * .65)
                                .vertical(Alignment::Center)
                                .build()));
        items.push(cx::row(rstd::move(row)).gap(12));
        first = false;
    }
    Vec<cx::Element> methods;
    for (const auto& item : source->actions.as_slice()) {
        if (! item.visible) continue;
        auto             key         = cx::group(cx::Key { item.id.as_str() });
        auto             caption     = labels->value(item.label);
        auto             description = labels->value(item.description);
        Vec<cx::Element> action;
        if (! description.is_empty())
            action.push(wrap(description.as_str(), theme, Role::BodyMedium, true));
        const bool enabled = state->ready && ! state->invoking && item.enabled;
        if (item.kind == RemoteActionKind::Browser) {
            const auto& preferences = cx::read(actions.browser_preferences);
            auto preferred = preferences->browser_helper(source->id.as_str(), item.id.as_str());
            action.push(browser_login_button(source.clone(), item.id.as_str(), rstd::move(caption),
                browser.clone(), labels->translations.clone(), String::make(preferred), enabled, false,
                {actions.invoke, actions.refresh_helpers, actions.select_browser_helper}));
        } else if (item.kind == RemoteActionKind::Form) {
            action.push(cx::Row { mat::button({
                .label    = rstd::move(caption),
                .on_click = mat::ClickAction { [form, id = item.id.clone()] {
                    (void)form.set(id.clone());
                } },
                .enabled  = enabled,
                .variant  = Variant::FilledTonal,
            }) });
        } else {
            action.push(cx::Row { mat::button({
                .label    = rstd::move(caption),
                .on_click = invocation(source.clone(), item.id.as_str(), {}, actions),
                .enabled  = enabled && (item.kind == RemoteActionKind::Invoke ||
                                        item.kind == RemoteActionKind::Qr),
                .variant  = Variant::FilledTonal,
            }) });
        }
        methods.push(cx::column(rstd::move(action)).gap(6));
    }
    if (! methods.is_empty()) items.push(cx::column(rstd::move(methods)).gap(8));
    return cx::Column { spacer(12),
                        cx::column(rstd::move(items))
                            .style(NodeStyleBuilder {}
                                       .width(width - 32)
                                       .horizontal(Alignment::Center)
                                       .gap(10)
                                       .build()),
                        spacer(12) }
        .style(NodeStyleBuilder {}
                   .width(width)
                   .radius(16)
                   .background(theme.colors.surface_container)
                   .build());
}

[[vui::compose]]
auto form_dialog(Size window, DiscoverSnapshot::Source source, String action_id, Labels::Ptr labels,
                 const RemoteManageActions& actions, mat::ClickAction close) -> cx::Element {
    const auto* action = source->action(action_id.as_str());
    if (! action) return {};
    const auto&      theme = labels->theme;
    const auto       width = min(Scalar(440), max(Scalar(1), window.width - 48));
    Vec<cx::Element> fields;
    auto             description = labels->value(action->description);
    if (! description.is_empty())
        fields.push(wrap(description.as_str(), theme, Role::BodyMedium, true));
    bool complete = true;
    auto values   = rstd::rc::make_rc<Vec<rstd::tuple<String, vui::TextEdit>>>();
    for (const auto& field : action->fields.as_slice()) {
        auto       key   = cx::group(cx::Key { field.key.as_str() });
        auto       edit  = cx::remember_ref<vui::TextEdit>([] {
            return vui::TextEdit::create(""_str).unwrap();
        });
        const auto model = cx::require(edit.get());
        const auto value = cx::snapshot(model->value());
        if (value.value().composing || (field.required && value.value().text.text().is_empty()))
            complete = false;
        values.get()->push({ field.key.clone(), model->clone() });
        auto label = labels->value(field.label);
        if (label.is_empty()) label = field.key.clone();
        auto field_help = labels->value(field.description);
        auto body =
            cx::elements({ wrap(label.as_str(), theme, Role::LabelLarge),
                           mat::text_field({
                               .model          = model->clone(),
                               .placeholder    = labels->value(field.placeholder),
                               .semantic_label = label.clone(),
                               .variant        = mat::TextFieldVariant::Outlined,
                               .input = { .secure = field.secret, .propagate_escape = true },
                               .size  = mat::TextFieldSize::ExtraSmall,
                           }) });
        if (! field_help.is_empty())
            body.push(rich_label(rstd::move(field_help), theme.typography.get(Role::BodySmall),
                theme.colors.on_surface_variant, RichTextSource::AutoLink));
        fields.push(cx::column(rstd::move(body)).gap(4));
    }
    auto caption = labels->value(action->label);
    if (caption.is_empty()) caption = strings::continue_action();
    auto accept = mat::ClickAction { [source = source.clone(),
                                      id     = rstd::move(action_id),
                                      close,
                                      values,
                                      invoke = actions.invoke] {
        RemoteManageIntent intent { .source = source.clone(), .action_id = id.clone() };
        for (const auto& record : values->as_slice()) {
            const auto state = record.get<1>().state();
            if (! state || state->composing) return;
            (void)intent.values.insert(record.get<0>().clone(), String::make(state->text.text()));
        }
        close();
        invoke(rstd::move(intent));
    } };
    auto content =
        cx::scroll_view(cx::column(rstd::move(fields)).gap(12),
                        { .viewport_layout = { .fit_width = true, .fit_height = true } });
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = mat::DialogOptions { .width = Some(Scalar(width)) },
        .title   = Some(
            mat::DialogSlot { [caption = caption.clone()](const mat::DialogContentStyle& style) {
                return cx::text(caption.as_str()).format(style.text.view()).color(style.color);
            } }),
        .content = Some(mat::DialogSlot { [content](const mat::DialogContentStyle&) {
            return content;
        } }),
        .dismiss_button =
            [close] {
                return mat::button({
                    .label    = strings::cancel(),
                    .on_click = close,
                    .variant  = Variant::Text,
                });
            },
        .confirm_button =
            [caption = caption.clone(), accept, complete] {
                return mat::button({
                    .label    = caption.clone(),
                    .on_click = accept,
                    .enabled  = complete,
                    .variant  = Variant::Text,
                });
            },
    });
}

[[vui::compose]]
auto browser_dialog(Size window, RemoteLoginView::Ptr login, Labels::Ptr labels,
                    mat::ClickAction close) -> cx::Element {
    const auto& theme   = labels->theme;
    const auto  width   = min(Scalar(428), max(Scalar(1), window.width - 48));
    const auto  phase   = login->phase;
    const bool  expired = phase == RemoteLoginPhase::Expired;
    const bool  busy    = phase != RemoteLoginPhase::Failed && ! expired;
    auto        title   = labels->value(login->title);
    if (title.is_empty()) title = strings::sign_in();
    auto message = labels->value(busy ? login->instruction : login->error);
    if (phase == RemoteLoginPhase::Starting)
        message = strings::opening();
    else if (phase == RemoteLoginPhase::Verifying)
        message = strings::verifying();
    else if (message.is_empty())
        message = busy      ? strings::complete_in_browser()
                  : expired ? strings::sign_in_expired()
                            : strings::sign_in_failed();
    Vec<cx::Element> body;
    if (busy)
        body.push(mat::linear_progress_indicator(
            { .extent        = Some(max(Scalar(1), width - 48)),
              .label         = title.clone(),
              .linear_motion = { .indeterminate = mat::LinearIndeterminateMotion::Disjoint } }));
    auto format = theme.typography.get(Role::BodyMedium).format();
    format.wrap = vui::TextWrap::Word;
    body.push(cx::text(message.as_str())
                  .format(format)
                  .color(busy ? theme.colors.on_surface : theme.colors.error));
    auto content = cx::column(rstd::move(body)).gap(16);
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = mat::DialogOptions { .outside_press = vui::OutsidePressPolicy::Ignore,
                                        .width         = Some(Scalar(width)) },
        .title   = Some(
            mat::DialogSlot { [title = rstd::move(title)](const mat::DialogContentStyle& style) {
                return cx::text(title.as_str()).format(style.text.view()).color(style.color);
            } }),
        .content = Some(mat::DialogSlot { [content](const mat::DialogContentStyle&) {
            return content;
        } }),
        .confirm_button =
            [close, busy] {
                return mat::button({
                    .label    = busy ? strings::cancel() : strings::close(),
                    .on_click = close,
                    .variant  = Variant::Text,
                });
            },
    });
}

struct QrPainter {
    using Node = QrPainter;
    vui::svg::Picture picture;

    auto create() const -> cx::ComposeResult<Node> { return Ok(Node{picture}); }
    auto update(Node& node, cx::BehaviorContext&) const -> cx::ComposeResult<empty> {
        node.picture = picture;
        return Ok(empty{});
    }
    auto draw(vui::ModifierDrawContext& context) -> Result<empty, vui::UiError> {
        auto& paint = context.paint();
        const auto size = paint.size();
        return vui::svg::draw(paint.canvas(), picture, {0, 0, size.width, size.height});
    }
};

[[vui::compose]]
auto qr_dialog(Size window, RemoteLoginView::Ptr login, Labels::Ptr labels,
               mat::ClickAction close) -> cx::Element {
    const auto& theme = labels->theme;
    const auto width = min(Scalar(400), max(Scalar(1), window.width - 48));
    const auto available = max(Scalar(1), width - 48);
    const auto phase = login->phase;
    auto title = labels->value(login->title);
    if (title.is_empty()) title = strings::sign_in();

    Vec<cx::Element> body;
    if (phase == RemoteLoginPhase::Starting)
        body.push(wrap(strings::starting_sign_in().as_str(), theme, Role::BodyMedium));
    if (phase == RemoteLoginPhase::Starting || phase == RemoteLoginPhase::Verifying)
        body.push(mat::linear_progress_indicator(
            { .extent = Some(Scalar(available)), .label = title.clone(),
              .linear_motion = { .indeterminate = mat::LinearIndeterminateMotion::Disjoint } }));
    if (phase == RemoteLoginPhase::Waiting) {
        if (login->artwork) {
            const auto canvas = min(Scalar(280), available);
            const auto size = max(Scalar(1), canvas - 24);
            auto image = cx::native(vui::LayoutKind::Leaf)
                .style(NodeStyleBuilder{}.width(size).height(size).horizontal(Alignment::Center)
                    .vertical(Alignment::Center).hit_test_visible(false).build())
                .behavior(QrPainter{*login->artwork});
            body.push(cx::Stack { rstd::move(image) }
                .style(NodeStyleBuilder{}.width(canvas).height(canvas)
                    .horizontal(Alignment::Center).background(vui::Color{1, 1, 1, 1}).build()));
        }
        auto instruction = login->artwork ? labels->value(login->instruction) : strings::sign_in_failed();
        if (instruction.is_empty()) instruction = strings::scan_qr_code();
        body.push(wrap(instruction.as_str(), theme, Role::BodyMedium, false, true)
            .style(NodeStyleBuilder{}.width(available).build()));
    }
    if (phase == RemoteLoginPhase::Verifying) {
        auto display = labels->value(login->display_value);
        if (display.is_empty()) display = strings::waiting_for_confirmation();
        body.push(wrap(display.as_str(), theme, Role::BodyMedium, false, true)
            .style(NodeStyleBuilder{}.width(available).build()));
    }
    auto content = cx::column(rstd::move(body)).gap(16);
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = mat::DialogOptions { .outside_press = vui::OutsidePressPolicy::Ignore,
                                        .width         = Some(Scalar(width)),
                                        .layout        = { .body_spacing = 16 } },
        .title   = Some(
            mat::DialogSlot { [title = rstd::move(title)](const mat::DialogContentStyle& style) {
                return cx::text(title.as_str()).format(style.text.view()).color(style.color);
            } }),
        .content = Some(mat::DialogSlot { [content](const mat::DialogContentStyle&) {
            return content;
        } }),
        .confirm_button =
            [close] {
                return mat::button({
                    .label    = strings::cancel(),
                    .on_click = close,
                    .variant  = Variant::Text,
                });
            },
    });
}
} // namespace

export [[vui::compose]]
auto remote_manage(Size window, DiscoverSnapshot::Ptr browser, RemoteManageSnapshot::Ptr state,
                   PluginTranslations::Ptr translations, ThumbnailStore* images, Scalar scale,
                   RemoteManageActions actions) -> cx::Element {
    if (! state->opened && ! state->login) return {};
    const auto  theme  = mat::current_theme();
    auto        locale = cx::current_locale().message_locale;
    const auto  labels = Labels::Ptr::make(Labels { translations.clone(), locale.clone(), theme });
    cx::Element page, form_layer;
    if (state->opened && state->source) {
        const auto id         = (*state->source)->id.as_str();
        const auto scope      = cx::group(cx::Key { id });
        auto       source     = browser->find_source(id).unwrap_or((*state->source).clone());
        auto       name       = source->display_name(*translations, locale.as_str());
        auto       title      = strings::title(name.as_str());
        const bool compact    = window.width < mat::adaptive::MediumWidthLowerBound;
        const auto page_width = compact ? window.width : min(Scalar(400), window.width);
        const auto width      = max(Scalar(1), min(Scalar(720), page_width - 32));
        auto       form       = cx::state(String {});
        auto       current    = form.get();
        auto       close_form = mat::ClickAction { [form] {
            (void)form.set(String {});
        } };
        const auto selected = current.is_empty() ? nullptr : source->action(current.as_str());
        if (selected && selected->visible)
            form_layer = form_dialog(
                window, source.clone(), selected->id.clone(), labels.clone(), actions, close_form);
        const auto body = mat::combo_box_host({
            .content = cx::Content { [browser = browser.clone(),
                                      state   = state.clone(),
                                      source  = source.clone(),
                                      width,
                                      translations = translations.clone(),
                                      locale       = locale.clone(),
                                      images,
                                      scale,
                                      form,
                                      actions] [[vui::compose]] {
                return mat::tooltip_host({
                    .content = cx::Content { [browser = browser.clone(),
                                              state   = state.clone(),
                                              source  = source.clone(),
                                              width,
                                              translations = translations.clone(),
                                              locale       = locale.clone(),
                                              images,
                                              scale,
                                              form,
                                              actions] [[vui::compose]] {
                        const auto current = mat::current_theme();
                        const auto label   = Labels::Ptr::make(
                            Labels { translations.clone(), locale.clone(), current });
                        Vec<cx::Element> body;
                        const bool       account =
                            ! source->statuses.is_empty() || ! source->actions.is_empty();
                        if (account) {
                            body.push(group_title(account_title(*source, *label), current));
                            body.push(account_card(source.clone(),
                                                   browser.clone(),
                                                   state.clone(),
                                                   label.clone(),
                                                   width,
                                                   images,
                                                   scale,
                                                   form,
                                                   actions));
                        }
                        for (usize i; i < source->settings.len();) {
                            const auto& first = source->settings[i];
                            auto        group = label->value(first.group_label);
                            if (group.is_empty()) group = strings::general();
                            body.push(group_title(rstd::move(group), current));
                            Vec<cx::Element> fields;
                            while (i < source->settings.len() &&
                                   source->settings[i].group == first.group) {
                                const auto  index = i++;
                                const auto& field = source->settings[index];
                                auto        key   = cx::group(cx::Key { field.key.as_str() });
                                fields.push(setting_field(
                                    source.clone(), index, state.clone(), label.clone(), actions));
                            }
                            body.push(cx::Column { cx::column(rstd::move(fields))
                                                       .style(NodeStyleBuilder {}
                                                                  .width(width - 32)
                                                                  .gap(2)
                                                                  .horizontal(Alignment::Center)
                                                                  .build()) }
                                          .style(NodeStyleBuilder {}
                                                     .width(width)
                                                     .radius(16)
                                                     .background(current.colors.surface_container)
                                                     .build()));
                        }
                        if (state->saving) {
                            body.push(spacer(8));
                            body.push(cx::Row {
                                cx::native(vui::LayoutKind::Leaf).weight(1),
                                mat::circular_progress_indicator(
                                    { .extent = Some(Scalar(18)), .label = strings::saving() }),
                                wrap(strings::saving().as_str(), current, Role::BodySmall, true) }
                                          .gap(8));
                        }
                        if (! account && source->settings.is_empty() && ! browser->loading) {
                            body.push(spacer(48));
                            body.push(wrap(strings::empty().as_str(),
                                           current,
                                           Role::BodyMedium,
                                           true,
                                           true)
                                          .style(NodeStyleBuilder {}.width(width).build()));
                        }
                        return cx::scroll_view(
                            cx::column(rstd::move(body))
                                .style(NodeStyleBuilder {}
                                           .width(width)
                                           .horizontal(Alignment::Center)
                                           .build()),
                            { .motion          = { .enabled = true, .synchronous_drag = true },
                              .viewport_layout = { .fit_width = true, .fit_height = true } });
                    } },
                });
            } },
        });
        auto       bar  = mat::top_app_bar({
            .title   = title.clone(),
            .options = { .container_color = Some(vui::Color(theme.colors.surface)) },
            .navigation =
                Some(mat::ButtonSlot { [close = actions.close](const mat::ButtonContentScope&) {
                    return mat::icon_button({
                        .label    = l10n::library::back(),
                        .on_click = close,
                        .content  = icons::slot(icons::arrow_back()),
                    });
                } }),
        });
        page            = window_page_dialog({
            .on_dismiss_request =
                cx::Action<void(vui::PopupCloseReason)> {
                    [close = actions.close](vui::PopupCloseReason) {
                        close();
                    } },
            .options = { .presentation   = compact ? mat::PageDialogPresentation::FillContent
                                                   : mat::PageDialogPresentation::Centered,
                         .modal          = true,
                         .content_insets = { 16, 4, 16, 24 },
                         .width          = compact ? None<Scalar>() : Some(Scalar(page_width)),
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
                [item = rstd::move(body)] {
                    return item;
                },
        });
    }
    cx::Element login_layer;
    if (state->login) {
        if ((*state->login)->kind == RemoteActionKind::Qr)
            login_layer = qr_dialog(window, (*state->login).clone(), labels.clone(), actions.cancel_login)
                .key(cx::Key { "manage-qr-login"_str });
        else
            login_layer = browser_dialog(window, (*state->login).clone(), labels.clone(), actions.cancel_login)
                .key(cx::Key { "manage-browser-login"_str });
    }
    return cx::fragment({ page.key(cx::Key { "manage-page"_str }),
                          form_layer.key(cx::Key { "manage-form"_str }),
                          rstd::move(login_layer) });
}
} // namespace waywallen::vui_ui
