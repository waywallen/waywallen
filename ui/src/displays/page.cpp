module waywallen.vui_ui;
import :displays.page;
import :displays.canvas_commands;
import :displays.canvas_dialog;
import :displays.canvas_drag;
import :displays.canvas_draft;
import :displays.topology;
import :icons.slots;
import :l10n.displays;
import :presentation.display_commands;
import :presentation.layout_fields;
import :presentation.target_layout;
import :presentation.targets;
import rstd;
import vui;
import vui.controls;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using rstd::rc::Rc;
using rstd::rc::make_rc;
using rstd::sync::Arc;
using vui::Alignment;
using vui::Color;
using vui::Rect;
using vui::Scalar;
using vui::Size;
using vui::TextAlignment;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace words = l10n::displays;
using Role = mat::TypographyRole;
using Selection = cx::State<String>;
using CanvasDraft = displays::CanvasDraft;
using displays::CanvasDragLayout;
using displays::CanvasDragPreview;
using displays::CanvasDrop;
using displays::CanvasDropKind;
struct CanvasDraftValue {
    CanvasDraft::Ptr draft;
    bool operator==(const CanvasDraftValue &other) const {
        return CanvasDraft::Ptr::ptr_eq(draft, other.draft);
    }
};
using CanvasDraftState = cx::State<CanvasDraftValue>;
enum class CanvasDialog { None,
                          Rename,
                          Delete };

struct CanvasEditor {
    CanvasDraftState draft;
    cx::State<u64> ticket;
    cx::State<CanvasDialog> dialog;
    CanvasDraft::Ptr active;
    bool connected {}, pending {};

    auto dirty() const -> bool { return active && active->is_dirty(); }
    auto busy() const -> bool { return pending; }
    auto can_mutate() const -> bool { return connected && !pending; }
};

template <class Changed>
void change_canvas(CanvasDraftState state, Changed changed) {
    const auto previous = vui::state::read(state.value());
    if (!previous || !previous->value().draft)
        return;
    auto next = make_rc<CanvasDraft>(previous->value().draft->clone());
    if (changed(*next.get()))
        (void)state.set({ rstd::move(next).to_const() });
}

void send_canvas(const DisplaysPageInputs &inputs, CanvasEditor editor, CanvasIntent intent) {
    if (!editor.can_mutate())
        return;
    const auto ticket = inputs.canvas_submit(rstd::move(intent));
    if (ticket != u64 {})
        (void)editor.ticket.set(ticket);
}

void edit_canvas_at_drop(const CanvasDrop &drop, const TargetSnapshot &snapshot, Selection selection, CanvasEditor editor) {
    if (!editor.can_mutate())
        return;
    const auto current = vui::state::read(editor.draft.value());
    const auto active = current ? current->value().draft : CanvasDraft::Ptr {};
    const auto target_matches = active && active->source->id.as_str() == drop.canvas->as_str();
    if (active && active->is_dirty() && !target_matches)
        return;
    for (const auto &canvas : snapshot.canvases) {
        if (canvas->id.as_str() != drop.canvas->as_str())
            continue;
        auto next = make_rc<CanvasDraft>(target_matches ? active->clone() : CanvasDraft::begin(canvas.clone())->clone());
        bool changed {};
        switch (drop.kind) {
        case CanvasDropKind::Attach:
            if (const auto *display = snapshot.find_display(drop.display))
                changed = next.get()->add_display_at_edge(*display, drop.x);
            break;
        case CanvasDropKind::Move:
            changed = next.get()->move_member_by(drop.member->as_str(), drop.x, drop.y, drop.snap);
            break;
        case CanvasDropKind::Detach:
            changed = next.get()->remove_member(drop.member->as_str());
            break;
        }
        if (changed) {
            (void)editor.draft.set({ rstd::move(next).to_const() });
            (void)selection.set(canvas_key(canvas->id.as_str()));
        }
        return;
    }
}
constexpr Scalar page_inset = 12;
constexpr Scalar expanded_width = 840;
constexpr auto display_project_url = "https://github.com/waywallen/waywallen-display"_str;
constexpr auto kde_store_url = "https://store.kde.org/p/2356221"_str;

auto label(String text, Role role, Color color, TextAlignment alignment = TextAlignment::Start,
           vui::Index max_lines = {}, cx::Modifier modifier = {}) -> cx::Element {
    mat::TextArgs args {
        .value = rstd::move(text),
        .role = role,
        .color = Some(Color(color)),
        .modifier = rstd::move(modifier),
        .alignment = Some(TextAlignment(alignment)),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    };
    if (max_lines > 0) {
        args.max_lines = Some(vui::Index(max_lines));
        args.overflow = Some(vui::TextOverflow::Ellipsis);
    }
    return mat::text(rstd::move(args));
}

auto surface(Color color) -> cx::Element {
    return cx::native(vui::LayoutKind::Leaf,
                      { .style = { .layout = { .horizontal = Alignment::Stretch, .vertical = Alignment::Stretch },
                                   .background = color,
                                   .hit_test_visible = false } },
                      {});
}

auto position(cx::Element child, Rect rect, vui::Transform transform = {}) -> cx::Element {
    transform.tx += rect.x;
    transform.ty += rect.y;
    return cx::native(vui::LayoutKind::Stack,
                      { .style = { .layout = { .width = Some(Scalar(rect.width)), .height = Some(Scalar(rect.height)) },
                                   .transform = transform,
                                   .hit_self = false } },
                      cx::elements({ rstd::move(child) }));
}

