export module waywallen.vui_ui:presentation.targets;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using rstd::sync::Arc;

namespace pb = p_waywallen::p_control::p_v1;

export namespace waywallen::vui_ui {
enum class TargetKind {
    Display,
    Canvas
};
enum class DisplayRole {
    Desktop,
    LockScreen,
    Unknown
};
enum class PresentationState {
    Unknown,
    Stopped,
    Starting,
    Paused,
    Playing
};

struct TargetRect {
    i32 x;
    i32 y;
    u32 width;
    u32 height;

    bool operator==(const TargetRect &other) const = default;
};

struct TargetSize {
    u32 width;
    u32 height;

    bool operator==(const TargetSize &) const = default;
};

enum class FillMode { Unknown,
                      Stretch,
                      Fit,
                      Crop,
                      Center };
enum class Rotation { Unknown,
                      Normal,
                      Clockwise90,
                      Clockwise180,
                      Clockwise270 };
enum class Flip { Unknown,
                  None,
                  Horizontal,
                  Vertical,
                  Both };
enum class LayoutSource { Unknown,
                          Global,
                          Display,
                          Wallpaper,
                          Canvas };

auto encode_fill_mode(FillMode value) -> i32;
auto encode_rotation(Rotation value) -> i32;
auto encode_flip(Flip value) -> i32;

struct LayoutLocation {
    u32 x;
    u32 y;

    bool operator==(const LayoutLocation &) const = default;
};

struct LayoutPreferences {
    FillMode fill_mode;
    Rotation rotation;
    Flip flip;
    LayoutLocation location;
    bool location_set;

    bool operator==(const LayoutPreferences &) const = default;
};

auto project_layout_preferences(const Option<Box<pb::M_LayoutPrefs>> &value) -> Option<LayoutPreferences>;

struct LayoutOverride {
    Option<FillMode> fill_mode;
    Option<Rotation> rotation;
    Option<Flip> flip;
    Option<LayoutLocation> location;
    bool legacy_alignment {};

    auto is_empty() const -> bool {
        return !fill_mode && !rotation && !flip && !location && !legacy_alignment;
    }
    bool operator==(const LayoutOverride &) const = default;
};

struct DisplayLink {
    String renderer_id;
    i32 z_order;
    bool active;

    bool operator==(const DisplayLink &) const = default;
};

struct DisplayCondition {
    i32 kind;
    i32 origin;
    String reason;
    String renderer_id;
    u64 display_id;

    bool operator==(const DisplayCondition &) const = default;
};

struct PresentationBackend {
    String name;
    String state;
    String desktop;
    String binary;
    String reason;
    String flatpak_id;

    bool operator==(const PresentationBackend &) const = default;
};

struct TargetDisplay {
    u64 id;
    String label;
    String name;
    String alias;
    String settings_key;
    String canvas_id;
    u32 width;
    u32 height;
    u32 refresh_mhz;
    DisplayRole role;
    bool selectable;
    bool paused;
    bool manual_paused;
    u32 unsupported_window_exclusions {};
    bool supports_color_transform {};
    Option<TargetRect> canvas_rect;
    LayoutOverride layout_override;
    Option<LayoutPreferences> display_layout;
    Option<LayoutPreferences> effective_layout;
    LayoutSource effective_layout_source;
    Vec<DisplayLink> links;
    Vec<DisplayCondition> conditions;

    auto display_label() const -> String;
    bool operator==(const TargetDisplay &) const = default;
};

struct TargetCanvasMember {
    String settings_key;
    Vec<u64> display_ids;
    Option<TargetRect> rect;
    Option<TargetRect> effective_rect;
    Option<TargetSize> minimum_scale_to;
    bool aspect_locked;

    bool operator==(const TargetCanvasMember &) const = default;
};

struct TargetCanvas {
    String id;
    String name;
    String wallpaper_id;
    u64 revision {};
    Vec<TargetCanvasMember> members;
    Option<TargetRect> extent;
    LayoutOverride layout_override;
    Option<LayoutPreferences> effective_layout;

    auto online_display_count() const -> usize {
        usize count {};
        for (const auto &member : members)
            count += member.display_ids.len();
        return count;
    }
    bool operator==(const TargetCanvas &) const = default;
};

struct PresentationTarget {
    String key;
    String label;
    TargetKind kind;
    Vec<u64> display_ids;
    String canvas_id;
};

struct WallpaperPresentation {
    struct Target {
        u64 display_id {};
        String canvas_id;

        auto key() const -> String;
        auto operator==(const Target &other) const -> bool = default;
    };
    String wallpaper_id;
    Vec<Target> targets;
    PresentationState state;

    bool operator==(const WallpaperPresentation &) const = default;
};

struct TargetSnapshot {
    using Ptr = Arc<TargetSnapshot>;
    Vec<Arc<TargetDisplay>> displays;
    Vec<Arc<TargetCanvas>> canvases;
    Vec<PresentationTarget> targets;
    Vec<WallpaperPresentation> presentations;
    bool displays_known {};
    u64 canvas_revision {};
    bool canvases_known {};
    Option<PresentationBackend> backend;

    // The daemon reports one aggregate state per wallpaper; a key filters target membership.
    auto presentation_state(ref<str> wallpaper_id, ref<str> target_key) const -> PresentationState;
    auto target_summary(const WallpaperPresentation &presentation) const -> String;
    auto find(ref<str> key) const -> const PresentationTarget *;
    auto find_display(u64 id) const -> const TargetDisplay *;
    auto find_canvas(ref<str> id) const -> const TargetCanvas *;
    auto conflicts(ref<str> a, ref<str> b) const -> bool;
};

struct TargetSelection {
    bool all { true };
    Vec<String> keys;

    auto contains(ref<str> key) const -> bool;
    auto reconciled(const TargetSnapshot &snapshot) const -> TargetSelection;
    auto toggled(const TargetSnapshot &snapshot, ref<str> key) const -> TargetSelection;
    auto operator==(const TargetSelection &) const -> bool = default;
};

class PresentationStore {
    Vec<Arc<TargetDisplay>> displays_;
    Vec<Arc<TargetCanvas>> canvases_;
    Vec<WallpaperPresentation> presentations_;
    TargetSnapshot::Ptr published_ = TargetSnapshot::Ptr::make();
    Option<PresentationBackend> backend_;
    u64 canvas_revision_ {};
    bool displays_known_ {};
    bool canvases_known_ {};
    bool dirty_ {};

    void consume(const pb::M_Event &event);
    void upsert_display(const pb::M_DisplayInfo &entry);

  public:
    void reset();
    void consume(const Vec<pb::M_Event> &events);
    auto drain() -> Option<TargetSnapshot::Ptr>;
};

auto display_key(u64 id) -> String;
auto canvas_key(ref<str> id) -> String;
auto make_apply_request(ref<str> wallpaper_id, const TargetSnapshot &snapshot, bool all,
                        const Vec<String> &selected_keys, ref<str> renderer_name = {}) -> Result<pb::M_Request, String>;
} // namespace waywallen::vui_ui
