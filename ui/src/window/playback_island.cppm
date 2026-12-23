export module waywallen.vui_ui:window.playback_island;
import :backend.connection;
import :icons.slots;
import :images.thumbnails;
import :l10n.playlist_edit;
import :l10n.playlists;
import :l10n.status;
import :l10n.window;
import :library.model;
import :playlists.feed;
import :presentation.now_playing;
import :presentation.targets;
import :status.feed;
import :ui.window_insets;
import :window.playback_progress;
import :window.playback_reveal;
import rstd;
import vui;
import vui.compose;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::min;
using rstd::cmp::max;
using vui::Alignment;
using vui::Color;
using vui::Scalar;
using vui::Size;
namespace mat = vui::material3;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
export struct PlaybackIslandInputs {
    vui::state::Value<PlaylistSnapshot::Ptr> playlists;
    vui::state::Value<NowPlayingSnapshot::Ptr> playing;
    vui::state::Value<DaemonView> daemon;
    vui::state::Value<StatusSnapshot::Ptr> status;
    ThumbnailStore *images;
    cx::Action<void(int)> step;
    cx::Action<void(StatusGlobalAction, bool)> toggle;
};

namespace {
namespace tr = l10n::window;
const Color surface = Color::from_srgba8(33, 28, 39).unwrap();
const Color foreground = Color::from_srgba8(254, 250, 255).unwrap();
const Color secondary = Color::from_srgba8(208, 199, 217).unwrap();
const Color accent = Color::from_srgba8(219, 186, 255).unwrap();
constexpr Scalar bar_height = 34;
constexpr Scalar ring_size = 30;
constexpr Scalar artwork_size = 24;
constexpr Scalar transport_width = 3 * bar_height + 6;
constexpr Scalar compact_width = transport_width + bar_height;
constexpr Scalar full_width = 196;
constexpr Scalar header_height = bar_height + 8;
constexpr Scalar row_height = 62;

struct PlayingRow {
    usize index;
    String targets;
};

struct ActiveRows {
    using Ptr = rstd::sync::Arc<ActiveRows>;
    PlaylistSnapshot::Ptr snapshot;
    Vec<PlayingRow> items;