auto outline(cx::Element child, Color border, Color fill, Scalar radius, Scalar thickness) -> cx::Element {
    return cx::stack({ .modifier = cx::Modifier {}.background(border, radius), .hit_self = false }, [&](cx::StackScope &frame) {
               frame.add(cx::native(vui::LayoutKind::Leaf,
                                    { .style = { .hit_test_visible = false },
                                      .modifier = frame.align(Alignment::Stretch, Alignment::Stretch)
                                                      .padding(thickness)
                                                      .background(fill, max(Scalar {}, radius - thickness)) },
                                    {}));
               frame.add(rstd::move(child));
           })
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

auto dimension(u32 width, u32 height) -> String { return rstd::format("{} × {}", width, height); }
auto display_label(const words::Messages &messages, const TargetDisplay &display) -> String {
    auto name = display.display_label();
    return name.is_empty() ? messages.display_number(rstd::format("{}", display.id).as_str())
                           : rstd::move(name);
}
auto canvas_label(const words::Messages &messages, const TargetCanvas &canvas) -> String {
    return canvas.name.is_empty() ? messages.unnamed_canvas() : canvas.name.clone();
}

auto tag(ref<str> text, Color color, Color fill) -> cx::Element {
    return label(String::make(text), Role::LabelSmall, color, TextAlignment::Natural, 0, cx::Modifier {}.background(fill, 16).padding(vui::Insets { 7, 3, 7, 3 }));
}
auto tag(ref<str> text, const mat::Theme &theme) -> cx::Element {
    return tag(text, theme.colors.on_surface_variant, theme.colors.surface_container_highest);
}

auto condition_tag(const words::Messages &messages, const DisplayCondition &condition,
                   const mat::Theme &theme) -> cx::Element {
    const auto &c = theme.colors;
    if (condition.kind == i32(3))
        return tag(messages.condition_hang().as_str(), c.on_error_container, c.error_container);
    if (condition.kind == i32(2))
        return tag(messages.condition_waiting().as_str(), c.on_tertiary_container, c.tertiary_container);
    if (condition.kind == i32(1))
        return tag(messages.condition_loading().as_str(), c.on_secondary_container, c.secondary_container);
    return tag(messages.condition_issue().as_str(), c.on_secondary_container, c.secondary_container);
}

auto press_target(cx::Element content, String name, mat::ClickAction activate, bool selected,
                  bool draggable = false) -> cx::Element {
    auto button = cx::pressable(rstd::move(content), [activate] {
        activate();
    },
                                { .focus_on_press = false, .capture_on_press = !draggable });
    return cx::with_semantics(rstd::move(button).align_x(Alignment::Stretch).align_y(Alignment::Stretch),
                              { .role = vui::SemanticsRole::Button,
                                .label = rstd::move(name),
                                .actions = vui::semantics_action_mask(vui::SemanticsAction::Activate) | vui::semantics_action_mask(vui::SemanticsAction::Focus),
                                .selected = Some(selected) });
}

auto display_tile(const words::Messages &messages, const TargetDisplay &display, bool selected,
                  const mat::Theme &theme, mat::ClickAction activate, bool draggable)
    -> cx::Element {
    auto name = display_label(messages, display);
    const bool linked = !display.links.is_empty();
    const auto &c = theme.colors;
    const auto fg = linked ? c.on_primary_container : c.on_surface;
    const auto muted = linked ? c.on_primary_container : c.on_surface_variant;
    Vec<cx::Element> conditions;
    for (const auto &condition : display.conditions)
        conditions.push(condition_tag(messages, condition, theme));
    auto layers = cx::stack({ .hit_test_visible = false }, [&](cx::StackScope &tile) {
                      tile.add(cx::column({
                                              .modifier = tile.align(Alignment::Stretch, Alignment::Center).padding(6),
                                              .horizontal = Some(Alignment::Stretch),
                                              .hit_test_visible = false,
                                          },
                                          {
                                              label(name.clone(), Role::TitleSmall, fg, TextAlignment::Center, 2, cx::Modifier {}.then(cx::clear_and_set_semantics())),
                                              label(dimension(display.width, display.height), Role::LabelMedium, muted, TextAlignment::Center, 1),
                                          }));
                      tile.add(label(rstd::format("#{}", display.id), Role::LabelSmall, muted, TextAlignment::Start, 0, tile.align(Alignment::Start, Alignment::Start).padding(6)));
                      tile.add(cx::stack({
                                             .modifier = tile.align(Alignment::Stretch, Alignment::End).padding(6),
                                             .hit_test_visible = false,
                                         },
                                         { cx::flow_row(rstd::move(conditions), { .column_spacing = 4, .row_spacing = 4 }) }));
                  }).align_x(Alignment::Stretch)
                      .align_y(Alignment::Stretch);
    auto content = outline(rstd::move(layers), selected ? c.primary : c.outline, linked ? c.primary_container : c.surface_container_highest, 10, selected ? 3 : 1.5f);
    return press_target(rstd::move(content), rstd::move(name), activate, selected, draggable);
}

auto member_tile(const words::Messages &messages, String name, usize online,
                 const mat::Theme &theme, mat::ClickAction activate, bool draggable, bool dragging)
    -> cx::Element {
    const auto &colors = theme.colors;
    auto content = cx::column({
                                  .modifier = cx::Modifier {}.padding(6),
                                  .horizontal = Some(Alignment::Stretch),
                                  .hit_test_visible = false,
                              },
                              {
                                  label(name.clone(), Role::LabelMedium, dragging ? colors.on_primary_container : colors.on_surface, TextAlignment::Center, 2, cx::Modifier {}.then(cx::clear_and_set_semantics())),
                              })
                       .align_x(Alignment::Stretch)
                       .align_y(Alignment::Center);
    if (online != usize(1)) {
        auto status = online > usize(1) ? messages.overlapping_displays(i64(online.to_primitive()))
                                        : messages.offline();
        content = cx::column({ .horizontal = Some(Alignment::Stretch), .hit_test_visible = false }, {
                                                                                                        rstd::move(content),
                                                                                                        label(rstd::move(status), Role::LabelSmall, dragging ? colors.on_primary_container : colors.on_surface_variant, TextAlignment::Center, 1),
                                                                                                    })
                      .align_x(Alignment::Stretch)
                      .align_y(Alignment::Center);
    }
    return press_target(outline(rstd::move(content), colors.outline_variant, dragging ? colors.primary_container : colors.surface_container_highest, 8, 1),
                        rstd::move(name),
                        activate,
                        dragging,
                        draggable);
}

auto live_display(const TargetSnapshot &snapshot, slice<u64> ids) -> const TargetDisplay * {
    for (auto id : ids)
        if (auto *display = snapshot.find_display(id))
            return display;
    return nullptr;
}

auto member_name(const words::Messages &messages, const TargetSnapshot &snapshot, ref<str> key,
                 slice<u64> ids) -> String {
    auto *display = live_display(snapshot, ids);
    return display ? display_label(messages, *display) : String::make(key);
}

auto canvas_tile(const words::Messages &messages, const displays::Tile &tile,
                 const TargetSnapshot &snapshot, Scalar scale, Rect frame, bool selected,
                 bool draggable, const mat::Theme &theme, const mat::ClickAction &activate,
                 const CanvasDragPreview &drag, CanvasDragLayout &gestures) -> cx::Element {
    const auto &canvas = *tile.canvas;
    const auto &c = theme.colors;
    const bool linked = !canvas.wallpaper_id.is_empty();
    auto name = tile.draft ? tile.draft->name.clone() : canvas_label(messages, canvas);
    const auto fg = linked ? c.on_secondary_container : c.on_surface;
    const auto sub = linked ? c.on_secondary_container : c.on_surface_variant;
    const bool vertical = tile.vertical_title();
    const auto width = frame.width, height = frame.height;
    const auto id = make_rc<String>(canvas.id.clone()).to_const();
    const auto header_x = vertical ? displays::canvas_header : Scalar {};
    const auto header_y = vertical ? Scalar {} : displays::canvas_header;
    const Rect body { frame.x + header_x, frame.y + header_y, width - header_x, height - header_y };
    gestures.destinations.push({ id, frame, body, tile.canvas_origin_x - displays::canvas_padding / scale, scale, draggable });
    const bool drop_here = draggable && drag.source && !drag.source->member && body.contains(drag.hotspot());
    const auto title_width = vertical ? height : width;
    constexpr Scalar inset = 10, icon_size = 18, gap = 6;
    const auto inner_width = max(Scalar {}, title_width - 2 * inset);
    const auto summary_limit = min(inner_width / 2, max(Scalar {}, inner_width - icon_size - 2 * gap));
    const auto member_count = tile.draft ? tile.draft->members.len() : canvas.members.len();
    auto caption = cx::row({
                               .modifier = cx::Modifier {}.width(title_width).clip(vui::Shape::rectangle({ 0, 0, title_width, displays::canvas_header })).padding(inset),
                               .gap = gap,
                               .vertical = Some(Alignment::Center),
                               .hit_test_visible = false,
                           },
                           [&](cx::RowScope &row) {
                               row.add(icons::render(icons::dashboard(), icon_size, fg));
                               row.add(label(name.clone(), Role::LabelMedium, fg, TextAlignment::Start, 1, row.weight(1).then(cx::clear_and_set_semantics())));
                               row.add(label(rstd::format("{} · {} × {}", member_count, unsigned(tile.logical.width), unsigned(tile.logical.height)),
                                             Role::LabelSmall,
                                             sub,
                                             TextAlignment::Natural,
                                             1)
                                           .max_width(summary_limit));
                           })
                       .align_x(Alignment::Stretch)
                       .align_y(Alignment::Center);
    auto title = position(rstd::move(caption), { 0, 0, title_width, displays::canvas_header }, vertical ? vui::Transform { 0, -1, 1, 0, 0, title_width } : vui::Transform {});
    Vec<cx::Element> contents;
    contents.push(press_target(outline({}, selected || drop_here ? c.primary : c.outline, linked ? c.secondary_container : c.surface_container_high, 12, selected || drop_here ? 3 : 1.5f),
                               rstd::move(name),
                               activate,
                               selected));
    contents.push(title.hit_test_visible(false));
    if (vertical) {
        contents.push(position(surface(c.outline_variant), { displays::canvas_header - 1, 8, 1, max(Scalar {}, height - 16) }));
    } else {
        contents.push(position(surface(c.outline_variant), { 8, displays::canvas_header - 1, max(Scalar {}, width - 16), 1 }));
    }
    Option<cx::Element> moving;
    const auto add_member = [&](ref<str> key, slice<u64> online, TargetRect rect) {
        const auto x = (Scalar(rect.x.to_primitive()) - tile.canvas_origin_x) * scale + tile.left_decoration();
        const auto y = (Scalar(rect.y.to_primitive()) - tile.canvas_origin_y) * scale + displays::canvas_padding + header_y;
        Rect area { x, y, Scalar(rect.width.to_primitive()) * scale, Scalar(rect.height.to_primitive()) * scale };
        if (draggable)
            gestures.sources.push({ {}, id, make_rc<String>(String::make(key)).to_const(), { frame.x + area.x, frame.y + area.y, area.width, area.height } });
        const bool lifted = draggable && drag.source && drag.source->same_member(id, key);
        if (lifted) {
            const auto x = double(rect.x.to_primitive()) + double(drag.delta.x) / scale;
            const auto y = double(rect.y.to_primitive()) + double(drag.delta.y) / scale;
            auto proposed = displays::CanvasMemberPosition { x, y };
            if (tile.draft) {
                proposed = tile.draft->snapped_position(key, x, y, double(displays::canvas_snap_distance) / scale);
            } else {
                // The unselected canvas has no draft until the gesture commits.
                for (const auto &entry : snapshot.canvases) {
                    if (entry->id.as_str() != id->as_str())
                        continue;
                    proposed = CanvasDraft::begin(entry.clone())->snapped_position(key, x, y, double(displays::canvas_snap_distance) / scale);
                    break;
                }
            }
            area.x += Scalar((proposed.x - rect.x.to_primitive()) * scale);
            area.y += Scalar((proposed.y - rect.y.to_primitive()) * scale);
        }
        auto element = position(member_tile(messages,
                                            member_name(messages, snapshot, key, online),
                                            online.len(),
                                            theme,
                                            activate,
                                            draggable,
                                            lifted),
                                area)
                           .key(cx::Key { key });
        if (lifted)
            moving = Some(rstd::move(element));
        else
            contents.push(rstd::move(element));
    };
    if (member_count == usize {}) {
        auto hint = label(messages.empty_canvas(), Role::BodyMedium, sub, TextAlignment::Center)
                        .align_x(Alignment::Center)
                        .align_y(Alignment::Center);
        contents.push(position(rstd::move(hint), { header_x, header_y, body.width, body.height }));
    } else if (tile.draft) {
        for (const auto &member : tile.draft->members)
            add_member(member.requested.settings_key.as_str(), member.display_ids.as_slice(), member.effective);
    } else {
        for (const auto &member : canvas.members)
            if (auto *rect = displays::canvas_member_rect(member))
                add_member(member.settings_key.as_str(), member.display_ids.as_slice(), *rect);
    }
    if (moving)
        contents.push(moving.unwrap());
    return cx::stack({ .hit_self = false }, rstd::move(contents))
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

[[vui::compose]]
auto action_icon(String caption, mat::VectorIcon glyph, mat::ClickAction action, bool enabled = true,
                 mat::ButtonSize size = mat::ButtonSize::Small, cx::Modifier modifier = {}) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(caption),
        .on_click = action,
        .enabled = enabled,
        .size = size,
        .modifier = rstd::move(modifier),
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(glyph),
    });
}

