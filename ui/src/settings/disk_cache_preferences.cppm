export module waywallen.vui_ui:settings.disk_cache_preferences;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;

namespace waywallen::vui_ui {
export inline constexpr u32 disk_cache_minimum_mib { 0 };
export inline constexpr u32 disk_cache_maximum_mib { 6144 };
export inline constexpr u32 disk_cache_step_mib { 512 };
export inline constexpr u64 disk_cache_mib { 1024 * 1024 };
export inline constexpr u32 network_cache_default_mib { 1024 };
export inline constexpr u32 local_cache_default_mib { 512 };

export constexpr auto valid_disk_cache_maximum(u32 mib) -> bool {
    return mib >= disk_cache_minimum_mib && mib <= disk_cache_maximum_mib &&
           mib % disk_cache_step_mib == u32 {};
}

namespace {
constexpr auto network_filename = "network-cache.conf"_str;
constexpr auto local_filename = "local-cache.conf"_str;
constexpr auto version = "version=1\nmaximum_mib="_str;
constexpr u32 version_one_step_mib { 256 };

auto config_dir() -> Option<PathBuf> {
    if (auto dirs = rstd::dirs::BaseDirs::detect())
        if (auto path = dirs->config_dir())
            return Some(PathBuf::from(*path).join("waywallen-vui"_str));
    return None();
}

auto load(ref<Path> path, u32 fallback) -> Option<u32> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        if (metadata.unwrap_err().kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Some(fallback);
        return None();
    }
    if (!metadata->file_type().is_file())
        return None();
    auto file = rstd::fs::File::open(path);
    if (!file)
        return None();
    Vec<u8> bytes;
    if (!rstd::io::read_to_end_limited(*file, bytes, usize(128)))
        return None();
    auto text = rstd::str_::from_utf8(bytes.as_slice());
    if (!text || !text->starts_with(version))
        return None();
    auto value = rstd::from_str<u32>(text->get(version.len(), text->len()).unwrap().trim());
    if (!value || *value > disk_cache_maximum_mib || *value % version_one_step_mib != u32 {})
        return None();
    return value.ok();
}

auto read_preference(ref<str> filename, u32 fallback) -> Option<u32> {
    auto dir = config_dir();
    if (!dir)
        return None();
    auto value = load(dir->join(filename).as_path(), fallback);
    if (!value)
        return None();
    // Round up so a legacy 256 MiB limit never disables the cache.
    return Some((*value + disk_cache_step_mib - u32(1)) / disk_cache_step_mib * disk_cache_step_mib);
}

auto save_preference(ref<str> filename, u32 fallback, u32 mib) -> bool {
    if (!valid_disk_cache_maximum(mib))
        return false;
    auto dir = config_dir();
    if (!dir)
        return false;
    const auto path = dir->join(filename);
    const auto previous = load(path.as_path(), fallback);
    if (!previous)
        return false;
    if (*previous == mib)
        return true;
    const auto text = rstd::format("{}{}\n", version, mib);
    return rstd::fs::create_dir_all(dir->as_path()).is_ok() &&
           rstd::fs::write_atomic(path.as_path(), text.as_str().as_bytes()).is_ok();
}
} // namespace

export auto read_network_cache_preference() -> Option<u32> {
    return read_preference(network_filename, network_cache_default_mib);
}

export auto read_local_cache_preference() -> Option<u32> {
    return read_preference(local_filename, local_cache_default_mib);
}

export auto save_network_cache_preference(u32 mib) -> bool {
    return save_preference(network_filename, network_cache_default_mib, mib);
}

export auto save_local_cache_preference(u32 mib) -> bool {
    return save_preference(local_filename, local_cache_default_mib, mib);
}
} // namespace waywallen::vui_ui