    auto status(const PlayingRow &row) const -> const PlaylistDisplay & {
        return (*snapshot->displays)[row.index];
    }
    usize playlists {};
};

auto active_rows(const PlaylistSnapshot::Ptr &snapshot) -> ActiveRows::Ptr {
    ActiveRows rows { snapshot.clone() };
    for (usize index {}; index < snapshot->displays->len(); index += usize(1)) {
        const auto &display = (*snapshot->displays)[index];
        if (display.active <= i64())
            continue;
        const auto *target = snapshot->targets->find_display(display.display);
        auto label = target ? target->label.clone() : rstd::format("#{}", display.display);
        bool seen = false;
        PlayingRow *same = nullptr;
        for (auto &row : rows.items) {
            const auto &other = rows.status(row);
            if (other.active != display.active)
                continue;
            seen = true;
            if (other.current_id.as_str() == display.current_id.as_str() &&
                other.waiting == display.waiting && other.waiting_for_video_end == display.waiting_for_video_end &&
                other.remaining_secs == display.remaining_secs && other.error.as_str() == display.error.as_str()) {
                same = rstd::addressof(row);
                break;
            }
        }
        if (!seen)
            rows.playlists += usize(1);
        if (same)
            same->targets = rstd::format("{}, {}", same->targets, label);
        else
            rows.items.push({ index, rstd::move(label) });
    }
    return ActiveRows::Ptr::make(rstd::move(rows));
}

auto position_label(const PlaylistDisplay &status) -> String {
    if (status.waiting || status.current_id.is_empty() || status.position >= status.count)
        return "—"_Str;
    return rstd::format("{} / {}", status.position + u32(1), status.count);
}

auto label(String text, cx::Modifier modifier, Color color = foreground,
           mat::TypographyRole role = mat::TypographyRole::LabelLarge) -> cx::Element {
    return mat::text({ .value = rstd::move(text),
                       .role = role,
                       .color = Some(color),
                       .modifier = rstd::move(modifier),
                       .max_lines = Some(vui::Index(1)),
                       .overflow = Some(vui::TextOverflow::Ellipsis),
                       .wrap = Some(vui::TextWrap::WordOrCharacter) });
}

[[vui::compose]]
auto artwork(const NowPlayingSnapshot::Ptr &playing, ref<str> current_id,
             ThumbnailStore *images, Size size, Scalar radius) -> cx::Element {
    auto face = icons::render(icons::wallpaper(), min(size.height, Scalar(22)), accent)
                    .align_x(Alignment::Center)
                    .align_y(Alignment::Center);
    if (const auto *item = playing->find(current_id); item && item->resolved)
        face = thumbnail(images, item->wallpaper->preview_request, rstd::move(face), vui::ImageFit::Cover, Some(Size(size)));
    return cx::stack({ .modifier = cx::Modifier {}.size(size).clip(radius).background(foreground.opacity(.12f)),
                       .hit_test_visible = false },
                     { rstd::move(face) });
}

[[vui::compose]]
auto island_button(String title, Scalar width, bool enabled, mat::ClickAction click, mat::ButtonSlot content) -> cx::Element {
    auto style = mat::button_style(mat::current_theme(), mat::ButtonVariant::Text);
    style.minimum_width = width;
    style.container_height = bar_height;
    style.minimum_interactive_size = bar_height;
    style.radius = bar_height / 2;
    style.content_padding = {};
    style.content = foreground;
    style.disabled_content = secondary.opacity(.5f);
    style.focus = accent;
    return mat::button({
        .label = rstd::move(title),
        .on_click = rstd::move(click),
        .enabled = enabled,
        .variant = mat::ButtonVariant::Text,
        .style = Some(style),
        .indication = { .focus = mat::ButtonFocusIndication::InsetRing },
        .content = rstd::move(content),
    });
}

[[vui::compose]]
auto transport(const PlaybackIslandInputs &inputs, bool ready, bool paused, bool busy) -> cx::Element {
    const bool available = ready && !busy;
    const bool can_pause = ready && !cx::read(inputs.status)->busy[1];
    const auto icon = [](mat::VectorIcon glyph) {
        return mat::button_icon_slot(glyph, { .size = Some(Scalar(22)), .fill = 1 });
    };
    return cx::row({
        island_button(tr::previous_wallpaper(), bar_height, available, [step = inputs.step] {
            step(-1);
        },
                      icon(icons::skip_previous())),
        island_button(paused ? tr::resume_all() : l10n::status::pause_all(), bar_height, can_pause, [toggle = inputs.toggle, paused] {
            toggle(StatusGlobalAction::Pause, !paused);
        },
                      icon(paused ? icons::play_arrow() : icons::pause())),
        island_button(tr::next_wallpaper(), bar_height, available, [step = inputs.step] {
            step(1);
        },
                      icon(icons::skip_next())),
    });
}

[[vui::compose]]
auto badge(const ActiveRows::Ptr &rows, const NowPlayingSnapshot::Ptr &playing, ThumbnailStore *images, bool show_text) -> cx::Element {
    const auto &status = rows->status(rows->items[usize(0)]);
    cx::Element image;
    if (rows->items.len() > usize(1)) {
        image = icons::render(icons::playlist_play(), artwork_size, accent);
    } else {
        image = cx::stack({ .modifier = cx::Modifier {}.size(ring_size, ring_size) }, [&](cx::StackScope &ring) {
            ring.add(artwork(playing, status.current_id.as_str(), images, { artwork_size, artwork_size }, artwork_size / 2)
                         .modifier(ring.align(Alignment::Center, Alignment::Center)));
            if (status.timed())
                ring.add(playback_progress(status.timing(), true, ring_size, accent));
        });
    }
    if (!show_text)
        return image;
    auto text = rows->items.len() == usize(1) ? position_label(status) : rstd::format("× {}", rows->playlists);
    return cx::row({ .gap = 6, .vertical = Some(Alignment::Center) },
                   { rstd::move(image), label(rstd::move(text), cx::Modifier {}.width(51)) });
}

[[vui::compose]]
auto playlist_row(const ActiveRows::Ptr &rows, usize index, Scalar width,
                  const NowPlayingSnapshot::Ptr &playing, ThumbnailStore *images) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto &row = rows->items[index];
    const auto &status = rows->status(row);
    const auto name = rows->snapshot->display_name(status);
    auto title = name.is_empty() ? l10n::playlists::untitled() : rstd::format("{}", name);
    String detail;
    if (!status.error.is_empty())
        detail = status.error.clone();
    else if (status.waiting)
        detail = l10n::playlists::waiting();
    else if (status.waiting_for_video_end)
        detail = tr::waiting_video_end();
    const auto mode = status.mode == PlaylistMode::Shuffle  ? l10n::playlist_edit::shuffle()
                      : status.mode == PlaylistMode::Random ? l10n::playlist_edit::random()
                                                            : l10n::playlist_edit::sequential();
    const auto glyph = status.mode == PlaylistMode::Sequential ? icons::repeat()
                       : status.mode == PlaylistMode::Random   ? icons::casino()
                                                               : icons::shuffle();
    auto mode_icon = icons::render(glyph, 18, secondary);
    auto description = vui::SemanticsProperties {};
    description.label = mode.clone();
    mode_icon = cx::with_semantics(rstd::move(mode_icon), rstd::move(description));
    const auto text_width = max(Scalar(12), width - 60 - 24 - 54 - 18 - 30);
    auto preview = cx::column({ .gap = 4 }, {
                                                artwork(playing, status.current_id.as_str(), images, { 60, 36 }, 7),
                                                status.timed() ? playback_progress(status.timing(), false, 60, accent) : cx::Element {},
                                            });
    const auto line = [&](String text, Color color, mat::TypographyRole role = mat::TypographyRole::BodySmall) {
        return label(rstd::move(text), cx::Modifier {}.size(text_width, theme.typography.get(role).line_height), color, role);
    };
    auto captions = cx::column({ .modifier = cx::Modifier {}.width(text_width), .gap = 2 }, {
                                                                                                line(rstd::move(title), foreground, mat::TypographyRole::LabelLarge),
                                                                                                line(row.targets.clone(), secondary),
                                                                                                detail.is_empty() ? cx::Element {} : line(rstd::move(detail), status.error.is_empty() ? accent : Color { 1, .7f, .7f, 1 }),
                                                                                            });
    return cx::row({ .modifier = cx::Modifier {}.size(width - 24, row_height),
                     .gap = 10,
                     .vertical = Some(Alignment::Center) },
                   { rstd::move(preview), rstd::move(captions), label(position_label(status), cx::Modifier {}.width(54), secondary), rstd::move(mode_icon) });
}

