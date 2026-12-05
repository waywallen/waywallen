export module waywallen.vui_ui:library.model;
import rstd;
import waywallen.control;

using namespace rstd::prelude;

export namespace waywallen::vui_ui
{
struct WallpaperRecord {
    String id;
    String name;
    String wp_type;
    String preview;
    String resource;
    String content_rating;
    Vec<String> tags;
    u32    width {};
    u32    height {};
    bool   supports_item_remove {};
    bool   supports_item_unsubscribe {};
    bool   update_available {};
    bool   hidden {};
};

inline auto take_wallpaper_record(p_waywallen::p_control::p_v1::M_WallpaperEntry& entry) -> WallpaperRecord {
    return {.id = rstd::move(entry.f_id), .name = rstd::move(entry.f_name),
            .wp_type = rstd::move(entry.f_wp_type), .preview = rstd::move(entry.f_preview),
            .resource = rstd::move(entry.f_resource), .content_rating = rstd::move(entry.f_content_rating),
            .tags = rstd::move(entry.f_tags), .width = entry.f_width, .height = entry.f_height,
            .supports_item_remove = entry.f_supports_item_remove,
            .supports_item_unsubscribe = entry.f_supports_item_unsubscribe,
            .update_available = entry.f_update_available, .hidden = entry.f_hidden};
}

struct LibrarySnapshot {
    // These are published snapshots; only the feed owns the mutable working set.
    using Row = rstd::sync::Arc<WallpaperRecord>;
    using Ptr = rstd::sync::Arc<LibrarySnapshot>;
    Vec<Row> rows;
    u32      total {};
    bool     loaded {};
    bool     loading {};
    bool     has_more {};
    bool     filtered {};
    String   search_text;
    u64      filter_revision {};
    String   error;
};
} // namespace waywallen::vui_ui
