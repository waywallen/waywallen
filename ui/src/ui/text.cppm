export module waywallen.vui_ui:ui.text;
import rstd;
import vui.material3;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
namespace cx = vui::compose;
namespace mat = vui::material3;

export auto wrapped_text(String text, mat::TypographyRole role, vui::Color color,
                         cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = rstd::move(text),
        .role = role,
        .color = Some(color),
        .modifier = rstd::move(modifier),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
}
} // namespace waywallen::vui_ui
