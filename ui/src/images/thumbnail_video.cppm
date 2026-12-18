module;
#include <cerrno>
#include <poll.h>
#include <unistd.h>

export module waywallen.vui_ui:images.thumbnail_video;
import :images.thumbnail_decode;
import :images.thumbnail_request;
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

struct VideoProbe {
    rstd::process::Child child;
    const vui::AsyncImageCancellation &cancel;
    Instant started = Instant::now();

    ~VideoProbe() {
        if (!child.status) {
            (void)child.kill();
            (void)child.wait();
        }
    }

    bool active() const { return !cancel.cancelled() && started.elapsed() < Duration::from_secs(u64(10)); }

    bool read_exact(void *data, rstd::size_t remaining) {
        auto bytes = static_cast<unsigned char *>(data);
        pollfd fd { child.stdout_pipe->as_raw_fd(), POLLIN, 0 };
        while (remaining && active()) {
            const int ready = ::poll(&fd, 1, 50);
            if (!ready || (ready < 0 && errno == EINTR))
                continue;
            if (ready < 0)
                return false;
            const auto count = ::read(fd.fd, bytes, remaining);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                return false;
            bytes += count;
            remaining -= count;
        }
        return remaining == 0;
    }

    bool finished() {
        while (active()) {
            auto status = child.try_wait();
            if (!status)
                return false;
            if (*status)
                return (*status)->success();
            rstd::thread::sleep(Duration::from_millis(u64(1)));
        }
        return false;
    }
};
} // namespace

export auto video_preview(const LocalThumbnailFile &file, const vui::ImageDecodeSpec &spec, const vui::AsyncImageCancellation &cancel)
    -> Result<vui::DecodedImage, vui::ImageReadError> {
    using Stage = vui::ImageReadStage;
    const auto failure = [&] {
        return vui::ImageReadError { cancel.cancelled() ? Stage::Cancelled : Stage::Decode };
    };
    const auto edge = spec.max_width;
    if (!file.check || !edge || edge > thumbnail_extent || cancel.cancelled())
        return Err(failure());
    auto input = (*file.check)->try_clone();
    if (!input)
        return Err(failure());
    auto command = probe_command();
    auto size = rstd::format("{}", edge);
    command.arg("--thumbnail"_str).arg(size.as_str())
        .set_stdin(rstd::into(rstd::move(input).unwrap()))
        .set_stdout(Stdio::piped());
    auto child = command.spawn();
    if (!child)
        return Err(failure());
    VideoProbe probe { rstd::move(child).unwrap(), cancel };

    // --thumbnail emits two little-endian u32 dimensions followed by RGBA8.
    rstd::array<u8, 4> w {}, h {};
    if (!probe.read_exact(w.data(), 4) || !probe.read_exact(h.data(), 4))
        return Err(failure());
    const auto width = u32::from_le_bytes(w).to_primitive(), height = u32::from_le_bytes(h).to_primitive();
    if (!width || !height || width > edge || height > edge)
        return Err(failure());
    const usize length(width * height * 4);
    auto pixels = rstd::bytes::BytesMut::try_with_capacity_in(length, vui::image_allocator(vui::ImageMemoryKind::Pixels));
    if (!pixels)
        return Err(vui::ImageReadError { Stage::Limit });
    if (!probe.read_exact(pixels->data(), length.to_primitive()) || !probe.finished())
        return Err(failure());
    [[unsafe]] { pixels->advance_mut_unchecked(length); }
    auto image = vui::ImageData::rgba8_srgb_owned(width, height, pixels->freeze(), spec.options.density);
    if (!image)
        return Err(vui::ImageReadError { Stage::Pixels, {}, Some(image.unwrap_err()) });
    return Ok(vui::DecodedImage { rstd::move(image).unwrap(), width, height });
}
} // namespace waywallen::vui_ui
