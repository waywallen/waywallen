export module waywallen.vui_ui:playlists.mode;
import rstd;
import waywallen.control;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
namespace control = p_waywallen::p_control::p_v1;

export enum class PlaylistMode { Sequential,
                                 Shuffle,
                                 Random };

auto playlist_mode_from_wire(i32 wire) -> PlaylistMode {
    using Mode = control::E_PlaylistMode;
    const auto mode = control::known_E_PlaylistMode(wire);
    if (mode && *mode == Mode::v_SHUFFLE)
        return PlaylistMode::Shuffle;
    if (mode && *mode == Mode::v_RANDOM)
        return PlaylistMode::Random;
    return PlaylistMode::Sequential;
}

auto playlist_mode_to_wire(PlaylistMode mode) -> i32 {
    using Wire = control::E_PlaylistMode;
    const auto value = mode == PlaylistMode::Shuffle  ? Wire::v_SHUFFLE
                       : mode == PlaylistMode::Random ? Wire::v_RANDOM
                                                      : Wire::v_SEQUENTIAL;
    return i32(static_cast<int>(value));
}
} // namespace waywallen::vui_ui
