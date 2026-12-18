module;
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <endian.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

export module waywallen.vui_ui:images.thumbnail_video;
import :images.thumbnail_decode;
import :images.thumbnail_request;
import rstd;
import vui;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
namespace {
using Clock = std::chrono::steady_clock;

// A cache miss runs on the image loader's bounded worker pool. Pass the
// already validated file as stdin, never a URL or a reopened user path.
struct VideoProbe {
    int output = -1;
    pid_t pid = -1;

    VideoProbe() = default;
    VideoProbe(const VideoProbe &) = delete;
    VideoProbe &operator=(const VideoProbe &) = delete;

    ~VideoProbe() {
        if (output >= 0)
            ::close(output);
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }

    bool spawn(int input, int writer, unsigned edge, posix_spawn_file_actions_t &actions) {
        if (::posix_spawn_file_actions_adddup2(&actions, input, STDIN_FILENO) != 0 ||
            ::posix_spawn_file_actions_adddup2(&actions, writer, STDOUT_FILENO) != 0)
            return false;
        char name[] = "waywallen-probe", mode[] = "--thumbnail", size[16];
        std::snprintf(size, sizeof(size), "%u", edge);
        char *args[] = { name, mode, size, nullptr };

        // Match the daemon's lookup order: explicit override, sibling, then PATH.
        char sibling[PATH_MAX + sizeof(name)] {};
        const char *tool = std::getenv("WAYWALLEN_PROBE_BIN");
        if (!tool && ::readlink("/proc/self/exe", sibling, PATH_MAX) > 0) {
            if (auto slash = std::strrchr(sibling, '/')) {
                std::memcpy(slash + 1, name, sizeof(name));
                if (::access(sibling, X_OK) == 0)
                    tool = sibling;
            }
        }
        pid_t child;
        if (::posix_spawnp(&child, tool ? tool : name, &actions, nullptr, args, environ) != 0)
            return false;
        pid = child;
        return true;
    }

    bool start(int input, unsigned edge) {
        int pipe[2];
        if (::pipe2(pipe, O_CLOEXEC) != 0)
            return false;
        output = pipe[0];
        bool started = false;
        posix_spawn_file_actions_t actions;
        if (::posix_spawn_file_actions_init(&actions) == 0) {
            started = spawn(input, pipe[1], edge, actions);
            ::posix_spawn_file_actions_destroy(&actions);
        }
        ::close(pipe[1]);
        return started;
    }

    bool read_exact(void *data, size_t remaining, const vui::AsyncImageCancellation &cancel, Clock::time_point deadline) {
        auto bytes = static_cast<unsigned char *>(data);
        while (remaining && !cancel.cancelled() && Clock::now() < deadline) {
            pollfd fd { output, POLLIN, 0 };
            const int ready = ::poll(&fd, 1, 50);
            if (!ready || (ready < 0 && errno == EINTR))
                continue;
            if (ready < 0)
                return false;
            const auto count = ::read(output, bytes, remaining);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                return false;
            bytes += count;
            remaining -= count;
        }
        return remaining == 0;
    }

    bool finished(const vui::AsyncImageCancellation &cancel, Clock::time_point deadline) {
        while (!cancel.cancelled() && Clock::now() < deadline) {
            int status;
            const auto result = ::waitpid(pid, &status, WNOHANG);
            if (result == pid) {
                pid = -1;
                return WIFEXITED(status) && WEXITSTATUS(status) == 0;
            }
            if (result < 0 && errno != EINTR) {
                pid = -1;
                return false;
            }
            ::usleep(1000);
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
    VideoProbe probe;
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    if (!probe.start((*file.check)->as_raw_fd(), edge))
        return Err(failure());

    // --thumbnail emits two little-endian u32 dimensions followed by RGBA8.
    uint32_t size[2];
    if (!probe.read_exact(size, sizeof(size), cancel, deadline))
        return Err(failure());
    const auto width = le32toh(size[0]), height = le32toh(size[1]);
    if (!width || !height || width > edge || height > edge)
        return Err(failure());
    const usize length(width * height * 4);
    auto pixels = rstd::bytes::BytesMut::try_with_capacity_in(length, vui::image_allocator(vui::ImageMemoryKind::Pixels));
    if (!pixels)
        return Err(vui::ImageReadError { Stage::Limit });
    if (!probe.read_exact(pixels->data(), length.to_primitive(), cancel, deadline) || !probe.finished(cancel, deadline))
        return Err(failure());
    [[unsafe]] { pixels->advance_mut_unchecked(length); }
    auto image = vui::ImageData::rgba8_srgb_owned(width, height, pixels->freeze(), spec.options.density);
    if (!image)
        return Err(vui::ImageReadError { Stage::Pixels, {}, Some(image.unwrap_err()) });
    return Ok(vui::DecodedImage { rstd::move(image).unwrap(), width, height });
}
} // namespace waywallen::vui_ui