[[vui::compose]]
auto expanded_surface(const ActiveRows::Ptr &rows, const NowPlayingSnapshot::Ptr &playing,
                      const PlaybackIslandInputs &inputs, Size size, bool ready, bool paused, mat::ClickAction close) -> cx::Element {
    auto heading = rstd::format("{} · {}", l10n::playlists::title(), rows->playlists);
    const auto title_width = max(Scalar(10), size.width - 22 - 22 - 3 * 6 - 4 * bar_height);
    auto header = cx::row({ .modifier = cx::Modifier {}.size(size.width - 22, header_height),
                            .gap = 6,
                            .vertical = Some(Alignment::Center) },
                          {
                              icons::render(icons::playlist_play(), 22, accent),
                              label(rstd::move(heading), cx::Modifier {}.width(title_width)),
                              transport(inputs, ready, paused, rows->snapshot->playback_busy),
                              island_button(tr::collapse_playback(), bar_height, true, rstd::move(close), icons::slot(icons::expand_less())),
                          })
                      .align_x(Alignment::Center);
    Vec<cx::Element> list;
    for (usize index {}; index < rows->items.len(); index += usize(1))
        list.push(playlist_row(rows, index, size.width, playing, inputs.images)
                      .key(cx::Key { rows->status(rows->items[index]).display.to_primitive() }));
    auto body = cx::column({ .modifier = cx::Modifier {}.width(size.width),
                             .horizontal = Some(Alignment::Center) },
                           rstd::move(list));
    const auto height = size.height - header_height - 7;
    if (height < row_height * rows->items.len().to_primitive())
        body = cx::scroll_view(rstd::move(body), { .motion = { .enabled = true }, .viewport_layout = { .fit_width = true } })
                   .modifier(cx::Modifier {}.size(size.width, height));
    return cx::column({ .modifier = cx::Modifier {}.size(size).background(surface, 20) }, {
                                                                                              rstd::move(header),
                                                                                              mat::horizontal_divider({ .color = Some(foreground.opacity(.15f)) }),
                                                                                              rstd::move(body),
                                                                                          });
}

