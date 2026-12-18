#include <charconv>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

import waywallen.probe;
import wavsen.decode;
import rstd;

namespace
{
using namespace rstd::literals;

// One shot mode. stdin is a regular file, stdout is two little-endian u32
// dimensions followed by tightly packed RGBA8. No JSON handshake in this mode.
int thumbnail(std::string_view edge) {
    unsigned   size {};
    const auto end    = edge.data() + edge.size();
    const auto parsed = std::from_chars(edge.data(), end, size);
    if (parsed.ec != std::errc {} || parsed.ptr != end || ! size || size > 512) return 2;
    struct stat info {};
    if (fstat(STDIN_FILENO, &info) != 0 || ! S_ISREG(info.st_mode)) return 2;
    auto frame =
        wavsen::decode::extract_thumbnail("/proc/self/fd/0"_str, { .max_edge = rstd::u32(size) });
    if (! frame) return 1;
    const auto width = frame->width.to_le_bytes(), height = frame->height.to_le_bytes();
    auto       out = rstd::io::stdout();
    if (! rstd::io::write_all(out, width.as_slice()) ||
        ! rstd::io::write_all(out, height.as_slice()))
        return 1;
    auto pixels = rstd::bytes::Bytes::from_vec(rstd::move(frame->data));
    return rstd::io::write_all(out, pixels.as_slice()).is_ok() ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) return waywallen::probe::run();
    if (argc == 3 && std::string_view(argv[1]) == "--thumbnail") return thumbnail(argv[2]);
    return 2;
}
