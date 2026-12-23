export module waywallen.vui_ui:ui.sheet;
import rstd;
import vui.compose;

using rstd::sync::Arc;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
// The sheet still measures its content while sliding out. Keep the last visible snapshot until unmount.
export template <class T>
[[vui::compose]]
auto sheet_snapshot(const Arc<T> &current, bool open) -> Arc<T> {
    const auto saved = cx::remember_ref<Arc<T>>([&] {
        return current.clone();
    });
    const auto &previous = *cx::require(saved.get());
    if (!open)
        return previous.clone();
    if (!Arc<T>::ptr_eq(previous, current))
        cx::on_commit([saved, next = current.clone()](cx::CommittedContext &) mutable {
            *cx::require(saved.get()) = rstd::move(next);
        });
    return current.clone();
}
} // namespace waywallen::vui_ui