[[vui::compose]]
auto external_button(String label_text, ref<str> url, const DisplaysPageInputs &inputs) -> cx::Element {
    auto link = make_rc<String>(String::make(url));
    return mat::button({
        .label = rstd::move(label_text),
        .on_click = mat::ClickAction { [open = inputs.open_link, link] {
            open(link->as_str());
        } },
        .variant = mat::ButtonVariant::FilledTonal,
        .modifier = mat::tooltip_trigger(mat::TooltipContent { [link](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = link->clone() });
        } }),
    });
}

[[vui::compose]] auto desktop_name(ref<str> desktop) -> String {
    if (desktop == "cosmic"_str)
        return "COSMIC"_Str;
    if (desktop == "hyprland"_str)
        return "Hyprland"_Str;
    if (desktop == "niri"_str)
        return "Niri"_Str;
    if (desktop == "river"_str)
        return "River"_Str;
    if (desktop == "sway"_str)
        return "Sway"_Str;
    return desktop.is_empty() ? words::this_desktop() : String::make(desktop);
}

[[vui::compose]]
auto empty_state(TargetSnapshot::Ptr snapshot, Scalar width, const DisplaysPageInputs &inputs,
                 const mat::Theme &theme) -> cx::Element {
    const auto &c = theme.colors;
    Vec<cx::Element> body;
    const auto centered_text = [&](String text, Role role) {
        return label(rstd::move(text), role, role == Role::BodyMedium ? c.on_surface : c.on_surface_variant, TextAlignment::Center)
            .align_x(Alignment::Stretch);
    };
    body.push(centered_text(words::no_displays(), Role::TitleMedium));
    if (snapshot->backend) {
        const auto &backend = *snapshot->backend;
        if (backend.name.as_str() == "kde-plasma"_str) {
            body.push(centered_text(words::kde_install(), Role::BodyMedium));
            body.push(cx::row({
                                  external_button(words::github(), display_project_url, inputs),
                                  external_button(words::kde_store(), kde_store_url, inputs),
                              })
                          .align_x(Alignment::Center)
                          .align_y(Alignment::Center));
            body.push(centered_text(words::kde_configure(), Role::BodySmall));
        } else if (backend.name.as_str() == "gnome-shell"_str) {
            body.push(centered_text(words::gnome_install(), Role::BodyMedium));
            body.push(external_button(words::github(), display_project_url, inputs).align_x(Alignment::Center).align_y(Alignment::Center));
        } else if (backend.name.as_str() == "layer-shell"_str && (backend.state.as_str() == "binary_missing"_str || backend.state.as_str() == "flatpak_restricted"_str)) {
            auto desktop = desktop_name(backend.desktop.as_str());
            const bool restricted = backend.state.as_str() == "flatpak_restricted"_str;
            const auto flatpak = backend.flatpak_id.is_empty() ? String {} : rstd::format(" ({})", backend.flatpak_id);
            body.push(centered_text(restricted ? words::layer_flatpak(desktop.as_str(), flatpak.as_str())
                                               : words::layer_missing(desktop.as_str()),
                                    Role::BodyMedium));
            body.push(external_button(words::github(), display_project_url, inputs).align_x(Alignment::Center).align_y(Alignment::Center));
            body.push(centered_text(restricted ? words::layer_flatpak_help() : words::layer_missing_help(), Role::BodySmall));
        }
    }
    return cx::column({ .modifier = cx::Modifier {}.width(width), .hit_self = false }, rstd::move(body))
        .align_x(Alignment::Center)
        .align_y(Alignment::Center);
}

