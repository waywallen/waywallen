export module waywallen.vui_ui:ui.page_stack;
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using rstd::rc::make_rc;
using vui::Scalar;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct PageStackLayout {
    vui::Size window;

    auto compact() const -> bool { return window.width < mat::adaptive::MediumWidthLowerBound; }
    auto width() const -> Scalar { return compact() ? window.width : Scalar(480); }
    auto size_motion() const -> mat::DialogSizeMotion {
        return compact() ? mat::DialogSizeMotion::None : mat::DialogSizeMotion::Height;
    }
};

export struct [[pmacro::derive("rstd::Clone")]] PageStackDialogArgs {
    PageStackLayout layout;
    String title;
    vui::Insets content_insets;
    cx::NavSnapshot stack;
    mat::ClickAction on_back;
    cx::Action<void(vui::PopupCloseReason)> on_dismiss_request;
};

export [[vui::compose]]
auto page_stack_dialog(PageStackDialogArgs args) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto compact = args.layout.compact();
    auto dialog = mat::PageDialogOptions {
        .presentation = compact ? mat::PageDialogPresentation::FillContent : mat::PageDialogPresentation::Centered,
        .modal = !compact,
        .content_insets = args.content_insets,
        .width = compact ? None<Scalar>() : Some(args.layout.width()),
        .max_height = compact ? None<Scalar>() : Some(Scalar(args.layout.window.height * .8)),
        .shape = Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
        .label = Some(rstd::move(args.title)),
    };
    const auto navigation = cx::remember({ compact }, [&dialog] {
        return make_rc<cx::NavDisplayOptions>(mat::page_dialog_navigation_options(dialog)).to_const();
    });
    auto content = mat::combo_box_host({
        .content = cx::Content { [stack = rstd::move(args.stack), back = rstd::move(args.on_back), navigation] [[vui::compose]] {
            return mat::tooltip_host({
                .content = cx::Content { [stack, back, navigation] [[vui::compose]] {
                    return cx::nav_display(stack,
                                           cx::PopAction { [back](const cx::PopRequest &) {
                                               back();
                                               return cx::PopDecision::Accepted;
                                           } },
                                           *navigation);
                } },
            });
        } },
    });
    return window_page_dialog({
        .on_dismiss_request = rstd::move(args.on_dismiss_request),
        .options = rstd::move(dialog),
        .content = [item = rstd::move(content)] {
            return item;
        },
    });
}
} // namespace waywallen::vui_ui
