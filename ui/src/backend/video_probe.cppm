export module waywallen.vui_ui:backend.video_probe;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::process::Command;
using rstd::process::Stdio;
using rstd::time::Duration;
using rstd::time::Instant;

namespace waywallen::vui_ui {
namespace {
auto probe_command() -> Command {
    if (auto path = rstd::env::var_os("WAYWALLEN_PROBE_BIN"_str))
        return Command::make(path->as_os_str());
    auto sibling = rstd::fs::read_link(ref<Path>("/proc/self/exe"_str));
    if (sibling && sibling->pop()) {
        sibling->push(ref<Path>("waywallen-probe"_str));
        auto info = rstd::fs::metadata(sibling->as_path());
        if (info && info->is_file() && (info->permissions().mode().to_primitive() & 0111))
            return Command::make(sibling->as_path().as_os_str());
    }
    return Command::make("waywallen-probe"_str);
}

} // namespace

export auto run_video_probe(ref<Path> input, ref<Path> output, vui::Index edge, const vui::AsyncImageCancellation &cancel) -> bool {
    if (cancel.cancelled())
        return false;
    auto command = probe_command();
    auto size = rstd::format("{}", edge);
    command.arg("--thumbnail"_str).arg(size.as_str());
    command.arg("--input"_str).arg(input.as_os_str());
    command.arg("--output"_str).arg(output.as_os_str());
    command.set_stdin(Stdio::null()).set_stdout(Stdio::null());
    auto child = command.spawn();
    if (!child)
        return false;
    const auto started = Instant::now();
    while (!cancel.cancelled() && started.elapsed() < Duration::from_secs(u64(10))) {
        auto status = child->try_wait();
        if (!status)
            break;
        if (*status)
            return (*status)->success();
        rstd::thread::sleep(Duration::from_millis(u64(10)));
    }
    (void)child->kill();
    (void)child->wait();
    return false;
}
} // namespace waywallen::vui_ui