[[vui::compose]]
auto canvas_content(Size size, TargetSnapshot::Ptr snapshot, const Rc<const String> &selected,
                    Selection selection, CanvasEditor editor, const DisplaysPageInputs &inputs, bool busy,
                    const mat::Theme &theme)
    -> cx::Element {
    const auto layout = displays::topology(*snapshot, editor.active.get());
    const auto area = layout.drawing_area(size);
    const auto preview = cx::state(CanvasDragPreview {});
    const auto preview_read = cx::snapshot(preview.value());
    const auto &drag = preview_read.value();
    CanvasDragLayout gestures;
    Vec<cx::Element> children;
    auto blank = cx::pressable(surface({ 0, 0, 0, 0 }), [selection, editor] {
                     if (!editor.dirty() && !editor.busy())
                         (void)selection.set(String {});
                 },
                               { .focus_on_press = false })
                     .align_x(Alignment::Stretch)
                     .align_y(Alignment::Stretch);
    children.push(cx::with_semantics(cx::focusable(rstd::move(blank), vui::Focusability::Never),
                                     { .exclude_subtree = true }));
    if (layout.tiles.is_empty()) {
        const auto empty = empty_state(snapshot.clone(), min(Scalar(480), max(Scalar(0), size.width - 64)), inputs, theme);
        children.push(position(empty, area));
    } else {
        const auto scale = layout.scale(area);
        const auto x = (area.width - layout.width * scale - layout.decoration) / 2;
        const auto y = area.y + (area.height - layout.height * scale) / 2;
        Scalar decoration {};
        Option<cx::Element> moving;
        for (const auto &tile : layout.tiles) {
            const auto left = x + tile.logical.x * scale + decoration;
            const auto top = y - (tile.canvas ? displays::canvas_padding + (tile.vertical_title() ? 0 : displays::canvas_header) : 0);
            const auto width = tile.logical.width * scale + tile.left_decoration() + tile.right_decoration();
            const auto height = tile.logical.height * scale + (tile.canvas ? 2 * displays::canvas_padding + (tile.vertical_title() ? 0 : displays::canvas_header) : 0);
            auto key = make_rc<String>(tile.display ? display_key(tile.display->id) : canvas_key(tile.canvas->id.as_str()));
            const bool current = key->as_str() == selected->as_str();
            const auto tap = mat::ClickAction { [key, selection, current, editor, clear = current && bool(tile.display)] {
                if (!current && (editor.dirty() || editor.busy()))
                    return;
                (void)selection.set(clear ? String {} : key->clone());
            } };
            Rect frame { left, top, width, height };
            const bool draggable = editor.can_mutate() && (tile.display || current || !editor.dirty());
            bool lifted {};
            cx::Element content;
            if (tile.canvas) {
                content = canvas_tile(words::messages(),
                                      tile,
                                      *snapshot,
                                      scale,
                                      frame,
                                      current,
                                      draggable,
                                      theme,
                                      tap,
                                      drag,
                                      gestures);
            } else {
                if (draggable)
                    gestures.sources.push({ tile.display->id, {}, {}, frame });
                lifted = draggable && drag.source && !drag.source->member && drag.source->display == tile.display->id;
                if (lifted) {
                    frame.x = drag.source->frame.x + drag.delta.x;
                    frame.y = drag.source->frame.y + drag.delta.y;
                }
                content = display_tile(words::messages(), *tile.display, current, theme, tap, draggable);
            }
            auto element = position(rstd::move(content), frame).key(cx::Key { key->as_str() });
            if (lifted)
                moving = Some(rstd::move(element));
            else
                children.push(rstd::move(element));
            decoration += tile.left_decoration() + tile.right_decoration();
        }
        if (moving)
            children.push(moving.unwrap());
    }
    auto stage = displays::canvas_drag(cx::stack({ .hit_self = false }, rstd::move(children))
                                           .align_x(Alignment::Stretch)
                                           .align_y(Alignment::Stretch),
                                       make_rc<CanvasDragLayout>(rstd::move(gestures)).to_const(),
                                       preview,
                                       displays::CanvasDropAction { [snapshot = snapshot.clone(), selection, editor](const CanvasDrop &drop) {
                                           edit_canvas_at_drop(drop, *snapshot, selection, editor);
                                       } });
    Vec<cx::Element> actions;
    if (editor.dirty()) {
        actions.push(action_icon(words::reset(), icons::restart_alt(), mat::ClickAction { [editor] {
                                     const auto existing = vui::state::read(editor.draft.value());
                                     if (existing && existing->value().draft)
                                         (void)editor.draft.set({ CanvasDraft::begin(existing->value().draft->observed.clone()) });
                                 } },
                                 !editor.busy(),
                                 mat::ButtonSize::ExtraSmall));
        actions.push(action_icon(words::canvas_apply(), icons::check(), mat::ClickAction { [editor, inputs] {
                                     const auto current = vui::state::read(editor.draft.value());
                                     if (current && current->value().draft && current->value().draft->is_dirty())
                                         send_canvas(inputs, editor, current->value().draft->input());
                                 } },
                                 editor.can_mutate(),
                                 mat::ButtonSize::ExtraSmall));
    }
    actions.push(action_icon(words::refresh_displays(), icons::refresh(), inputs.refresh, inputs.refresh_available && !busy, mat::ButtonSize::ExtraSmall));
    actions.push(mat::assist_chip({
        .label = words::create_canvas(),
        .on_click = mat::ClickAction { [editor, inputs, count = snapshot->canvases.len(), messages = words::messages()] {
            send_canvas(inputs,
                        editor,
                        { .operation = CanvasOperation::Create,
                          .name = messages.canvas_number(i64((count + usize(1)).to_primitive())) });
        } },
        .enabled = editor.can_mutate(),
        .leading = Some(mat::ChipSlot { [](const mat::ChipContentScope &scope) {
            return icons::render(icons::add(), scope.icon_size, scope.color);
        } }),
    }));
    return cx::stack({ .hit_self = false }, [&](cx::StackScope &frame) {
               frame.add(rstd::move(stage));
               frame.add(cx::row({
                                     .modifier = frame.align(Alignment::End, Alignment::Start).height(48),
                                     .vertical = Some(Alignment::Center),
                                     .hit_self = false,
                                 },
                                 rstd::move(actions)));
           })
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

struct PaneExtent {
    cx::NodeRef node;
    cx::State<Size> size;
};

[[vui::compose]]
auto remember_pane_extent() -> PaneExtent {
    return { cx::node(), cx::state(Size {}) };
}

[[vui::compose]]
auto observe_pane_geometry(const PaneExtent &pane) -> void {
    cx::effect({ pane.node }, [node = pane.node, extent = pane.size](cx::CommittedContext &context) -> cx::ComposeResult<cx::EffectLease> {
        auto id = context.resolve(node);
        if (!id)
            return Err(id.unwrap_err());
        auto observed = context.session().document().on_geometry_changed(*id, *id, [extent](const Option<vui::RelativeGeometry> &geometry) {
            if (!geometry || !geometry->visible)
                return;
            const Size size { geometry->bounds.width, geometry->bounds.height };
            auto previous = vui::state::read(extent.value());
            // Publish state for the next composition, never subcompose inside split layout.
            if (previous && previous->value() != size)
                (void)extent.set(size);
        });
        if (!observed)
            return Err(cx::ComposeError(cx::ComposeStage::Effect, Some(observed.unwrap_err())));
        return Ok(cx::EffectLease([binding = observed.unwrap()] mutable {
            binding.disconnect();
        }));
    });
}

[[vui::compose]]
auto measured_pane(cx::ContentFor<Size> content, Color background) -> cx::Element {
    const auto pane = remember_pane_extent();
    observe_pane_geometry(pane);
    return cx::stack({
                         .modifier = cx::Modifier {}.background(background, 16),
                         .hit_self = false,
                         .reference = Some(cx::NodeRef(pane.node)),
                     },
                     { content(pane.size.get()) })
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

[[vui::compose]]
auto canvas_pane(TargetSnapshot::Ptr snapshot, const Rc<const String> &selected, Selection selection,
                 CanvasEditor editor, const DisplaysPageInputs &inputs, bool busy, const mat::Theme &theme) -> cx::Element {
    return measured_pane(cx::ContentFor<Size> {
                             [snapshot = snapshot.clone(), selected, selection, editor, inputs, busy, theme]
                             [[vui::compose]] (Size bounds) -> cx::Element {
                                 const auto width = max(Scalar {}, bounds.width - 2 * displays::canvas_inset_x);
                                 const auto height = max(Scalar {}, bounds.height - 2 * displays::canvas_inset_y);
                                 if (width <= 0 || height <= 0)
                                     return {};
                                 return position(canvas_content({ width, height }, snapshot.clone(), selected, selection, editor, inputs, busy, theme),
                                                 { displays::canvas_inset_x, displays::canvas_inset_y, width, height });
                             } },
                         theme.colors.surface);
}

struct TargetLayoutForm {
    using Ptr = Rc<const TargetLayoutForm>;
    LayoutPreferences values;
    bool wallpaper_override {}, can_reset {}, connected {}, busy {};
    cx::Action<void(TargetLayoutEdit)> edit;
    mat::ClickAction reset;
};

auto target_layout_form(const TargetDisplay *display, const TargetCanvas *canvas,
                        const DisplaysPageInputs &inputs, const TargetLayoutCommandView &commands,
                        mat::ClickAction reset) -> TargetLayoutForm::Ptr {
    if (!canvas && (!display || !display->canvas_id.is_empty()))
        return {};

    const auto &preferences = canvas                    ? canvas->effective_layout
                              : display->display_layout ? display->display_layout
                                                        : display->effective_layout;
    auto values = preferences ? *preferences : LayoutPreferences {};
    if (values.fill_mode == FillMode::Unknown)
        values.fill_mode = FillMode::Stretch;
    if (values.rotation == Rotation::Unknown)
        values.rotation = Rotation::Normal;
    if (values.flip == Flip::Unknown)
        values.flip = Flip::None;
    if (!values.location_set)
        values.location = { u32(50), u32(50) };
    const auto key = canvas ? canvas_key(canvas->id.as_str()) : display_key(display->id);
    if (const auto pending = commands.pending_location(key.as_str()))
        values.location = *pending;

    const auto edit = canvas
                          ? cx::Action<void(TargetLayoutEdit)> { [submit = inputs.edit_canvas_layout, id = make_rc<String>(canvas->id.clone())](
                                                                     TargetLayoutEdit command) {
                                submit(id->clone(), command);
                            } }
                          : cx::Action<void(TargetLayoutEdit)> { [submit = inputs.edit_display_layout, id = display->id](
                                                                     TargetLayoutEdit command) {
                                submit(id, command);
                            } };
    return make_rc<TargetLayoutForm>(TargetLayoutForm { values,
                                                        display && display->effective_layout_source == LayoutSource::Wallpaper,
                                                        !(canvas ? canvas->layout_override : display->layout_override).is_empty(),
                                                        commands.connected,
                                                        commands.busy,
                                                        edit,
                                                        reset })
        .to_const();
}

[[vui::compose]]
auto layout_controls(const TargetLayoutForm &form, Scalar width, const mat::Theme &theme) -> cx::Element {
    const bool ready = form.connected && !form.busy;
    auto header = cx::row([&](cx::RowScope &row) {
        row.add(label(words::layout(), Role::TitleSmall, theme.colors.on_surface, TextAlignment::Start, 0, row.weight(1).then(row.align(Alignment::Center))));
        if (form.wallpaper_override)
            row.add(mat::assist_chip({
                .label = words::wallpaper_override(),
                .on_click = mat::ClickAction { [] {
                } },
            }));
        row.add(action_icon(words::revert_layout(), icons::settings_backup_restore(), form.reset, ready && form.can_reset, mat::ButtonSize::ExtraSmall));
    });
    const auto edit_field = cx::Action<void(LayoutFieldEdit)> { [send = form.edit, location = form.values.location](
                                                                    LayoutFieldEdit edit) {
        using Field = LayoutFieldEdit::Field;
        using TargetField = TargetLayoutField;
        switch (edit.field) {
        case Field::Fill:
            send({ .field = TargetField::FillMode, .fill_mode = edit.fill_mode });
            break;
        case Field::Horizontal:
            send({ .field = TargetField::Location, .location = { edit.percent, location.y } });
            break;
        case Field::Vertical:
            send({ .field = TargetField::Location, .location = { location.x, edit.percent } });
            break;
        case Field::Rotation:
            send({ .field = TargetField::Rotation, .rotation = edit.rotation });
            break;
        case Field::Flip:
            send({ .field = TargetField::Flip, .flip = edit.flip });
            break;
        }
    } };
    return cx::column({
                          cx::native(vui::LayoutKind::Leaf, { .style = { .hit_test_visible = false }, .modifier = cx::Modifier {}.height(8) }, {}),
                          mat::list_item_divider().align_x(Alignment::Stretch),
                          rstd::move(header).align_x(Alignment::Stretch),
                          layout_fields(form.values, width, ready, form.connected, edit_field),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto renderer_connection(const DisplayLink *link, const mat::Theme &theme) -> cx::Element {
    const bool connected = link && link->active;
    const auto &c = theme.colors;
    auto renderer = cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(icons::render(connected ? icons::play_arrow() : icons::pause(), 24, connected ? c.primary : c.on_surface_variant));
        row.add(label(link ? link->renderer_id.clone() : words::idle(), Role::BodyMedium, c.on_surface_variant, TextAlignment::Start, 1, row.weight(1)));
    });
    return cx::column({
                          mat::list_item_divider().align_x(Alignment::Stretch),
                          label(connected ? words::connected() : words::assigned(), Role::TitleSmall, c.on_surface),
                          rstd::move(renderer).align_x(Alignment::Stretch),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto pause_button(u64 id, bool manually_paused, const DisplaysPageInputs &inputs, bool busy) -> cx::Element {
    return action_icon(manually_paused ? words::resume() : words::pause(),
                       manually_paused ? icons::play_arrow() : icons::pause(),
                       mat::ClickAction { [pause = inputs.pause, id, manually_paused] {
                           pause(id, !manually_paused);
                       } },
                       !busy);
}

[[vui::compose]]
auto member_dimension(u32 amount, String caption, bool enabled, cx::Action<void(u32)> configure) -> cx::Element {
    const auto field = cx::group(cx::Key { vui::Serial(amount.to_primitive()) });
    const auto remembered = cx::remember_ref<vui::TextEdit>([amount] {
        return vui::TextEdit::create(rstd::format("{}", amount).as_str()).unwrap();
    });
    const auto model = cx::require(remembered.get());
    auto focus = *cx::require(cx::remember_ref<Rc<bool>>([] {
                                  return make_rc<bool>(false);
                              }).get());
    const auto commit = mat::ClickAction { [remembered, amount, configure, enabled] {
        if (!enabled)
            return;
        const auto model = remembered.get();
        if (!model)
            return;
        auto text = vui::state::read((*model)->value());
        if (!text || text->value().composing)
            return;
        const auto parsed = rstd::from_str<u32>(text->value().text.text()).ok();
        if (parsed && *parsed > u32 {} && *parsed <= u32(99999) && *parsed != amount)
            configure(*parsed);
        (void)(*model)->set_text(rstd::format("{}", amount).as_str());
    } };
    auto input =
        mat::text_field(
            {
                .model = model->clone(),
                .placeholder = rstd::move(caption),
                .on_submit = Some(cx::TextFieldSubmitAction { [commit](const vui::TextEditState &) {
                    commit();
                } }),
                .variant = mat::TextFieldVariant::Outlined,
                .enabled = enabled,
                .size = mat::TextFieldSize::ExtraSmall,
            })
            .modifier(cx::Modifier {}.width(68));
    return cx::on_focus_changed(rstd::move(input), cx::FocusChangedAction { [focus, commit](vui::FocusState state) mutable {
                                    const bool previous = *focus;
                                    *focus.get() = state.has_focus;
                                    if (previous && !state.has_focus)
                                        commit();
                                } });
}

[[vui::compose]]
auto member_fields(String name, usize index, CanvasEditor editor,
                   const mat::Theme &theme) -> cx::Element {
    const auto &member = editor.active->members[index];
    const auto &c = theme.colors;
    const auto &original = member.minimum;
    const auto locked = member.requested.aspect_locked;
    const auto width = member.effective.width;
    const auto height = member.effective.height;
    auto key = make_rc<String>(member.requested.settings_key.clone());
    const bool enabled = editor.can_mutate();
    auto source_size = original
                           ? words::original_size(dimension(original->width, original->height).as_str())
                           : words::offline();
    auto lock = mat::icon_toggle_button({
        .label = locked ? words::unlock_aspect() : words::lock_aspect(),
        .checked = locked,
        .on_change = cx::Action<void(bool)> { [state = editor.draft, key](bool value) {
            change_canvas(state, [&](CanvasDraft &draft) {
                return draft.set_lock(key->as_str(), value);
            });
        } },
        .enabled = enabled,
        .size = mat::ButtonSize::ExtraSmall,
        .modifier = cx::Modifier {}.width(36),
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(locked ? icons::lock() : icons::lock_open()),
    });
    auto header = cx::row({ .vertical = Some(Alignment::Center) }, [&](cx::RowScope &row) {
        row.add(label(rstd::move(name), Role::BodyLarge, c.on_surface, TextAlignment::Start, 1, row.weight(1)));
        row.add(tag(source_size.as_str(), theme).max_width(148));
    });
    return cx::column({
                          .modifier = cx::Modifier {}.background(c.surface_container, 12).padding(12),
                          .hit_self = false,
                      },
                      {
                          rstd::move(header).align_x(Alignment::Stretch),
                          cx::row({ .gap = 6, .vertical = Some(Alignment::Center) }, {
                                                                                         member_dimension(width, words::width(), enabled, cx::Action<void(u32)> { [state = editor.draft, key](u32 amount) {
                                                                                                              change_canvas(state, [&](CanvasDraft &draft) {
                                                                                                                  return draft.configure(key->as_str(), true, amount);
                                                                                                              });
                                                                                                          } }),
                                                                                         label("×"_Str, Role::BodyLarge, c.on_surface_variant, TextAlignment::Center, 1, cx::Modifier {}.width(16)),
                                                                                         member_dimension(height, words::height(), enabled, cx::Action<void(u32)> { [state = editor.draft, key](u32 amount) {
                                                                                                              change_canvas(state, [&](CanvasDraft &draft) {
                                                                                                                  return draft.configure(key->as_str(), false, amount);
                                                                                                              });
                                                                                                          } }),
                                                                                         rstd::move(lock),
                                                                                         action_icon(words::reset_original_size(), icons::settings_backup_restore(), mat::ClickAction { [state = editor.draft, key] {
                                                                                                         change_canvas(state, [&](CanvasDraft &draft) {
                                                                                                             return draft.reset_size(key->as_str());
                                                                                                         });
                                                                                                     } },
                                                                                                     enabled && original && (width != original->width || height != original->height),
                                                                                                     mat::ButtonSize::ExtraSmall,
                                                                                                     cx::Modifier {}.width(36)),
                                                                                     }),
                      });
}

[[vui::compose]]
auto canvas_members(CanvasEditor editor, TargetSnapshot::Ptr snapshot, const mat::Theme &theme)
    -> cx::Element {
    if (!editor.active || editor.active->members.is_empty())
        return {};
    const auto &c = theme.colors;
    Vec<cx::Element> members;
    for (auto index = usize {}; index < editor.active->members.len(); ++index) {
        const auto &member = editor.active->members[index];
        const auto key = member.requested.settings_key.as_str();
        const auto row = cx::group(cx::Key { key });
        members.push(member_fields(
            member_name(words::messages(), *snapshot, key, member.display_ids.as_slice()),
            index,
            editor,
            theme));
    }
    return cx::column({
                          mat::list_item_divider().align_x(Alignment::Stretch),
                          label(words::displays(), Role::TitleSmall, c.on_surface),
                          cx::flow_row(rstd::move(members), { .column_spacing = 8, .row_spacing = 8 }).align_x(Alignment::Stretch),
                      })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto controls(Scalar width, TargetSnapshot::Ptr snapshot, const TargetDisplay *display, const TargetCanvas *canvas,
              Selection selection, cx::State<u64> editing, CanvasEditor editor,
              const DisplaysPageInputs &inputs, bool busy, const TargetLayoutForm::Ptr &layout,
              const mat::Theme &theme) -> cx::Element {
    if (!display && !canvas)
        return {};
    const auto &c = theme.colors;
    auto header = cx::row([&](cx::RowScope &row) {
        auto title = display         ? display_label(words::messages(), *display)
                     : editor.active ? editor.active->name.clone()
                                     : canvas_label(words::messages(), *canvas);
        row.add(label(rstd::move(title), Role::TitleMedium, c.on_surface, TextAlignment::Start, 2, row.weight(1).then(row.align(Alignment::Center))));
        if (display) {
            for (const auto &condition : display->conditions)
                row.add(condition_tag(words::messages(), condition, theme).align_y(Alignment::Center));
            row.add(pause_button(display->id, display->manual_paused, inputs, busy).align_y(Alignment::Center));
            if (inputs.rename_supported) {
                row.add(action_icon(words::edit_display(), icons::edit(), mat::ClickAction { [editing, id = display->id] {
                                        (void)editing.set(id);
                                    } },
                                    !busy)
                            .align_y(Alignment::Center));
            }
        } else {
            const bool enabled = editor.active && editor.can_mutate() && !editor.dirty();
            row.add(action_icon(words::edit_canvas(), icons::edit(), mat::ClickAction { [route = editor.dialog] {
                                    (void)route.set(CanvasDialog::Rename);
                                } },
                                enabled));
            row.add(action_icon(words::delete_canvas(), icons::delete_forever(), mat::ClickAction { [route = editor.dialog] {
                                    (void)route.set(CanvasDialog::Delete);
                                } },
                                enabled));
        }
        row.add(action_icon(words::close(), icons::close(), mat::ClickAction { [selection] {
                                (void)selection.set(String {});
                            } },
                            !editor.dirty() && !editor.busy())
                    .align_y(Alignment::Center));
    });

    Vec<cx::Element> properties;
    if (canvas) {
        for (const auto &entry : snapshot->displays) {
            if (entry->canvas_id.as_str() != canvas->id.as_str())
                continue;
            const auto row = cx::group(cx::Key { vui::Serial(entry->id.to_primitive()) });
            properties.push(cx::row({ .gap = 4, .hit_self = false }, [&](cx::RowScope &item) {
                item.add(label(display_label(words::messages(), *entry), Role::LabelMedium, c.on_surface, TextAlignment::Start, 1, item.align(Alignment::Center)));
                item.add(pause_button(entry->id, entry->manual_paused, inputs, busy));
                if (entry->paused)
                    item.add(tag((entry->manual_paused ? words::paused() : words::automatically_paused()).as_str(), theme)
                                 .align_y(Alignment::Center));
            }));
        }
    } else if (display->paused) {
        properties.push(tag((display->manual_paused ? words::paused() : words::automatically_paused()).as_str(), theme));
    }
    const auto id = display ? rstd::format("#{}", display->id) : canvas->id.clone();
    properties.push(tag(words::target_id(id.as_str()).as_str(), theme));
    if (display) {
        properties.push(tag(dimension(display->width, display->height).as_str(), theme));
        const auto refresh = display->refresh_mhz.to_primitive();
        if (refresh > 0) {
            const auto tail = refresh % 1000;
            auto fraction = rstd::format("{}{}{}", tail / 100, tail / 10 % 10, tail % 10);
            properties.push(tag(rstd::format("{}.{} Hz", refresh / 1000, fraction).as_str(), theme));
        }
        if (display->canvas_rect && display->canvas_rect->width > u32 {}) {
            const auto &rect = *display->canvas_rect;
            properties.push(tag(rstd::format("{}, {} · {}", rect.x, rect.y, dimension(rect.width, rect.height)).as_str(), theme));
        }
        if (!display->canvas_id.is_empty()) {
            const auto *owner = snapshot->find_canvas(display->canvas_id.as_str());
            const auto key = make_rc<String>(canvas_key(display->canvas_id.as_str()));
            properties.push(mat::assist_chip({
                .label = owner ? canvas_label(words::messages(), *owner) : words::canvas(),
                .on_click = mat::ClickAction { [selection, key] {
                    (void)selection.set(key->clone());
                } },
                .enabled = bool(owner),
            }));
        }
    } else {
        if (canvas->members.is_empty()) {
            properties.push(tag(words::empty().as_str(), theme));
        } else if (editor.active && editor.dirty()) {
            const auto scene = displays::topology(*snapshot, editor.active.get());
            for (const auto &tile : scene.tiles) {
                if (tile.canvas == canvas) {
                    properties.push(tag(dimension(u32(unsigned(tile.logical.width)),
                                                  u32(unsigned(tile.logical.height)))
                                            .as_str(),
                                        theme));
                    break;
                }
            }
        } else if (canvas->extent) {
            properties.push(tag(dimension(canvas->extent->width, canvas->extent->height).as_str(), theme));
        }
        properties.push(tag(words::members_online(i64(canvas->members.len().to_primitive()),
                                                  i64(canvas->online_display_count().to_primitive()))
                                .as_str(),
                            theme));
    }
    auto content = cx::column({ .gap = 8 }, [&](cx::ColumnScope &rows) {
        rows.add(rstd::move(header).align_x(Alignment::Stretch));
        rows.add(cx::flow_row(rstd::move(properties), { .column_spacing = 8, .row_spacing = 8 }).align_x(Alignment::Stretch));
        if (layout) {
            const auto key = display ? display_key(display->id) : canvas_key(canvas->id.as_str());
            const auto scope = cx::group(cx::Key { key.as_str() });
            rows.add(layout_controls(*layout, width, theme));
        }
        const auto *link = display && !display->links.is_empty() ? &display->links[usize {}] : nullptr;
        rows.add(renderer_connection(link, theme));
        if (canvas)
            rows.add(canvas_members(editor, snapshot.clone(), theme));
    });
    return cx::stack({ .modifier = cx::Modifier {}.padding(16), .hit_self = false }, { rstd::move(content) })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto details_scroll(cx::Element body) -> cx::Element {
    const auto scroll = cx::node();
    auto viewport = cx::scroll_view(rstd::move(body),
                                    { .motion = { .enabled = true, .synchronous_drag = true }, .viewport_layout = { .fit_width = true } })
                        .align_x(Alignment::Stretch)
                        .align_y(Alignment::Stretch)
                        .reference(scroll);
    return mat::non_interactive_scrollbar({
                                              .viewport = rstd::move(viewport),
                                              .scroll = scroll,
                                          })
        .align_x(Alignment::Stretch)
        .align_y(Alignment::Stretch);
}

[[vui::compose]]
auto details_pane(TargetSnapshot::Ptr snapshot, const TargetDisplay *display, const TargetCanvas *canvas,
                  Selection selection, cx::State<u64> editing, CanvasEditor editor,
                  const DisplaysPageInputs &inputs, bool busy, TargetLayoutForm::Ptr layout,
                  const mat::Theme &theme) -> cx::Element {
    return measured_pane(cx::ContentFor<Size> {
                             [snapshot = snapshot.clone(), display, canvas, selection, editing, editor, inputs, busy, layout, theme]
                             [[vui::compose]] (Size bounds) -> cx::Element {
                                 if ((!display && !canvas) || bounds.width <= 32)
                                     return {};
                                 return details_scroll(controls(bounds.width - 32, snapshot.clone(), display, canvas, selection, editing, editor, inputs, busy, layout, theme));
                             } },
                         theme.colors.surface);
}

[[vui::compose]]
auto rename_dialog(const TargetDisplay *display, const DisplaysPageInputs &inputs, cx::State<u64> editing,
                   Scalar width) -> cx::Element {
    const auto system_name = make_rc<String>(display->name.is_empty()
                                                 ? words::display_number(rstd::format("{}", display->id).as_str())
                                                 : display->name.clone());
    const auto original = display->alias.is_empty() ? system_name->as_str() : display->alias.as_str();
    const bool has_alias = !display->alias.is_empty();
    const auto draft = cx::remember_ref<vui::TextEdit>([original] {
        return vui::TextEdit::create(original).unwrap();
    });
    auto *model = cx::require(draft.get());
    const auto value = model->value();
    const auto field = cx::snapshot(value);
    const auto view = field.value().text.text().trim();
    const auto reset = cx::state(false);
    const bool resetting = reset.get() && view == system_name->as_str();
    const bool save_ready = !field.value().composing && (resetting ? has_alias : view != original);
    const bool reset_ready = !resetting && (has_alias || view != system_name->as_str());
    const auto close = mat::ClickAction { [editing] {
        (void)editing.set(u64 {});
    } };
    const auto save = mat::ClickAction { [rename = inputs.rename, close, id = display->id, value, save_ready, resetting] {
        if (!save_ready)
            return;
        const auto text = vui::state::read(value);
        if (!text || text->value().composing)
            return;
        const auto name = text->value().text.text().trim();
        const bool clear = resetting || name.is_empty();
        rename(id, clear ? String {} : String::make(name), clear);
        close();
    } };
    auto entry =
        mat::text_field(
            {
                .model = model->clone(),
                .placeholder = words::display_name(),
                .on_submit = Some(cx::TextFieldSubmitAction { [save](const vui::TextEditState &) {
                    save();
                } }),
                .variant = mat::TextFieldVariant::Outlined,
                .input = { .propagate_escape = true },
                .size = mat::TextFieldSize::ExtraSmall,
            })
            .align_x(Alignment::Stretch);
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .width = Some(min(Scalar(400), max(Scalar(0), width - 48))) },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
            return mat::text({ .value = words::edit_display() });
        } }),
        .content = Some(mat::DialogSlot { [entry](const mat::DialogContentStyle &) {
            return entry;
        } }),
        .auxiliary_action =
            [draft, reset, system_name, reset_ready] {
                return mat::button({
                    .label = words::reset(),
                    .on_click = mat::ClickAction { [draft, reset, system_name] {
                        const auto writer = draft.get();
                        if (!writer)
                            return;
                        (void)(*writer)->set_text(system_name->as_str());
                        (void)reset.set(true);
                    } },
                    .enabled = reset_ready,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .dismiss_button =
            [close] {
                return mat::button({
                    .label = words::cancel(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [save, save_ready] {
                return mat::button({
                    .label = words::save(),
                    .on_click = save,
                    .enabled = save_ready,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}

[[vui::compose]]
auto revert_layout_dialog(Scalar width, const TargetLayoutForm &layout, mat::ClickAction close) -> cx::Element {
    const auto text = [](String value) {
        return mat::DialogSlot { [caption = rstd::move(value)](const mat::DialogContentStyle &) {
            return mat::text({ .value = caption.clone(), .wrap = Some(vui::TextWrap::WordOrCharacter) });
        } };
    };
    auto confirm = mat::ClickAction { [edit = layout.edit, close] {
        edit({ .field = TargetLayoutField::Reset });
        close();
    } };
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .width = Some(min(Scalar(400), max(Scalar(1), width - 48))) },
        .title = Some(text(words::revert_layout_question())),
        .text = Some(text(words::revert_layout_hint())),
        .dismiss_button =
            [close] {
                return mat::button({
                    .label = words::cancel(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
        .confirm_button =
            [enabled = !layout.busy, confirm] {
                return mat::button({
                    .label = words::reset(),
                    .on_click = confirm,
                    .enabled = enabled,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}
}

auto displays_page(Size size, bool compact_window, const DisplaysPageInputs &inputs) -> cx::Element {
    const auto theme = mat::current_theme();
    auto snapshot = cx::read(inputs.targets);
    const auto commands = cx::read(inputs.commands);
    const auto selection = cx::state(String {});
    const auto editing = cx::state(u64 {});
    const auto revert_target = cx::state(String {});
    const auto layout_commands = cx::read(inputs.layout_commands);
    const auto draft = cx::state(CanvasDraftValue {});
    const auto canvas_dialog = cx::state(CanvasDialog::None);
    const auto canvas_ticket = cx::state(u64 {});
    const auto canvas_view = cx::read(inputs.canvas_commands);
    const auto active_ticket = canvas_ticket.get();
    auto active_draft = draft.get().draft;
    const auto selected = make_rc<String>(selection.get());
    const auto editing_id = editing.get();
    const TargetDisplay *display {};
    Option<Arc<TargetCanvas>> current_canvas;
    if (!selected->is_empty()) {
        for (const auto &item : snapshot->displays)
            if (display_key(item->id).as_str() == selected->as_str()) {
                display = &*item;
                break;
            }
        if (!display)
            for (const auto &item : snapshot->canvases)
                if (canvas_key(item->id.as_str()).as_str() == selected->as_str()) {
                    current_canvas = Some(item.clone());
                    break;
                }
    }
    const auto *canvas = current_canvas ? &**current_canvas : nullptr;
    const bool show_details = display || bool(current_canvas);
    const auto open_revert = mat::ClickAction { [revert_target, selected] {
        (void)revert_target.set(selected->clone());
    } };
    const auto close_revert = mat::ClickAction { [revert_target] {
        (void)revert_target.set(String {});
    } };
    const auto layout = target_layout_form(display, canvas, inputs, *layout_commands, open_revert);
    const auto &revert_key = revert_target.get();
    const bool show_revert = layout && layout->connected && layout->can_reset &&
                             !revert_key.is_empty() && revert_key.as_str() == selected->as_str();
    if (!revert_key.is_empty() && !show_revert) {
        cx::on_commit([close_revert](cx::CommittedContext &) -> cx::ComposeResult<empty> {
            close_revert();
            return Ok(empty {});
        });
    }
    if (!selected->is_empty() && !show_details && active_ticket == u64 {}) {
        cx::on_commit([selection](cx::CommittedContext &) -> cx::ComposeResult<empty> {
            (void)selection.set(String {});
            return Ok(empty {});
        });
    }
    bool consumed {};
    if (active_ticket != u64 {} && active_ticket == canvas_view->ticket && !canvas_view->busy) {
        const auto operation = canvas_view->operation;
        Option<Arc<TargetCanvas>> published;
        for (const auto &item : snapshot->canvases) {
            if (item->id.as_str() == canvas_view->id.as_str()) {
                published = Some(item.clone());
                break;
            }
        }
        const bool gone = !published && snapshot->canvases_known;
        const bool read_back = published && (*published)->revision >= canvas_view->revision;
        if (!canvas_view->accepted || (operation == CanvasOperation::Delete ? gone : read_back)) {
            consumed = true;
            const bool select_created = !active_draft || !active_draft->is_dirty();
            cx::on_commit([accepted = canvas_view->accepted, target = published.clone(), operation, select_created, selection, draft, canvas_ticket](cx::CommittedContext &) -> cx::ComposeResult<empty> {
                if (accepted) {
                    switch (operation) {
                    case CanvasOperation::Create:
                        if (select_created) {
                            (void)selection.set(canvas_key((*target)->id.as_str()));
                            (void)draft.set({ CanvasDraft::begin((*target).clone()) });
                        }
                        break;
                    case CanvasOperation::Update:
                        (void)draft.set({ CanvasDraft::begin((*target).clone()) });
                        break;
                    case CanvasOperation::Delete:
                        (void)selection.set(String {});
                        (void)draft.set({});
                        break;
                    }
                }
                (void)canvas_ticket.set(u64 {});
                return Ok(empty {});
            });
        }
    }
    if (!consumed && active_ticket == u64 {} && current_canvas) {
        if (!active_draft || active_draft->source->id.as_str() != (*current_canvas)->id.as_str())
            active_draft = CanvasDraft::begin((*current_canvas).clone());
        else if (!Arc<TargetCanvas>::ptr_eq(active_draft->observed, *current_canvas))
            active_draft = active_draft->is_dirty() ? active_draft->with_runtime((*current_canvas).clone())
                                                    : CanvasDraft::begin((*current_canvas).clone());
        if (active_draft.get() != draft.get().draft.get())
            cx::on_commit([draft, active_draft](cx::CommittedContext &) -> cx::ComposeResult<empty> {
                (void)draft.set({ active_draft });
                return Ok(empty {});
            });
    } else if (!consumed && active_ticket == u64 {} && !current_canvas && active_draft) {
        cx::on_commit([draft, canvas_dialog](cx::CommittedContext &) -> cx::ComposeResult<empty> {
            (void)draft.set({});
            (void)canvas_dialog.set(CanvasDialog::None);
            return Ok(empty {});
        });
        active_draft = {};
    }
    const auto route = canvas_dialog.get();
    const auto editor = CanvasEditor { draft, canvas_ticket, canvas_dialog, active_draft, canvas_view->connected, canvas_view->busy || active_ticket != u64 {} };
    const auto available_width = max(Scalar {}, size.width - 2 * page_inset);
    const auto available_height = max(Scalar {}, size.height - 2 * page_inset - (compact_window ? 64 : 0));
    const bool horizontal = available_width >= expanded_width;
    const auto split_extent = max(Scalar {}, (horizontal ? available_width : available_height) - mat::SplitDividerExtent);
    const auto leading = split_extent * (horizontal ? 5.f / 6.f : 5.f / 9.f);
    // Limit the canvas through the details minimum so it can fill the space during the slide.
    const auto trailing = min(split_extent / 2, max(split_extent - leading, horizontal ? Scalar(320) : Scalar(160)));
    auto splitter = mat::split_view({
                                        .leading = canvas_pane(snapshot.clone(), selected, selection, editor, inputs, commands->busy, theme),
                                        .trailing = details_pane(snapshot.clone(), display, canvas, selection, editing, editor, inputs, commands->busy, layout, theme),
                                        .control = {
                                            .layout = {
                                                .axis = {
                                                    .leading = { .minimum = split_extent / 2, .preferred = leading },
                                                    .trailing = { .minimum = trailing, .preferred = trailing },
                                                    .divider = mat::SplitDividerExtent,
                                                },
                                                .orientation = horizontal ? vui::SplitOrientation::Horizontal : vui::SplitOrientation::Vertical,
                                            },
                                            .trailing_expanded = show_details,
                                            .transition = Some(vui::SpringSpec { .stiffness = 250, .damping_ratio = 0.65f }),
                                            .pane_motion = vui::SplitPaneMotion::Slide,
                                        },
                                    })
                        .align_x(Alignment::Stretch)
                        .align_y(Alignment::Stretch);
    auto title = compact_window ? mat::top_app_bar({ .title = words::displays() }) : cx::Element {};
    auto main = cx::column({ .horizontal = Some(Alignment::Stretch) }, [&](cx::ColumnScope &page) {
                    page.add(cx::stack({
                                           .modifier = cx::Modifier {}.height(compact_window ? 64 : 0),
                                           .hit_self = false,
                                       },
                                       { rstd::move(title) })
                                 .key(cx::Key { "displays-page-header"_str }));
                    page.add(cx::stack({
                                           .modifier = page.weight(1).padding(page_inset),
                                           .hit_self = false,
                                       },
                                       { rstd::move(splitter) })
                                 .key(cx::Key { "displays-split-body"_str }));
                }).align_x(Alignment::Stretch)
                    .align_y(Alignment::Stretch);
    const auto *edit_target = editing_id == u64 {} ? nullptr : snapshot->find_display(editing_id);
    Vec<cx::Element> overlays;
    if (show_revert)
        overlays.push(revert_layout_dialog(size.width, *layout, close_revert)
                          .key(cx::Key { "displays-layout-revert"_str }));
    if (edit_target)
        overlays.push(rename_dialog(edit_target, inputs, editing, size.width).key(cx::Key { vui::Serial(editing_id.to_primitive()) }));
    if (canvas && editor.active && route != CanvasDialog::None) {
        const auto close = mat::ClickAction { [canvas_dialog] {
            (void)canvas_dialog.set(CanvasDialog::None);
        } };
        if (route == CanvasDialog::Rename) {
            overlays.push(displays::canvas_name_dialog(editor.active->name.clone(), size.width, cx::Action<void(String)> { [editor, inputs](String next_name) {
                                                           auto next = make_rc<CanvasDraft>(editor.active->clone());
                                                           if (!next.get()->rename(rstd::move(next_name)))
                                                               return;
                                                           auto intent = next->input();
                                                           (void)editor.draft.set({ rstd::move(next).to_const() });
                                                           send_canvas(inputs, editor, rstd::move(intent));
                                                       } },
                                                       close)
                              .key(cx::Key { "displays-canvas-name"_str }));
        } else {
            overlays.push(displays::canvas_delete_dialog(size.width, mat::ClickAction { [editor, inputs] {
                                                             send_canvas(inputs, editor, { .operation = CanvasOperation::Delete, .id = editor.active->source->id.clone(), .expected_revision = editor.active->source->revision });
                                                         } },
                                                         close)
                              .key(cx::Key { "displays-canvas-delete"_str }));
        }
    }
    return cx::fragment({
        mat::combo_box_host({ .content = [main] {
            return main;
        } }),
        cx::overlay_portal(cx::fragment(rstd::move(overlays))),
    });
}
}
