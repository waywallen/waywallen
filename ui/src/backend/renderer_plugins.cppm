export module waywallen.vui_ui:backend.renderer_plugins;
import :backend.plugin_translation;
import :backend.transport;
import :plugins.setting_schema;
import liunicode;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::collections::HashMap;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace {
using waywallen::vui_ui::control::M_RendererPluginInfo;

struct OrderedRenderer {
    const M_RendererPluginInfo *info;
    Vec<unsigned> name;
    Vec<unsigned> folded_name;
};

auto keyed_renderer(const M_RendererPluginInfo &info) -> OrderedRenderer {
    OrderedRenderer result { .info = &info };
    for (const auto ch : info.f_name.as_str()->chars()) {
        const auto cp = static_cast<unsigned>(ch.to_primitive());
        // Keep QString's UTF-16 ordering and simple, non-expanding case comparison.
        if (cp <= 0xffffu) {
            result.name.push(unsigned(cp));
        } else {
            const auto high = 0xd800u + ((cp - 0x10000u) >> 10);
            result.name.push(unsigned(high));
            result.name.push(0xdc00u + ((cp - 0x10000u) & 0x3ffu));
            result.folded_name.push(unsigned(high));
        }
        result.folded_name.push(liunicode::simple_case_fold(cp));
    }
    return result;
}

auto compare_names(slice<unsigned> a, slice<unsigned> b) -> strong_ordering {
    for (usize i; i < a.len() && i < b.len(); ++i) {
        const auto order = a[i] <=> b[i];
        if (order != strong_ordering::equal)
            return order;
    }
    return a.len() <=> b.len();
}
} // namespace

export namespace waywallen::vui_ui {
enum class RendererPluginsPhase {
    Unknown,
    Loading,
    Loaded,
    Failed
};

struct RendererPluginCandidate {
    String name;
    u32 priority;
};

struct RendererPluginComponent {
    String name, version;
    Vec<String> types;
    Option<RendererSettingSchema::Ptr> settings;
};
} // namespace waywallen::vui_ui

namespace {
using waywallen::vui_ui::RendererPluginCandidate;

// The old QML detail sorts a fresh dense JS Array by priority. QV4's partition
// permutes ties, so the initial name order alone does not define the result.
void order_like_detail(Vec<RendererPluginCandidate> &choices) {
    const auto rows = choices.as_mut_slice().as_mut_ref();
    const auto higher = [&](usize a, usize b) {
        return rows[a].priority > rows[b].priority;
    };
    const auto swap = [&](usize a, usize b) {
        rstd::slice_::swap(rows, a, b);
    };
    auto sort_range = [&](auto &&sort, usize first, usize stop, unsigned budget) -> void {
        constexpr usize one(1), two(2), three(3);
        while (stop - first > one) {
            if (budget == 0) {
                rstd::slice_::sort_by(rows.subslice(first, stop - first),
                                      [](const auto &a, const auto &b) {
                                          return b.priority <=> a.priority;
                                      });
                return;
            }
            --budget;
            const auto size = stop - first;
            const auto last = stop - one;
            if (higher(last, first))
                swap(first, last);
            if (size == two)
                return;

            const auto middle = first + size / two;
            if (higher(middle, first))
                swap(first, middle);
            if (higher(last, middle))
                swap(middle, last);
            if (size == three)
                return;

            swap(middle, last);
            auto left = first;
            auto right = last - one;
            while (left != right) {
                if (higher(left, last)) {
                    ++left;
                } else if (higher(last, right)) {
                    --right;
                } else {
                    swap(left, right);
                    if (right - left == one) {
                        ++left;
                        break;
                    }
                    ++left;
                    --right;
                }
            }
            if (higher(left, last))
                ++left;
            swap(left, last);

            const auto right_first = left + one;
            if (left - first < stop - right_first) {
                sort(sort, first, left, budget);
                first = right_first;
            } else {
                sort(sort, right_first, stop, budget);
                stop = left;
            }
        }
    };
    // Protect the UI from pathological quicksort input at very large registry sizes.
    sort_range(sort_range, usize(), rows.len(), 64);
}
} // namespace

