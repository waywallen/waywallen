export module waywallen.vui_ui:presentation.targets;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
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

    bool operator==(const DisplayLink &other) const;
};

struct DisplayCondition {
    i32 kind;
    i32 origin;
    String reason;
    String renderer_id;
    u64 display_id;

    bool operator==(const DisplayCondition &other) const;
};

struct PresentationBackend {
    String name;
    String state;
    String desktop;
    String binary;
    String reason;
    String flatpak_id;

    bool operator==(const PresentationBackend &other) const;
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
    Option<TargetRect> canvas_rect;
    LayoutOverride layout_override;
    Option<LayoutPreferences> display_layout;
    Option<LayoutPreferences> effective_layout;
    LayoutSource effective_layout_source;
    Vec<DisplayLink> links;
    Vec<DisplayCondition> conditions;

    auto display_label() const -> String;
    bool operator==(const TargetDisplay &other) const;
};

struct TargetCanvasMember {
    String settings_key;
    Vec<u64> display_ids;
    Option<TargetRect> rect;
    Option<TargetRect> effective_rect;
    Option<TargetSize> minimum_scale_to;
    bool aspect_locked;

    bool operator==(const TargetCanvasMember &other) const;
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
    bool operator==(const TargetCanvas &other) const;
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

    bool operator==(const WallpaperPresentation &other) const;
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
    auto operator==(const TargetSelection &other) const -> bool;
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

namespace waywallen::vui_ui {
auto display_key(u64 id) -> String { return rstd::format("display:{}", id); }
auto canvas_key(ref<str> id) -> String { return rstd::format("canvas:{}", id); }

auto TargetSelection::contains(ref<str> key) const -> bool {
    for (const auto &current : keys)
        if (current.as_str() == key)
            return true;
    return false;
}

auto TargetSelection::reconciled(const TargetSnapshot &snapshot) const -> TargetSelection {
    if (all)
        return {};
    if (!snapshot.displays_known || !snapshot.canvases_known)
        return { false, keys.clone() };
    TargetSelection next { .all = false };
    for (const auto &key : keys)
        if (snapshot.find(key.as_str()) && !next.contains(key.as_str()))
            next.keys.push(key.clone());
    if (next.keys.is_empty() && !snapshot.targets.is_empty())
        next.keys.push(snapshot.targets.first().unwrap()->key.clone());
    return next;
}

auto TargetSelection::toggled(const TargetSnapshot &snapshot, ref<str> key) const -> TargetSelection {
    if (!snapshot.find(key))
        return { all, keys.clone() };
    if (all) {
        TargetSelection next { .all = false };
        next.keys.push(String::make(key));
        return next;
    }
    const bool removing = contains(key);
    TargetSelection next { .all = false };
    for (const auto &current : keys) {
        const auto value = current.as_str();
        if (value == key || !snapshot.find(value) || next.contains(value))
            continue;
        if (!removing && (snapshot.targets.len() == usize(2) || snapshot.conflicts(value, key)))
            continue;
        next.keys.push(current.clone());
    }
    if (!removing)
        next.keys.push(String::make(key));
    if (next.keys.is_empty())
        return {};
    return next;
}

auto TargetSelection::operator==(const TargetSelection &other) const -> bool {
    if (all != other.all || keys.len() != other.keys.len())
        return false;
    for (usize i; i < keys.len(); ++i)
        if (keys[i] != other.keys[i])
            return false;
    return true;
}

namespace {
template <class T, class Equal>
bool same_rows(const Vec<T> &lhs, const Vec<T> &rhs, Equal equal) {
    if (lhs.len() != rhs.len())
        return false;
    for (usize i; i < lhs.len(); ++i) {
        if (!equal(lhs[i], rhs[i]))
            return false;
    }
    return true;
}

template <class T>
bool same_rows(const Vec<T> &lhs, const Vec<T> &rhs) {
    return same_rows(lhs, rhs, [](const T &a, const T &b) {
        return a == b;
    });
}

template <class T>
bool same_optional(const Option<T> &lhs, const Option<T> &rhs) {
    return lhs ? rhs && *lhs == *rhs : rhs.is_none();
}

template <class T>
bool contains(const Vec<T> &values, const T &value) {
    for (const auto &candidate : values) {
        if (candidate == value)
            return true;
    }
    return false;
}

auto display_name(ref<str> value) -> ref<str> {
    if (auto suffix = value.strip_prefix("waywallen-"_str)) {
        const auto lowercase = [](ref<str> word) {
            if (word.is_empty())
                return false;
            for (auto byte : word.as_bytes()) {
                if (byte < u8('a') || byte > u8('z'))
                    return false;
            }
            return true;
        };
        auto first = suffix->split_once("-"_str);
        if (first && lowercase(first->template get<0>())) {
            auto second = first->template get<1>().split_once("-"_str);
            if (second && lowercase(second->template get<0>()))
                return second->template get<1>();
        }
    }
    return value;
}

auto display_role(i32 value) -> DisplayRole {
    switch (static_cast<pb::E_DisplayRole>(value.to_primitive())) {
    case pb::E_DisplayRole::v_DISPLAY_ROLE_DESKTOP:
        return DisplayRole::Desktop;
    case pb::E_DisplayRole::v_DISPLAY_ROLE_LOCK_SCREEN:
        return DisplayRole::LockScreen;
    }
    return DisplayRole::Unknown;
}

auto presentation_state(i32 value) -> PresentationState {
    switch (static_cast<pb::E_WallpaperPresentationState>(value.to_primitive())) {
    case pb::E_WallpaperPresentationState::v_WALLPAPER_PRESENTATION_STATE_STARTING:
        return PresentationState::Starting;
    case pb::E_WallpaperPresentationState::v_WALLPAPER_PRESENTATION_STATE_PLAYING:
        return PresentationState::Playing;
    case pb::E_WallpaperPresentationState::v_WALLPAPER_PRESENTATION_STATE_PAUSED:
        return PresentationState::Paused;
    case pb::E_WallpaperPresentationState::v_WALLPAPER_PRESENTATION_STATE_STOPPED:
        return PresentationState::Stopped;
    default:
        return PresentationState::Unknown;
    }
}

auto project_rect(const Option<Box<pb::M_CanvasRect>> &rect) -> Option<TargetRect> {
    if (!rect)
        return None();
    const auto &value = **rect;
    return Some(TargetRect { value.f_x, value.f_y, value.f_width, value.f_height });
}

auto project_size(const Option<Box<pb::M_CanvasSize>> &size) -> Option<TargetSize> {
    if (!size)
        return None();
    return Some(TargetSize { (*size)->f_width, (*size)->f_height });
}

auto project_fill_mode(i32 value) -> FillMode {
    using Wire = pb::E_FillMode;
    switch (static_cast<Wire>(value.to_primitive())) {
    case Wire::v_FILL_MODE_STRETCHED:
        return FillMode::Stretch;
    case Wire::v_FILL_MODE_PRESERVE_ASPECT_FIT:
        return FillMode::Fit;
    case Wire::v_FILL_MODE_PRESERVE_ASPECT_CROP:
        return FillMode::Crop;
    case Wire::v_FILL_MODE_CENTERED:
        return FillMode::Center;
    default:
        return FillMode::Unknown;
    }
}

auto project_rotation(i32 value) -> Rotation {
    using Wire = pb::E_Rotation;
    switch (static_cast<Wire>(value.to_primitive())) {
    case Wire::v_ROTATION_NORMAL:
        return Rotation::Normal;
    case Wire::v_ROTATION_CW_90:
        return Rotation::Clockwise90;
    case Wire::v_ROTATION_CW_180:
        return Rotation::Clockwise180;
    case Wire::v_ROTATION_CW_270:
        return Rotation::Clockwise270;
    default:
        return Rotation::Unknown;
    }
}

auto project_flip(i32 value) -> Flip {
    using Wire = pb::E_Flip;
    switch (static_cast<Wire>(value.to_primitive())) {
    case Wire::v_FLIP_NONE:
        return Flip::None;
    case Wire::v_FLIP_HORIZONTAL:
        return Flip::Horizontal;
    case Wire::v_FLIP_VERTICAL:
        return Flip::Vertical;
    case Wire::v_FLIP_BOTH:
        return Flip::Both;
    default:
        return Flip::Unknown;
    }
}

auto project_layout_source(i32 value) -> LayoutSource {
    using Wire = pb::E_LayoutSource;
    switch (static_cast<Wire>(value.to_primitive())) {
    case Wire::v_LAYOUT_SOURCE_GLOBAL:
        return LayoutSource::Global;
    case Wire::v_LAYOUT_SOURCE_DISPLAY:
        return LayoutSource::Display;
    case Wire::v_LAYOUT_SOURCE_WALLPAPER:
        return LayoutSource::Wallpaper;
    case Wire::v_LAYOUT_SOURCE_CANVAS:
        return LayoutSource::Canvas;
    default:
        return LayoutSource::Unknown;
    }
}

auto project_override(const Option<Box<pb::M_LayoutOverride>> &value) -> LayoutOverride {
    if (!value)
        return {};
    const auto &fields = **value;
    return { .fill_mode = fields.f_fillmode_set ? Some(project_fill_mode(fields.f_fillmode)) : None<FillMode>(),
             .rotation = fields.f_rotation_set ? Some(project_rotation(fields.f_rotation)) : None<Rotation>(),
             .flip = fields.f_flip_set ? Some(project_flip(fields.f_flip)) : None<Flip>(),
             .location = fields.f_location_set ? Some(LayoutLocation { fields.f_location_x, fields.f_location_y })
                                               : None<LayoutLocation>(),
             .legacy_alignment = fields.f_align_set };
}

auto project_backend(const pb::M_StatusSync &status) -> Option<PresentationBackend> {
    if (!status.f_display_backend)
        return None();
    const auto &entry = **status.f_display_backend;
    return Some(PresentationBackend {
        .name = entry.f_name.clone(),
        .state = entry.f_state.clone(),
        .desktop = entry.f_desktop.clone(),
        .binary = entry.f_binary.clone(),
        .reason = entry.f_reason.clone(),
        .flatpak_id = entry.f_flatpak_id.clone(),
    });
}

auto clone_backend(const Option<PresentationBackend> &backend) -> Option<PresentationBackend> {
    if (!backend)
        return None();
    return Some(PresentationBackend {
        .name = backend->name.clone(),
        .state = backend->state.clone(),
        .desktop = backend->desktop.clone(),
        .binary = backend->binary.clone(),
        .reason = backend->reason.clone(),
        .flatpak_id = backend->flatpak_id.clone(),
    });
}

auto project_display(const pb::M_DisplayInfo &entry) -> TargetDisplay {
    const auto base =
        entry.f_alias.is_empty() ? display_name(entry.f_name.as_str()) : entry.f_alias.as_str();
    TargetDisplay row {
        .id = entry.f_display_id,
        .label = base.is_empty() ? rstd::format("Display #{}", entry.f_display_id)
                                 : rstd::format("{} (#{})", base, entry.f_display_id),
        .name = entry.f_name.clone(),
        .alias = entry.f_alias.clone(),
        .settings_key = entry.f_settings_key.clone(),
        .canvas_id = entry.f_canvas_id.clone(),
        .width = entry.f_width,
        .height = entry.f_height,
        .refresh_mhz = entry.f_refresh_mhz,
        .role = display_role(entry.f_role),
        .selectable = entry.f_selectable_target,
        .paused = entry.f_effective_paused,
        .manual_paused = entry.f_manual_paused,
        .unsupported_window_exclusions = entry.f_unsupported_window_exclusions,
        .canvas_rect = project_rect(entry.f_canvas_rect),
        .layout_override = project_override(entry.f_layout_override),
        .display_layout = project_layout_preferences(entry.f_display_layout),
        .effective_layout = project_layout_preferences(entry.f_effective_layout),
        .effective_layout_source = project_layout_source(entry.f_effective_layout_source),
    };
    for (const auto &link : entry.f_links) {
        row.links.push({ .renderer_id = link->f_renderer_id.clone(),
                         .z_order = link->f_z_order,
                         .active = link->f_active });
    }
    for (const auto &condition : entry.f_conditions) {
        row.conditions.push({ .kind = condition->f_kind,
                              .origin = condition->f_origin,
                              .reason = condition->f_reason.clone(),
                              .renderer_id = condition->f_related_renderer_id.clone(),
                              .display_id = condition->f_related_display_id });
    }
    return row;
}

auto project_canvas(const pb::M_CanvasInfo &entry) -> TargetCanvas {
    TargetCanvas row {
        .id = entry.f_canvas_id.clone(),
        .name = entry.f_name.clone(),
        .wallpaper_id = entry.f_wallpaper_id.clone(),
        .revision = entry.f_revision,
        .extent = project_rect(entry.f_extent),
        .layout_override = project_override(entry.f_layout_override),
        .effective_layout = project_layout_preferences(entry.f_effective_layout),
    };
    for (const auto &member : entry.f_members) {
        row.members.push({ .settings_key = member->f_settings_key.clone(),
                           .display_ids = member->f_display_ids.clone(),
                           .rect = project_rect(member->f_rect),
                           .effective_rect = project_rect(member->f_effective_rect),
                           .minimum_scale_to = project_size(member->f_minimum_scale_to),
                           .aspect_locked = member->f_aspect_locked });
    }
    return row;
}

auto project_presentation(const pb::M_WallpaperPresentationInfo &entry) -> WallpaperPresentation {
    WallpaperPresentation row { .wallpaper_id = entry.f_wallpaper_id.clone(),
                                .state = presentation_state(entry.f_state) };
    for (const auto &target : entry.f_targets) {
        if (!target->o_target)
            continue;
        const auto &value = *target->o_target;
        if (value.is_display_id())
            row.targets.push({ .display_id = value.as_display_id() });
        else if (!value.as_canvas_id().is_empty())
            row.targets.push({ .canvas_id = value.as_canvas_id().clone() });
    }
    return row;
}

auto live_target_rows(const Vec<Arc<TargetDisplay>> &displays,
                      const Vec<Arc<TargetCanvas>> &canvases) -> Vec<PresentationTarget> {
    Vec<PresentationTarget> rows;
    Vec<u64> assigned;
    for (const auto &canvas : canvases) {
        Vec<u64> live;
        for (const auto &member : canvas->members) {
            for (auto id : member.display_ids) {
                for (const auto &display : displays) {
                    if (display->id != id)
                        continue;
                    if ((display->canvas_id.is_empty() ||
                         display->canvas_id.as_str() == canvas->id.as_str()) &&
                        !contains(live, id))
                        live.push(u64(id));
                    break;
                }
            }
        }
        if (live.is_empty())
            continue;
        for (auto id : live)
            assigned.push(u64(id));
        rows.push({ .key = canvas_key(canvas->id.as_str()),
                    .label = canvas->name.is_empty() ? "Unnamed canvas"_Str : canvas->name.clone(),
                    .kind = TargetKind::Canvas,
                    .display_ids = rstd::move(live),
                    .canvas_id = canvas->id.clone() });
    }
    for (const auto &display : displays) {
        if (!display->selectable || !display->canvas_id.is_empty() ||
            contains(assigned, display->id))
            continue;
        PresentationTarget row { .key = display_key(display->id),
                                 .label = display->label.clone(),
                                 .kind = TargetKind::Display };
        row.display_ids.push(u64(display->id));
        rows.push(rstd::move(row));
    }
    return rows;
}
} // namespace

auto encode_fill_mode(FillMode value) -> i32 {
    using Wire = pb::E_FillMode;
    const auto wire = [&] {
        switch (value) {
        case FillMode::Stretch:
            return Wire::v_FILL_MODE_STRETCHED;
        case FillMode::Fit:
            return Wire::v_FILL_MODE_PRESERVE_ASPECT_FIT;
        case FillMode::Crop:
            return Wire::v_FILL_MODE_PRESERVE_ASPECT_CROP;
        case FillMode::Center:
            return Wire::v_FILL_MODE_CENTERED;
        default:
            return Wire::v_FILL_MODE_UNSPECIFIED;
        }
    }();
    return i32(static_cast<int>(wire));
}

auto encode_rotation(Rotation value) -> i32 {
    using Wire = pb::E_Rotation;
    const auto wire = [&] {
        switch (value) {
        case Rotation::Normal:
            return Wire::v_ROTATION_NORMAL;
        case Rotation::Clockwise90:
            return Wire::v_ROTATION_CW_90;
        case Rotation::Clockwise180:
            return Wire::v_ROTATION_CW_180;
        case Rotation::Clockwise270:
            return Wire::v_ROTATION_CW_270;
        default:
            return Wire::v_ROTATION_UNSPECIFIED;
        }
    }();
    return i32(static_cast<int>(wire));
}

auto encode_flip(Flip value) -> i32 {
    using Wire = pb::E_Flip;
    const auto wire = [&] {
        switch (value) {
        case Flip::None:
            return Wire::v_FLIP_NONE;
        case Flip::Horizontal:
            return Wire::v_FLIP_HORIZONTAL;
        case Flip::Vertical:
            return Wire::v_FLIP_VERTICAL;
        case Flip::Both:
            return Wire::v_FLIP_BOTH;
        default:
            return Wire::v_FLIP_UNSPECIFIED;
        }
    }();
    return i32(static_cast<int>(wire));
}

auto project_layout_preferences(const Option<Box<pb::M_LayoutPrefs>> &value) -> Option<LayoutPreferences> {
    if (!value)
        return None();
    const auto &fields = **value;
    return Some(LayoutPreferences { project_fill_mode(fields.f_fillmode), project_rotation(fields.f_rotation), project_flip(fields.f_flip), { fields.f_location_x, fields.f_location_y }, fields.f_location_set });
}

bool DisplayLink::operator==(const DisplayLink &other) const {
    return renderer_id.as_str() == other.renderer_id.as_str() && z_order == other.z_order &&
           active == other.active;
}

bool DisplayCondition::operator==(const DisplayCondition &other) const {
    return kind == other.kind && origin == other.origin &&
           reason.as_str() == other.reason.as_str() &&
           renderer_id.as_str() == other.renderer_id.as_str() && display_id == other.display_id;
}

bool PresentationBackend::operator==(const PresentationBackend &other) const {
    return name.as_str() == other.name.as_str() && state.as_str() == other.state.as_str() &&
           desktop.as_str() == other.desktop.as_str() && binary.as_str() == other.binary.as_str() &&
           reason.as_str() == other.reason.as_str() &&
           flatpak_id.as_str() == other.flatpak_id.as_str();
}

auto TargetDisplay::display_label() const -> String {
    const auto base = alias.is_empty() ? name.as_str() : alias.as_str();
    return base->is_empty() ? rstd::format("Display #{}", id) : rstd::format("{} (#{})", base, id);
}

bool TargetDisplay::operator==(const TargetDisplay &other) const {
    return id == other.id && label.as_str() == other.label.as_str() &&
           name.as_str() == other.name.as_str() && alias.as_str() == other.alias.as_str() &&
           settings_key.as_str() == other.settings_key.as_str() &&
           canvas_id.as_str() == other.canvas_id.as_str() && width == other.width &&
           height == other.height && refresh_mhz == other.refresh_mhz && role == other.role &&
           selectable == other.selectable && paused == other.paused &&
           manual_paused == other.manual_paused &&
           unsupported_window_exclusions == other.unsupported_window_exclusions &&
           same_optional(canvas_rect, other.canvas_rect) &&
           layout_override == other.layout_override && display_layout == other.display_layout &&
           effective_layout == other.effective_layout && effective_layout_source == other.effective_layout_source &&
           same_rows(links, other.links) && same_rows(conditions, other.conditions);
}

bool TargetCanvasMember::operator==(const TargetCanvasMember &other) const {
    return settings_key.as_str() == other.settings_key.as_str() &&
           same_rows(display_ids, other.display_ids) && same_optional(rect, other.rect) &&
           same_optional(effective_rect, other.effective_rect) && minimum_scale_to == other.minimum_scale_to &&
           aspect_locked == other.aspect_locked;
}

bool TargetCanvas::operator==(const TargetCanvas &other) const {
    return id.as_str() == other.id.as_str() && name.as_str() == other.name.as_str() &&
           wallpaper_id.as_str() == other.wallpaper_id.as_str() && revision == other.revision &&
           layout_override == other.layout_override &&
           effective_layout == other.effective_layout &&
           same_optional(extent, other.extent) && same_rows(members, other.members);
}

auto WallpaperPresentation::Target::key() const -> String {
    return canvas_id.is_empty() ? display_key(display_id) : canvas_key(canvas_id.as_str());
}

bool WallpaperPresentation::operator==(const WallpaperPresentation &other) const {
    return wallpaper_id.as_str() == other.wallpaper_id.as_str() && state == other.state &&
           same_rows(targets, other.targets);
}

auto TargetSnapshot::target_summary(const WallpaperPresentation &presentation) const -> String {
    String summary;
    Vec<String> labels;
    for (const auto &target : presentation.targets) {
        String label;
        if (target.canvas_id.is_empty()) {
            const auto *display = find_display(target.display_id);
            label = display ? display->display_label() : rstd::format("Display #{}", target.display_id);
        } else {
            const auto *canvas = find_canvas(target.canvas_id.as_str());
            label = canvas && !canvas->name.is_empty() ? canvas->name.clone()
                                                       : rstd::format("Canvas {}", target.canvas_id);
        }
        if (contains(labels, label))
            continue;
        if (!summary.is_empty())
            summary.push_str(" · "_str);
        summary.push_str(label.as_str());
        labels.push(rstd::move(label));
    }
    return summary;
}

auto TargetSnapshot::find(ref<str> key) const -> const PresentationTarget * {
    for (const auto &target : targets)
        if (target.key.as_str() == key)
            return rstd::addressof(target);
    return nullptr;
}

auto TargetSnapshot::find_display(u64 id) const -> const TargetDisplay * {
    for (const auto &display : displays)
        if (display->id == id)
            return rstd::addressof(*display);
    return nullptr;
}

auto TargetSnapshot::find_canvas(ref<str> id) const -> const TargetCanvas * {
    for (const auto &canvas : canvases)
        if (canvas->id.as_str() == id)
            return rstd::addressof(*canvas);
    return nullptr;
}

auto TargetSnapshot::conflicts(ref<str> a, ref<str> b) const -> bool {
    const auto *first = find(a);
    const auto *second = find(b);
    if (!first || !second || first == second)
        return false;
    for (const auto &id : first->display_ids)
        if (contains(second->display_ids, id))
            return true;
    return false;
}

auto TargetSnapshot::presentation_state(ref<str> wallpaper_id, ref<str> target_key) const
    -> PresentationState {
    auto result = PresentationState::Unknown;
    for (const auto &row : presentations) {
        if (row.wallpaper_id.as_str() != wallpaper_id || row.state <= result)
            continue;
        for (const auto &target : row.targets) {
            if (target_key.is_empty() || target.key().as_str() == target_key) {
                result = row.state;
                break;
            }
        }
    }
    return result;
}

void PresentationStore::reset() {
    displays_.clear();
    canvases_.clear();
    presentations_.clear();
    backend_ = None();
    canvas_revision_ = {};
    displays_known_ = false;
    canvases_known_ = false;
    dirty_ = true;
}

void PresentationStore::upsert_display(const pb::M_DisplayInfo &entry) {
    auto row = project_display(entry);
    for (auto &current : displays_) {
        if (current->id != row.id)
            continue;
        if (*current != row)
            current = Arc<TargetDisplay>::make(rstd::move(row));
        return;
    }
    displays_.push(Arc<TargetDisplay>::make(rstd::move(row)));
}

void PresentationStore::consume(const pb::M_Event &event) {
    if (!event.o_payload)
        return;
    const auto &payload = *event.o_payload;
    if (payload.is_display_snapshot()) {
        displays_.clear();
        for (const auto &entry : payload.as_display_snapshot()->f_displays)
            upsert_display(*entry);
        displays_known_ = true;
    } else if (payload.is_display_changed()) {
        const auto &display = payload.as_display_changed()->f_display;
        if (!display)
            return;
        upsert_display(**display);
    } else if (payload.is_display_removed()) {
        const auto id = payload.as_display_removed()->f_display_id;
        for (usize i; i < displays_.len(); ++i) {
            if (displays_[i]->id != id)
                continue;
            (void)displays_.remove(i);
            break;
        }
    } else if (payload.is_canvas_snapshot()) {
        const auto &snapshot = *payload.as_canvas_snapshot();
        // Live membership and effective geometry can change without a config revision.
        if (snapshot.f_revision < canvas_revision_)
            return;
        canvas_revision_ = snapshot.f_revision;
        canvases_known_ = true;
        Vec<Arc<TargetCanvas>> next;
        for (const auto &entry : snapshot.f_canvases) {
            if (entry->f_canvas_id.is_empty())
                continue;
            auto row = project_canvas(*entry);
            auto shared = None<Arc<TargetCanvas>>();
            for (const auto &current : canvases_) {
                if (current->id.as_str() != row.id.as_str())
                    continue;
                if (*current == row)
                    shared = Some(current.clone());
                break;
            }
            next.push(shared ? rstd::move(shared).unwrap() : Arc<TargetCanvas>::make(rstd::move(row)));
        }
        canvases_ = rstd::move(next);
    } else if (payload.is_status_sync()) {
        backend_ = project_backend(*payload.as_status_sync());
    } else if (payload.is_wallpaper_presentation_snapshot()) {
        presentations_.clear();
        for (const auto &entry : payload.as_wallpaper_presentation_snapshot()->f_presentations) {
            if (!entry->f_wallpaper_id.is_empty())
                presentations_.push(project_presentation(*entry));
        }
    } else {
        return;
    }
    dirty_ = true;
}

void PresentationStore::consume(const Vec<pb::M_Event> &events) {
    for (const auto &event : events)
        consume(event);
}

auto PresentationStore::drain() -> Option<TargetSnapshot::Ptr> {
    if (!rstd::exchange(dirty_, false))
        return None();
    rstd::slice_::sort_unstable_by(displays_.deref_mut(), [](const auto &a, const auto &b) {
        return a->id < b->id;
    });
    rstd::slice_::sort_unstable_by(canvases_.deref_mut(), [](const auto &a, const auto &b) {
        return a->name.as_str() == b->name.as_str() ? a->id < b->id : a->name < b->name;
    });
    const auto by_value = [](const auto &a, const auto &b) {
        return *a == *b;
    };
    if (displays_known_ == published_->displays_known &&
        canvases_known_ == published_->canvases_known &&
        canvas_revision_ == published_->canvas_revision &&
        same_optional(backend_, published_->backend) &&
        same_rows(displays_, published_->displays, by_value) &&
        same_rows(canvases_, published_->canvases, by_value) &&
        same_rows(presentations_, published_->presentations))
        return None();

    auto next = TargetSnapshot::Ptr::make(TargetSnapshot {
        .displays = displays_.clone(),
        .canvases = canvases_.clone(),
        .targets = live_target_rows(displays_, canvases_),
        .displays_known = displays_known_,
        .canvas_revision = canvas_revision_,
        .canvases_known = canvases_known_,
        .backend = clone_backend(backend_),
    });
    auto build = next.get_mut().unwrap();
    for (const auto &row : presentations_) {
        WallpaperPresentation entry { .wallpaper_id = row.wallpaper_id.clone(), .state = row.state };
        for (const auto &target : row.targets)
            entry.targets.push({ target.display_id, target.canvas_id.clone() });
        build->presentations.push(rstd::move(entry));
    }
    published_ = next.clone();
    return Some(rstd::move(next));
}

auto make_apply_request(ref<str> wallpaper_id, const TargetSnapshot &snapshot, bool all,
                        const Vec<String> &selected_keys, ref<str> renderer_name) -> Result<pb::M_Request, String> {
    if (wallpaper_id.is_empty())
        return Err("No wallpaper selected"_Str);
    if (snapshot.targets.is_empty())
        return Err("No display targets are connected"_Str);
    if (!all && selected_keys.is_empty())
        return Err("Select a display target"_Str);

    auto apply = Box<pb::M_WallpaperApplyRequest>::make();
    apply->o_wallpaper = Some(
        pb::M_WallpaperApplyRequest::C_o_wallpaper::make_wallpaper_id(String::make(wallpaper_id)));
    if (!renderer_name.is_empty())
        apply->f_renderer_name = String::make(renderer_name);
    if (!all) {
        Vec<const PresentationTarget *> seen;
        for (const auto &key : selected_keys) {
            const auto *row = snapshot.find(key.as_str());
            if (!row || row->display_ids.is_empty())
                return Err("A selected display target is no longer available"_Str);
            if (contains(seen, row))
                continue;
            for (const auto *previous : seen)
                if (snapshot.conflicts(previous->key.as_str(), key.as_str()))
                    return Err("Selected targets share a display"_Str);
            seen.push(static_cast<const PresentationTarget *>(row));
        }
        for (const auto &row : snapshot.targets) {
            if (!contains(seen, &row))
                continue;
            using Target = pb::M_PresentationTarget::C_o_target;
            auto target = Box<pb::M_PresentationTarget>::make();
            target->o_target =
                Some(row.kind == TargetKind::Canvas
                         ? Target::make_canvas_id(row.canvas_id.clone())
                         : Target::make_display_id(*row.display_ids.first().unwrap()));
            apply->f_targets.push(rstd::move(target));
        }
    }
    pb::M_Request request {};
    request.o_payload = Some(pb::M_Request::C_o_payload::make_wallpaper_apply(rstd::move(apply)));
    return Ok(rstd::move(request));
}
} // namespace waywallen::vui_ui
