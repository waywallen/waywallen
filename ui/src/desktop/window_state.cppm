export module waywallen.vui_ui:desktop.window_state;
import rstd;
import vui.host;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;
using rstd::time::Duration;
using rstd::time::Instant;

namespace host = vui::host;

namespace waywallen::vui_ui {
namespace {
constexpr vui::Index min_width = 360;
constexpr vui::Index min_height = 420;
constexpr vui::Index max_extent = 32768;
constexpr auto state_file = "window.conf"_str;
constexpr auto state_version = "version=1"_str;

struct WindowExtent {
    vui::Index width = 948;
    vui::Index height = 632;
    auto operator==(const WindowExtent &) const -> bool = default;
};

struct WindowPlacement {
    WindowExtent extent;
    bool maximized = false;
    auto operator==(const WindowPlacement &) const -> bool = default;
};

auto window_config_dir() -> Option<PathBuf> {
    if (auto dirs = rstd::dirs::BaseDirs::detect())
        if (auto path = dirs->config_dir())
            return Some(PathBuf::from(*path).join("waywallen-vui"_str));
    return None();
}

auto width_or_default(vui::Index width) -> vui::Index {
    return width >= min_width && width <= max_extent ? width : WindowExtent {}.width;
}

auto height_or_default(vui::Index height) -> vui::Index {
    return height >= min_height && height <= max_extent ? height : WindowExtent {}.height;
}

auto read_window_placement(ref<Path> path) -> Option<WindowPlacement> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        if (metadata.unwrap_err().kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Some(WindowPlacement {});
        return None();
    }
    if (!metadata->file_type().is_file())
        return None();
    auto file = rstd::fs::File::open(path);
    if (!file)
        return None();
    Vec<u8> bytes;
    if (!rstd::io::read_to_end_limited(*file, bytes, usize(256)))
        return None();
    const auto text = rstd::str_::from_utf8(bytes.as_slice());
    if (!text)
        return None();
    auto versioned = text->strip_prefix(state_version);
    if (!versioned)
        return None();
    const auto body = versioned->strip_prefix("\nwidth="_str);
    if (!body)
        return None();
    const auto width = body->split_once("\nheight="_str);
    if (!width)
        return None();
    const auto height = width->get<1>().split_once("\nmaximized="_str);
    if (!height)
        return None();
    const auto width_value = rstd::from_str<u32>(width->get<0>().trim());
    const auto height_value = rstd::from_str<u32>(height->get<0>().trim());
    const auto maximized = height->get<1>().trim();
    if (!width_value || !height_value || (maximized != "true"_str && maximized != "false"_str))
        return None();
    return Some(WindowPlacement { { width_or_default(width_value->to_primitive()),
                                    height_or_default(height_value->to_primitive()) },
                                  maximized == "true"_str });
}

auto observed_extent(const host::Window &window) -> Option<WindowExtent> {
    const auto size = window.logical_size();
    if (!size || !vui::finite(size->width) || !vui::finite(size->height) ||
        size->width < min_width || size->height < min_height ||
        size->width > max_extent || size->height > max_extent)
        return None();
    return Some(WindowExtent { vui::Index(size->width), vui::Index(size->height) });
}
} // namespace

export class WindowState {
    enum class Restore { Done,
                         Pending,
                         Requested };
    struct GeometryCandidate {
        WindowExtent extent;
        Instant since;
    };

    Option<PathBuf> directory_ = window_config_dir();
    WindowPlacement original_, current_;
    Restore restore_ = Restore::Done;
    Option<Instant> restore_started_;
    Option<WindowExtent> non_windowed_extent_;
    Option<GeometryCandidate> candidate_;

    void update(host::Window &window, bool restoring) {
        const auto maximized = window.maximized();
        const auto mode = window.mode();
        const auto minimized = window.minimized();
        const auto suspended = window.suspended();
        if (!window.configured() || !maximized || !mode || (minimized && *minimized) || (suspended && *suspended)) {
            candidate_ = None();
            return;
        }

        const auto now = Instant::now();
        if (restore_ != Restore::Done) {
            if (*maximized) {
                restore_ = Restore::Done;
            } else if (!restoring || *mode != host::WindowMode::Windowed) {
                return;
            } else {
                if (!restore_started_)
                    restore_started_.insert(Instant(now));
                if (now - *restore_started_ >= Duration::from_secs(u64(1))) {
                    restore_ = Restore::Done;
                } else {
                    if (restore_ == Restore::Pending) {
                        auto result = window.set_maximized(true);
                        if (result.is_ok())
                            restore_ = Restore::Requested;
                        else if (result.unwrap_err() != host::WindowActionError::Unavailable)
                            restore_ = Restore::Done;
                    }
                    if (restore_ != Restore::Done)
                        return;
                }
            }
        }

        const auto extent = observed_extent(window);
        if (*mode != host::WindowMode::Windowed || *maximized) {
            if (*mode == host::WindowMode::Windowed)
                current_.maximized = true;
            non_windowed_extent_ = extent;
            candidate_ = None();
            return;
        }
        current_.maximized = false;
        if (!extent) {
            candidate_ = None();
            return;
        }
        if (window.backend() != host::WindowBackend::X11) {
            current_.extent = *extent;
            return;
        }

        // X11 geometry and window-manager state are delivered independently.
        if (non_windowed_extent_ && *non_windowed_extent_ == *extent)
            return;
        non_windowed_extent_ = None();
        if (*extent == current_.extent) {
            candidate_ = None();
        } else if (!candidate_ || candidate_->extent != *extent) {
            candidate_ = Some(GeometryCandidate { *extent, now });
        } else if (now - candidate_->since >= Duration::from_millis(u64(150))) {
            current_.extent = *extent;
            candidate_ = None();
        }
    }

  public:
    WindowState() {
        if (!directory_)
            return;
        if (auto placement = read_window_placement(directory_->join(state_file).as_path())) {
            original_ = current_ = *placement;
            restore_ = placement->maximized ? Restore::Pending : Restore::Done;
        } else {
            rstd::io::eprintln("Could not read UI window state; leaving its file unchanged");
            directory_ = None();
        }
    }

    auto width() const -> vui::Index { return current_.extent.width; }
    auto height() const -> vui::Index { return current_.extent.height; }

    void observe(host::Window &window) { update(window, true); }

    void save(host::Window &window) {
        if (!directory_)
            return;
        update(window, false);
        if (current_ == original_)
            return;
        const auto path = directory_->join(state_file);
        if (!read_window_placement(path.as_path()))
            return;
        const auto text = rstd::format("{}\nwidth={}\nheight={}\nmaximized={}\n", state_version, current_.extent.width, current_.extent.height, current_.maximized ? "true"_str : "false"_str);
        if (!rstd::fs::create_dir_all(directory_->as_path()) ||
            !rstd::fs::write_atomic(path.as_path(), text.as_str().as_bytes())) {
            rstd::io::eprintln("Could not save UI window state");
            return;
        }
        original_ = current_;
    }
};
} // namespace waywallen::vui_ui
