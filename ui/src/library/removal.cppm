export module waywallen.vui_ui:library.removal;
import :l10n.library_selection;
import :library.model;
import :library.selection;
import :library.detail_feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct RemovalRequest {
    u64 detail {}, batch {};
    auto operator==(const RemovalRequest &) const -> bool = default;
};

namespace {
namespace tr = l10n::library_selection;

[[vui::compose]]
auto removal_dialog(RemovalCounts counts, String item, mat::ClickAction cancel, mat::ClickAction confirm)
    -> cx::Element {
    Vec<String> lines;
    if (!item.is_empty())
        lines.push(rstd::move(item));
    if (counts.trash != u32())
        lines.push(tr::trash_files(i64(counts.trash.to_primitive())));
    if (counts.downloads != u32())
        lines.push(tr::download_files(i64(counts.downloads.to_primitive())));
    if (counts.plugins != u32())
        lines.push(tr::plugin_files(i64(counts.plugins.to_primitive())));
    const auto title = tr::confirm_removal();
    return mat::alert_dialog({
        .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [cancel](vui::PopupCloseReason) {
            cancel();
        } },
        .options = { .escape = vui::EscapePolicy::RequestClose, .outside_press = vui::OutsidePressPolicy::RequestClose, .width = Some(vui::Scalar(380)) },
        .title = Some(mat::DialogSlot { [title = title.clone()](const mat::DialogContentStyle &) {
            return mat::text({ .value = title.clone() });
        } }),
        .content = Some(mat::DialogSlot { [lines = rstd::move(lines)](const mat::DialogContentStyle &style) {
            Vec<cx::Element> rows;
            for (const auto &line : lines)
                rows.push(mat::text({
                                        .value = line.clone(),
                                        .max_lines = Some(vui::Index(4)),
                                        .overflow = Some(vui::TextOverflow::Ellipsis),
                                        .wrap = Some(vui::TextWrap::WordOrCharacter),
                                    })
                              .align_x(vui::Alignment::Stretch));
            return cx::column({ .gap = 12 }, rstd::move(rows)).align_x(vui::Alignment::Stretch);
        } }),
        .dismiss_button = [cancel, label = tr::cancel()] {
            return mat::button({ .label = label.clone(), .on_click = cancel, .variant = mat::ButtonVariant::Text });
        },
        .confirm_button = [confirm, label = tr::confirm()] {
            return mat::button({ .label = label.clone(), .on_click = confirm, .variant = mat::ButtonVariant::Text });
        },
    });
}
}

export [[vui::compose]]
auto removal_host(cx::Element body, cx::State<RemovalRequest> request, bool ready,
                  DetailSnapshot::Ptr detail, cx::Action<void(WallpaperDetailOperation, ref<str>)> mutate,
                  vui::state::Value<LibrarySelectionSnapshot::Ptr> batch, cx::Action<void(u64)> remove_batch)
    -> cx::Element {
    Vec<cx::Element> overlays;
    const auto pending = request.get();
    const auto cancel = mat::ClickAction { [request] {
        (void)request.set(RemovalRequest {});
    } };
    if (ready && pending.detail != u64() && pending.detail == detail->selection &&
        detail->row && !detail->removing && (*detail->row)->removal != WallpaperRemoval::None) {
        const auto &row = **detail->row;
        RemovalCounts counts;
        counts.add(row.removal);
        overlays.push(removal_dialog(counts,
                                     row.removal == WallpaperRemoval::Trash ? row.resource.clone() : row.name.clone(),
                                     cancel,
                                     mat::ClickAction { [cancel, mutate, id = row.id.clone()] {
                                         cancel();
                                         mutate(WallpaperDetailOperation::Remove, id.as_str());
                                     } }));
    } else if (ready && pending.batch != u64()) {
        const auto &state = cx::read(batch);
        if (state && state->serial == pending.batch && state->ready && !state->busy) {
            overlays.push(removal_dialog(state->removals, String {}, cancel, mat::ClickAction { [cancel, remove_batch, serial = pending.batch] {
                                             cancel();
                                             remove_batch(serial);
                                         } }));
        }
    }
    if (pending != RemovalRequest {} && overlays.is_empty())
        cx::on_commit([request](cx::CommittedContext &) {
            return request.set(RemovalRequest {});
        });
    return cx::window_popup_host(rstd::move(body), rstd::move(overlays));
}
}