export namespace waywallen::vui_ui {
class RendererPluginsSnapshot {
    HashMap<String, Vec<RendererPluginCandidate>> by_type_ =
        HashMap<String, Vec<RendererPluginCandidate>>::make();
    HashMap<String, PluginText> type_labels_ = HashMap<String, PluginText>::make();

  public:
    using Ptr = Arc<RendererPluginsSnapshot>;
    RendererPluginsPhase phase { RendererPluginsPhase::Unknown };
    u64 generation {};
    String error;
    Vec<String> supported_types;
    Vec<RendererPluginComponent> components;

    auto type_label(ref<str> type, const PluginTranslations &translations, ref<str> locale) const
        -> String {
        if (auto label = type_labels_.get(type)) {
            auto text = translations.translate(**label, locale);
            if (!text.is_empty())
                return text;
        }
        return String::make(type);
    }

    auto candidates(ref<str> wp_type) const -> slice<RendererPluginCandidate> {
        if (auto choices = by_type_.get(wp_type))
            return (*choices)->as_slice();
        return {};
    }

    auto component_settings(ref<str> name) const -> Option<RendererSettingSchema::Ptr> {
        for (const auto &component : components)
            if (component.name.as_str() == name)
                return component.settings.clone();
        return None();
    }

    auto find(ref<str> wp_type, ref<str> name) const -> const RendererPluginCandidate * {
        for (const auto &renderer : candidates(wp_type))
            if (renderer.name.as_str() == name)
                return rstd::addressof(renderer);
        return nullptr;
    }

    static auto from_response(control::M_RendererPluginListResponse response, u64 generation)
        -> Ptr {
        RendererPluginsSnapshot snapshot;
        snapshot.phase = RendererPluginsPhase::Loaded;
        snapshot.generation = generation;
        snapshot.supported_types = rstd::move(response.f_supported_types);
        for (auto &info : response.f_type_labels) {
            if (info->f_type.is_empty())
                continue;
            auto &wire = info->f_label_text;
            auto label = wire && !(*wire)->f_plugin_id.is_empty() && !(*wire)->f_msgid.is_empty()
                             ? read_plugin_text(wire, info->f_label.as_str())
                             : PluginText { .literal = rstd::move(info->f_label) };
            (void)snapshot.type_labels_.insert(rstd::move(info->f_type), rstd::move(label));
        }
        Vec<OrderedRenderer> renderers;
        for (const auto &renderer : response.f_renderers)
            renderers.push(keyed_renderer(*renderer));
        rstd::slice_::sort_by(
            renderers.as_mut_slice().as_mut_ref(),
            [](const auto &left, const auto &right) {
                const auto folded =
                    compare_names(left.folded_name.as_slice(), right.folded_name.as_slice());
                if (folded != strong_ordering::equal)
                    return folded;
                return compare_names(left.name.as_slice(), right.name.as_slice());
            });
        for (const auto &ordered : renderers) {
            const auto *renderer = ordered.info;
            if (renderer->f_name.is_empty())
                continue;
            auto settings = project_renderer_setting_schema(*renderer);
            snapshot.components.push({ .name = renderer->f_name.clone(),
                                       .version = renderer->f_version.clone(),
                                       .types = renderer->f_types.clone(),
                                       .settings = settings->groups.is_empty()
                                                       ? None<RendererSettingSchema::Ptr>()
                                                       : Some(rstd::move(settings)) });
            for (const auto &type : renderer->f_types) {
                if (type.is_empty() || snapshot.find(type.as_str(), renderer->f_name.as_str()))
                    continue;
                if (auto row = snapshot.by_type_.get_mut(type)) {
                    (*row)->push({ renderer->f_name.clone(), renderer->f_priority });
                } else {
                    Vec<RendererPluginCandidate> choices;
                    choices.push({ renderer->f_name.clone(), renderer->f_priority });
                    (void)snapshot.by_type_.insert(type.clone(), rstd::move(choices));
                }
            }
        }
        for (auto choices : snapshot.by_type_.values_mut())
            order_like_detail(*choices);
        return Ptr::make(rstd::move(snapshot));
    }
};

class RendererPluginsFeed {
    using Snapshot = RendererPluginsSnapshot;
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Snapshot::Ptr>>>;
    struct Active {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    RendererPluginsPhase phase_ { RendererPluginsPhase::Unknown };
    Option<Active> active_;
    Option<Snapshot::Ptr> published_;
    bool needs_refresh_ {};
    bool closed_ {};

