export module waywallen.vui_ui:images.thumbnail_cache;
import :settings.disk_cache_preferences;
import rstd;

using namespace rstd::prelude;

export namespace waywallen::vui_ui {
enum class ThumbnailCacheNotice { None,
                                  Cleared,
                                  Failed };

template <unsigned DefaultMiB>
struct ThumbnailCacheView {
    u64 bytes_used {};
    u32 maximum_mib { DefaultMiB };
    bool available {}, busy {};

    auto operator==(const ThumbnailCacheView &) const -> bool = default;
};

template <class View>
struct ThumbnailCacheUpdate {
    View view;
    ThumbnailCacheNotice notice { ThumbnailCacheNotice::None };
};

using LocalThumbnailCacheNotice = ThumbnailCacheNotice;
using LocalThumbnailCacheView = ThumbnailCacheView<local_cache_default_mib.to_primitive()>;
using LocalThumbnailCacheUpdate = ThumbnailCacheUpdate<LocalThumbnailCacheView>;

using NetworkThumbnailCacheView = ThumbnailCacheView<network_cache_default_mib.to_primitive()>;
using NetworkThumbnailCacheNotice = ThumbnailCacheNotice;
using NetworkThumbnailCacheUpdate = ThumbnailCacheUpdate<NetworkThumbnailCacheView>;
} // namespace waywallen::vui_ui
