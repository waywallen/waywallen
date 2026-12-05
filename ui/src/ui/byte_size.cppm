export module waywallen.vui_ui:ui.byte_size;
import :l10n.remote;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui
{
export auto format_byte_size(double bytes) -> String {
    namespace words = l10n::remote;
    using Unit = String (*)();
    constexpr Unit units[]{words::info_unit_bytes, words::info_unit_kib, words::info_unit_mib,
                           words::info_unit_gib, words::info_unit_tib};
    rstd::size_t unit = 0;
    while (bytes >= 1024 && unit < 4) {
        bytes /= 1024;
        ++unit;
    }
    auto number = unit == 0 ? rstd::format("{:.0f}", bytes) : rstd::format("{:.1f}", bytes);
    if (auto fraction = number.as_str().split_once("."_str)) {
        auto separator = words::info_decimal_separator();
        number = rstd::format("{}{}{}", fraction->get<0>(), separator, fraction->get<1>());
    }
    return rstd::format("{} {}", number, units[unit]());
}
} // namespace waywallen::vui_ui