    static auto new_snapshot(RendererPluginsPhase phase, u64 generation, String error = {})
        -> Snapshot::Ptr {
        Snapshot view;
        view.phase = phase;
        view.generation = generation;
        view.error = rstd::move(error);
        return Snapshot::Ptr::make(rstd::move(view));
    }

    static auto fetch(coro<Reply> request, u64 generation, Inbox inbox, vui::FrameWaker wake)
        -> coro<void> {
        auto reply = co_await rstd::move(request);
        Snapshot::Ptr view = [&] {
            if (reply.is_err())
                return new_snapshot(RendererPluginsPhase::Failed,
                                    generation,
                                    rstd::move(reply).unwrap_err().message);
            if (!reply->o_payload || !reply->o_payload->is_renderer_plugin_list())
                return new_snapshot(RendererPluginsPhase::Failed,
                                    generation,
                                    "Unexpected renderer plugin reply"_Str);
            return Snapshot::from_response(rstd::move(*reply->o_payload->as_renderer_plugin_list()),
                                           generation);
        }();
        *inbox->lock().unwrap() = Some(rstd::move(view));
        (void)wake.request();
    }

    void publish(Snapshot::Ptr view) {
        phase_ = view->phase;
        published_ = Some(rstd::move(view));
    }

  public:
    RendererPluginsFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        session_ = session;
        generation_ = generation;
        active_ = None();
        needs_refresh_ = session_ != nullptr;
        publish(new_snapshot(needs_refresh_ ? RendererPluginsPhase::Loading
                                            : RendererPluginsPhase::Unknown,
                             generation_));
    }

    void event(const control::M_Event &event) {
        if (event.o_payload && event.o_payload->is_plugin_changed())
            refresh();
    }

    void refresh() {
        if (closed_ || !session_)
            return;
        if (rstd::exchange(needs_refresh_, true))
            return;
        if (phase_ != RendererPluginsPhase::Loading)
            publish(new_snapshot(RendererPluginsPhase::Loading, generation_));
        (void)wake_.request();
    }

    auto drain() -> Option<Snapshot::Ptr> {
        if (closed_)
            return None();
        if (active_) {
            auto result = active_->inbox->lock().unwrap()->take();
            if (result) {
                active_ = None();
                // An invalidation received during the query supersedes its result.
                if (!needs_refresh_)
                    publish(rstd::move(result).unwrap());
            }
        }
        if (session_ && needs_refresh_ && !active_) {
            needs_refresh_ = false;
            control::M_Request request;
            request.o_payload = Some(control::M_Request::C_o_payload::make_renderer_plugin_list(
                Box<control::M_RendererPluginListRequest>::make()));
            auto inbox = Inbox::make(None());
            auto task = runtime_.spawn(
                fetch(session_->request(rstd::move(request)), generation_, inbox.clone(), wake_));
            active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
        }
        return published_.take();
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        published_ = None();
        if (auto active = active_.take()) {
            active->task.abort();
            (void)co_await rstd::move(active->task);
        }
    }
};
} // namespace waywallen::vui_ui
