export module waywallen.vui_ui;
import :window;
import :window.start_page;
import :backend.probe;
import rstd;
import rstd.argparse;
import rstd.log;

using namespace rstd::prelude;
using namespace rstd::literals;

extern "C++" int main(int argc, char **argv) {
    using rstd::argparse::Arg;
    auto command = rstd::argparse::Command::make("waywallen-ui"_str);
    command.about("Manage desktop wallpapers"_str);
    command.version(LITO_PKG_VERSION ""_str);
    const auto port =
        command.add_arg(Arg<u16>::value("ws-port"_str, rstd::argparse::from_str_parser<u16>())
                            .long_name("ws-port"_str)
                            .help("Connect to a specific local daemon port"_str));
    const auto smoke =
        command.add_arg(Arg<bool>::flag("smoke"_str)
                            .long_name("smoke"_str)
                            .help("Open the window and exit after the first frame"_str));
    const auto diagnostics = command.add_arg(
        Arg<bool>::flag("diagnostics"_str)
            .long_name("diagnostics"_str)
            .help("Show Vui frame, RAM, and VRAM diagnostics"_str));
    const auto check =
        command.add_arg(Arg<bool>::flag("check-daemon"_str)
                            .long_name("check-daemon"_str)
                            .help("Check the daemon connection without opening a window"_str));
    const auto smoke_connected = command.add_arg(
        Arg<bool>::flag("smoke-connected"_str)
            .long_name("smoke-connected"_str)
            .help("Exit after presenting a frame with a ready daemon connection"_str));
    const auto smoke_library = command.add_arg(
        Arg<u32>::value("smoke-library"_str, rstd::argparse::from_str_parser<u32>())
            .long_name("smoke-library"_str)
            .help("Exit after presenting a frame with the given number of indexed wallpapers"_str));
    const auto page = command.add_arg(
        Arg<String>::value("page"_str, rstd::argparse::string_parser())
            .long_name("page"_str)
            .value_name("PAGE"_str)
            .help("Open on a page: wallpapers, discover, displays, status, plugins, settings or about. A running window in single-instance mode switches to it"_str));

    rstd::env::args_init(argc, argv);
    static const auto logger = rstd::env::var("RSTD_LOG"_str).is_ok()
                                   ? rstd::log::EnvLogger {}
                                   : rstd::log::EnvLogger { "vui.compose.transition=warn"_str };
    if (rstd::log::set_logger(logger))
        rstd::log::set_max_level(logger.filter());
    auto args = rstd::iter::from_iter<Vec<rstd::ffi::OsString>>(rstd::env::args_os());
    auto parser = rstd::move(command).build().unwrap();
    auto parsed = parser.parse_from(rstd::move(args));
    if (parsed.is_err()) {
        rstd::io::eprintln("{}", parser.render_error(parsed.as_ref().unwrap_err()).text());
        return 2;
    }
    if (parsed->is_Display()) {
        rstd::io::println("{}", parsed->as_Display().request.text());
        return parsed->as_Display().request.exit_code().to_primitive();
    }
    auto matches = rstd::move(*parsed).as_Parsed().value;
    const auto ws_port = matches.get_one(port).unwrap().map([](auto value) {
        return *value;
    });
    if (ws_port && *ws_port == u16()) {
        rstd::io::eprintln("--ws-port requires a nonzero port");
        return 2;
    }
    if (matches.get_one(check).unwrap().is_some_and([](auto value) {
            return *value;
        }))
        return waywallen::vui_ui::check_daemon(ws_port);
    const auto run_smoke = matches.get_one(smoke).unwrap().is_some_and([](auto value) {
        return *value;
    });
    const auto run_connected =
        matches.get_one(smoke_connected).unwrap().is_some_and([](auto value) {
            return *value;
        });
    const auto library_count = matches.get_one(smoke_library).unwrap().map([](auto value) {
        return *value;
    });
    if (library_count && *library_count == u32()) {
        rstd::io::eprintln("--smoke-library requires a nonzero wallpaper count");
        return 2;
    }
    Option<waywallen::vui_ui::StartPage> start_page;
    if (auto name = matches.get_one(page).unwrap()) {
        start_page = waywallen::vui_ui::parse_start_page((*name)->as_str());
        if (!start_page)
            rstd::io::eprintln("Unknown page \"{}\"; expected one of: {}. Opening the default page", (*name)->as_str(), waywallen::vui_ui::start_page_list);
    }
    return waywallen::vui_ui::run_window({ .ws_port = ws_port,
                                           .smoke = run_smoke || run_connected,
                                           .require_connection = run_connected,
                                           .library_count = library_count,
                                           .page = start_page,
                                           .diagnostics = matches.get_one(diagnostics).unwrap().is_some_and([](auto value) {
                                               return *value;
                                           }) });
}
