export module waywallen.vui_ui:window;
import rstd;

using namespace rstd::prelude;

export namespace waywallen::vui_ui
{
struct WindowOptions {
    Option<u16> ws_port;
    bool        smoke {};
    bool        require_connection {};
    Option<u32> library_count;
    bool        diagnostics {};
};

auto run_window(WindowOptions options) -> int;
} // namespace waywallen::vui_ui
