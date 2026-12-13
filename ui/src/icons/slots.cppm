export module waywallen.vui_ui:icons.slots;
export import :icons;
import rstd;
import vui.material3;

using namespace rstd::prelude;

namespace cx = vui::compose;
namespace mat = vui::material3;

export namespace waywallen::vui_ui::icons {
auto render(mat::VectorIcon glyph, vui::Scalar size, vui::Color color, bool filled = false)
    -> cx::Element {
    auto icon = mat::symbol(glyph, size, color, filled ? 1 : 0);
    return icon ? rstd::move(icon).unwrap() : cx::Element {};
}

auto slot(mat::VectorIcon glyph, bool filled = false) -> mat::ButtonSlot {
    return mat::ButtonSlot { [glyph, filled](const mat::ButtonContentScope &scope) {
        return render(glyph, scope.icon_size, scope.color, filled);
    } };
}
}
