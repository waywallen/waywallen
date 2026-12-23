export module waywallen.vui_ui:backend.probe;
import :backend.transport;
import :desktop.daemon_bus;
import rstd;
import lifetchto;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::time::Duration;

namespace waywallen::vui_ui {
namespace {
auto wait_until_ready(ControlSession &client, const lifetchto::Event &wake)
    -> coro<Result<empty, String>> {
    for (;;) {
        auto next = wake.listen();
        auto snapshot = client.drain();
        if (snapshot.phase == ControlPhase::Closed)
            co_return Err(snapshot.failure.is_empty() ? "Daemon disconnected"_Str
                                                      : rstd::move(snapshot.failure));
        for (const auto &event : snapshot.events) {
            if (event.o_payload && event.o_payload->is_status_sync() &&
                event.o_payload->as_status_sync()->f_phase == i32(2))
                co_return Ok(empty {});
        }
        co_await rstd::move(next);
    }
}

auto probe(ControlSession &client, const lifetchto::Event &wake) -> coro<Result<u32, String>> {
    auto ready = co_await rstd::async::timeout(
        rstd::async::into_future(wait_until_ready(client, wake)),
        Duration::from_secs(u64(10)));
    if (ready.is_err())
        co_return Err("Timed out waiting for a ready daemon status"_Str);
    if (ready->is_err())
        co_return Err(rstd::move(*ready).unwrap_err());

    control::M_Request health;
    health.o_payload =
        Some(control::M_Request::C_o_payload::make_health(Box<control::M_HealthRequest>::make()));
    control::M_Request wallpapers;
    auto list = Box<control::M_WallpaperListRequest>::make();
    list->f_page = u32(1);
    list->f_page_size = u32(1);
    wallpapers.o_payload =
        Some(control::M_Request::C_o_payload::make_wallpaper_list(rstd::move(list)));

    auto health_request = rstd::async::spawn(client.request(rstd::move(health)));
    auto list_request = rstd::async::spawn(client.request(rstd::move(wallpapers)));
    auto health_response = co_await rstd::move(health_request);
    auto list_response = co_await rstd::move(list_request);
    if (health_response.is_err() || list_response.is_err())
        co_return Err("Could not complete the daemon diagnostic requests"_Str);
    if (health_response->is_err())
        co_return Err(rstd::move(health_response->unwrap_err().message));
    if (list_response->is_err())
        co_return Err(rstd::move(list_response->unwrap_err().message));
    co_return Ok((**list_response).o_payload->as_wallpaper_list()->f_count);
}
} // namespace

export auto check_daemon(Option<u16> port) -> int {
    auto runtime =
        rstd::async::RuntimeBuilder::multi_thread().worker_threads(usize(1)).enable_all().build();
    if (runtime.is_err()) {
        rstd::io::eprintln("Could not create the UI runtime");
        return 1;
    }
    auto endpoint = runtime->block_on(discover_daemon({ .explicit_port = port }));
    if (endpoint.is_err()) {
        rstd::io::eprintln("{}", endpoint.unwrap_err().message.as_str());
        return 1;
    }
    auto wake = Arc<lifetchto::Event>::make();
    auto connection = ControlSession::start(
        runtime->handle(),
        endpoint->port,
        ControlSession::Wake::make([wake = wake.clone()] {
            wake->notify();
        }));
    if (connection.is_err()) {
        rstd::io::eprintln("{}", connection.unwrap_err().as_str());
        return 1;
    }
    auto client = rstd::move(connection).unwrap();
    auto result = runtime->block_on(probe(client, *wake));
    runtime->block_on(client.close());
    if (result.is_err()) {
        rstd::io::eprintln("{}", result.unwrap_err().as_str());
        return 1;
    }
    rstd::io::println("Waywallen daemon ready; health and wallpaper list received ({} wallpapers)",
                      *result);
    return 0;
}
} // namespace waywallen::vui_ui
