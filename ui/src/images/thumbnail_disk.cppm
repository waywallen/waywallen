module;
#include <fcntl.h>
#include <sys/stat.h>

export module waywallen.vui_ui:images.thumbnail_disk;
import :settings.disk_cache_preferences;
import rstd;
import lifetchto;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::fs::Dir;
using rstd::fs::OpenOptions;
using rstd::path::PathBuf;
using rstd::async::RuntimeHandle;
using rstd::async::coro;

namespace waywallen::vui_ui {
export using ThumbnailDiskCache = lifetchto::http::DiskCache;

export enum class ThumbnailCacheNotice { None,
                                         Cleared,
                                         Failed };

export template <unsigned DefaultMiB>
struct ThumbnailCacheView {
    u64 bytes_used {};
    u32 maximum_mib { DefaultMiB };
    bool available {}, busy {};

    auto operator==(const ThumbnailCacheView &) const -> bool = default;
};

export template <class View>
struct ThumbnailCacheUpdate {
    View view;
    ThumbnailCacheNotice notice { ThumbnailCacheNotice::None };
};

namespace {
auto open_cache_dir(const Dir &parent, ref<str> name) -> Option<Dir> {
    auto path = PathBuf::from(name);
    (void)parent.create_dir(path.as_path());
    return parent
        .open_dir_with(path.as_path(), OpenOptions::make().read(true).custom_flags(i32(O_NOFOLLOW)))
        .ok();
}
} // namespace

auto open_thumbnail_disk_dir(ref<str> name) -> Option<Dir> {
    auto dirs = rstd::dirs::BaseDirs::detect_xdg();
    if (!dirs)
        return None();
    auto base = dirs->cache_dir();
    if (!base || !rstd::fs::create_dir_all(*base))
        return None();
    auto root = Dir::open(*base);
    if (!root)
        return None();
    auto app = open_cache_dir(*root, "waywallen"_str);
    if (!app)
        return None();
    auto dir = open_cache_dir(*app, name);
    if (!dir || ::fchmod(dir->as_raw_fd(), 0700) != 0)
        return None();
    return dir;
}

export auto thumbnail_disk_capacity(u32 mib) -> usize {
    return usize(disk_cache_mib.to_primitive()) * usize(mib.to_primitive());
}

export auto open_thumbnail_disk_cache(RuntimeHandle runtime, u32 mib) -> coro<Option<ThumbnailDiskCache>> {
    auto pending = runtime.spawn_blocking([] {
        return open_thumbnail_disk_dir("http-thumbnails-v2"_str);
    });
    if (pending.is_err())
        co_return None();
    auto opened = co_await rstd::move(pending).unwrap();
    if (!opened || !*opened)
        co_return None();
    auto cache = co_await ThumbnailDiskCache::open(rstd::move(runtime), rstd::move(opened).unwrap().unwrap(), { .max_bytes = thumbnail_disk_capacity(mib) });
    co_return rstd::move(cache).ok();
}
} // namespace waywallen::vui_ui
