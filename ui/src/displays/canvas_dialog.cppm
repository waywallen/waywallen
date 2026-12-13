export module waywallen.vui_ui:displays.canvas_dialog;
import :l10n.displays;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using rstd::rc::make_rc;
using rstd::cmp::min;
using rstd::cmp::max;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui::displays
{
namespace {
namespace words = l10n::displays;

auto wording(String text) -> mat::DialogSlot {
    return mat::DialogSlot{[text = rstd::move(text)](const mat::DialogContentStyle& style) {
        auto format = style.text.view();
        format.wrap = vui::TextWrap::WordOrCharacter;
        return cx::text(text.as_str()).format(format).color(style.color);
    }};
}

auto dismiss(mat::ClickAction close) -> cx::Action<void(vui::PopupCloseReason)> {
    return cx::Action<void(vui::PopupCloseReason)>{[close](vui::PopupCloseReason) { close(); }};
}

auto dialog_width(Scalar viewport) -> Option<Scalar> {
    return Some(min(Scalar(400), max(Scalar(1), viewport - 48)));
}
}

export [[vui::compose]]
auto canvas_name_dialog(String original, Scalar viewport, cx::Action<void(String)> submitted,
                        mat::ClickAction close) -> cx::Element {
    const auto model = cx::require(cx::remember_ref<vui::TextEdit>([value = original.clone()] {
        return vui::TextEdit::create(value.as_str()).unwrap();
    }).get());
    const auto value = model->value();
    const auto field = cx::snapshot(value);
    const auto name = field.value().text.text().trim();
    const bool enabled = !field.value().composing && !name.is_empty() && name != original.as_str();
    const auto save = mat::ClickAction{[submitted, enabled, value, close] {
        if (!enabled) return;
        auto field = vui::state::read(value);
        if (!field || field->value().composing) return;
        const auto name = field->value().text.text().trim();
        if (name.is_empty()) return;
        submitted(String::make(name));
        close();
    }};
    auto       entry =
        mat::text_field(
            {
                .model       = model->clone(),
                .placeholder = words::canvas_name(),
                .on_submit   = Some(cx::TextFieldSubmitAction { [save](const vui::TextEditState&) {
                    save();
                } }),
                .variant     = mat::TextFieldVariant::Outlined,
                .input       = { .propagate_escape = true },
                .size        = mat::TextFieldSize::ExtraSmall,
            })
            .layout({ .horizontal = vui::Alignment::Stretch });
    return mat::alert_dialog({
        .on_dismiss_request = dismiss(close),
        .options            = { .width = dialog_width(viewport) },
        .title              = Some(wording(words::edit_canvas())),
        .content            = Some(mat::DialogSlot { [entry](const mat::DialogContentStyle&) {
            return entry;
        } }),
        .dismiss_button =
            [close] {
                return mat::button({
                    .label    = words::cancel(),
                    .on_click = close,
                    .variant  = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [save, enabled] {
                return mat::button({
                    .label    = words::save(),
                    .on_click = save,
                    .enabled  = enabled,
                    .variant  = mat::ButtonVariant::Text,
                });
            },
    });
}

export [[vui::compose]]
auto canvas_delete_dialog(Scalar viewport, mat::ClickAction confirmed, mat::ClickAction close) -> cx::Element {
    return mat::alert_dialog({
        .on_dismiss_request = dismiss(close),
        .options            = { .width = dialog_width(viewport) },
        .title              = Some(wording(words::canvas_delete_question())),
        .text               = Some(wording(words::canvas_delete_hint())),
        .dismiss_button =
            [close] {
                return mat::button({
                    .label    = words::cancel(),
                    .on_click = close,
                    .variant  = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [confirmed, close] {
                return mat::button({
                    .label    = words::canvas_confirm_delete(),
                    .on_click = mat::ClickAction { [confirmed, close] {
                        confirmed();
                        close();
                    } },
                    .variant  = mat::ButtonVariant::Text,
                });
            },
    });
}
}
