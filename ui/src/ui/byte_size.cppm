export module waywallen.vui_ui:ui.byte_size;
import :l10n.remote;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui
{
export auto format_byte_size(double bytes, const l10n::remote::Messages& words) -> String {
    using Messages = l10n::remote::Messages;
    using Unit = String (Messages::*)() const;
    constexpr Unit units[]{&Messages::info_unit_bytes, &Messages::info_unit_kib, &Messages::info_unit_mib,
                           &Messages::info_unit_gib, &Messages::info_unit_tib};
    rstd::size_t unit = 0;
    while (bytes >= 1024 && unit < 4) {
        bytes /= 1024;
        ++unit;
    }
    auto number = unit == 0 ? rstd::format("{:.0f}", bytes) : rstd::format("{:.1f}", bytes);
    if (auto fraction = number.as_str().split_once("."_str)) {
        auto separator = words.info_decimal_separator();
        number = rstd::format("{}{}{}", fraction->get<0>(), separator, fraction->get<1>());
    }
    return rstd::format("{} {}", number, (words.*units[unit])());
}
} // namespace waywallen::vui_ui