[[vui::compose]]
auto active_island(const PlaybackIslandInputs &inputs, const ActiveRows::Ptr &rows,
                   bool paused, bool ready, Scalar available, Size window) -> cx::Element {
    auto expanded = cx::state(false);
    auto retained = cx::state(false);
    const auto anchor = cx::node();
    const bool open = expanded.get();
    const bool mounted = retained.get();
    const bool below = available < 300;
    const bool covered = !below && (open || mounted);
    const auto &playing = cx::read(inputs.playing);
    const bool show_text = available >= full_width;
    const Scalar width = show_text ? full_width : compact_width;
    auto summary = badge(rows, playing, inputs.images, show_text);
    auto toggle = island_button(tr::playlist_status(), width - transport_width, true, [expanded, open] {
        (void)expanded.set(!open);
    },
                                mat::ButtonSlot { [summary = rstd::move(summary)](const mat::ButtonContentScope &) {
                                    return summary;
                                } });
    auto controls = cx::native(vui::LayoutKind::Row,
                               { .style = { .layout = { .horizontal = Alignment::Center, .vertical = Alignment::Center },
                                            .opacity = covered ? Scalar(0) : Scalar(1) } },
                               cx::elements({ rstd::move(toggle), transport(inputs, ready, paused, rows->snapshot->playback_busy) }));
    auto pill = cx::stack({ .modifier = cx::Modifier {}.size(width, bar_height).background(surface, bar_height / 2),
                            .reference = Some(cx::NodeRef(anchor)) },
                          { rstd::move(controls) });
    if (!open && !mounted)
        return cx::stack({ rstd::move(pill) });
    if (open && !mounted)
        cx::on_commit([retained](cx::CommittedContext &) {
            return retained.set(true);
        });
    auto close = mat::ClickAction { [expanded] {
        (void)expanded.set(false);
    } };
    const auto top = below ? cx::read(window_insets_local()).top : Scalar(0);
    const Size size { min(Scalar(348), below ? window.width - 12 : available),
                      min(min(Scalar(388), window.height - top - 12), header_height + 7 + row_height * rows->items.len().to_primitive()) };
    auto panel = expanded_surface(rows, playing, inputs, size, ready, paused, close);
    return cx::stack({ rstd::move(pill), playback_popup(rstd::move(panel), anchor, size, { width, bar_height }, top, open, retained, close) });
}
} // namespace

export inline constexpr Scalar playback_island_min_width = compact_width;

export [[vui::compose]]
auto playback_island(PlaybackIslandInputs inputs, Scalar available, Size window) -> cx::Element {
    if (available < transport_width)
        return {};
    const auto live = cx::snapshot(inputs.daemon);
    const auto &daemon = live.value();
    const auto &snapshot = cx::read(inputs.playlists);
    const bool ready = daemon.phase == DaemonPhase::Ready && snapshot->ready;
    if (available >= compact_width && snapshot->has_active_playlists()) {
        const auto rows = active_rows(snapshot);
        return active_island(inputs, rows, daemon.paused, ready, available, window);
    }
    return cx::stack({ .modifier = cx::Modifier {}.size(transport_width, bar_height).background(surface, bar_height / 2) },
                     [&](cx::StackScope &pill) {
                         pill.add(transport(inputs, ready, daemon.paused, snapshot->playback_busy)
                                      .modifier(pill.align(Alignment::Center, Alignment::Center)));
                     });
}
} // namespace waywallen::vui_ui
