export module waywallen.vui_ui:library.model;
import :images.thumbnail_request;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace waywallen::vui_ui {
enum class WallpaperRemoval { None,
                              Trash,
                              Download,
                              Plugin };

inline auto wallpaper_removal(const p_waywallen::p_control::p_v1::M_WallpaperEntry &entry) -> WallpaperRemoval {
    using Wire = p_waywallen::p_control::p_v1::E_WallpaperRemoval;
    if (!entry.f_supports_item_remove || entry.f_supports_item_unsubscribe)
        return WallpaperRemoval::None;
    switch (static_cast<Wire>(entry.f_removal.to_primitive())) {
    case Wire::v_WALLPAPER_REMOVAL_TRASH:
        return WallpaperRemoval::Trash;
    case Wire::v_WALLPAPER_REMOVAL_DOWNLOAD:
        return WallpaperRemoval::Download;
    case Wire::v_WALLPAPER_REMOVAL_PLUGIN:
        return WallpaperRemoval::Plugin;
    default:
        return WallpaperRemoval::None;
    }
}

struct RemovalCounts {
    u32 trash {}, downloads {}, plugins {};

    auto total() const -> u32 { return trash + downloads + plugins; }
    void add(WallpaperRemoval kind) {
        switch (kind) {
        case WallpaperRemoval::Trash:
            ++trash;
            break;
        case WallpaperRemoval::Download:
            ++downloads;
            break;
        case WallpaperRemoval::Plugin:
            ++plugins;
            break;
        case WallpaperRemoval::None:
            break;
        }
    }
    auto operator==(const RemovalCounts &) const -> bool = default;
};

struct WallpaperRecord {
    String id;
    String name;
    String wp_type;
    String preview;
    String resource;
    ThumbnailRequest preview_request;
    String content_rating;
    Vec<String> tags;
    u32 width {};
    u32 height {};
    WallpaperRemoval removal {};
    bool supports_item_unsubscribe {};
    bool update_available {};
    bool hidden {};
};

inline auto thumbnail_resource(const p_waywallen::p_control::p_v1::M_WallpaperEntry &entry) -> ThumbnailResource {
    if (entry.f_wp_type.as_str() == "video"_str)
        return ThumbnailResource::Video;
    using Wire = p_waywallen::p_control::p_v1::E_WallpaperSubType;
    return static_cast<Wire>(entry.f_sub_type.to_primitive()) == Wire::v_WALLPAPER_SUB_TYPE_TIMELINE
               ? ThumbnailResource::Timeline
               : ThumbnailResource::Image;
}

inline auto take_wallpaper_record(p_waywallen::p_control::p_v1::M_WallpaperEntry &entry) -> WallpaperRecord {
    const auto resource = thumbnail_resource(entry);
    const bool use_resource = resource == ThumbnailResource::Video || entry.f_wp_type.as_str() == "image"_str;
    const auto fallback = use_resource ? entry.f_resource.as_str() : ref<str>();
    auto preview = ThumbnailRequest::from_sources(entry.f_preview.as_str(), fallback, 512, {}, resource);
    return { .id = rstd::move(entry.f_id), .name = rstd::move(entry.f_name), .wp_type = rstd::move(entry.f_wp_type), .preview = rstd::move(entry.f_preview), .resource = rstd::move(entry.f_resource), .preview_request = rstd::move(preview), .content_rating = rstd::move(entry.f_content_rating), .tags = rstd::move(entry.f_tags), .width = entry.f_width, .height = entry.f_height, .removal = wallpaper_removal(entry), .supports_item_unsubscribe = entry.f_supports_item_unsubscribe, .update_available = entry.f_update_available, .hidden = entry.f_hidden };
}

struct LibrarySnapshot {
    // These are published snapshots; only the feed owns the mutable working set.
    using Row = rstd::sync::Arc<WallpaperRecord>;
    using Ptr = rstd::sync::Arc<LibrarySnapshot>;
    Vec<Row> rows;
    u32 total {};
    bool loaded {};
    bool loading {};
    bool has_more {};
    bool filtered {};
    String search_text;
    u64 filter_revision {};
    String error;
};
} // namespace waywallen::vui_ui
