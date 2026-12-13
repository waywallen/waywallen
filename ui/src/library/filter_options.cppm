export module waywallen.vui_ui:library.filter_options;
import :backend.renderer_plugins;
import :backend.transport;
import :library.detail_labels;
import :library.filter_rules;
import :l10n.filters;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui
{
export struct FilterLibraryOption {
    i64 id {};
    String name, tooltip;
};

export struct FilterEditorOptions {
    Vec<FilterLibraryOption> libraries;
    Vec<String> tags, wallpaper_types, content_ratings;
    Option<RendererPluginsSnapshot::Ptr> renderers;
    Option<WallpaperLabelInputs> labels;
};

export using FilterOptionsView = rstd::rc::Rc<const FilterEditorOptions>;

export struct FilterLabels {
    Option<WallpaperLabels> values;
    Option<RendererPluginsSnapshot::Ptr> renderers;

    l10n::filters::Messages messages;

    explicit FilterLabels(l10n::filters::Messages words) : messages(words) {}
    FilterLabels(SourceValueLabels::Ptr source, PluginTranslations::Ptr translations, String locale,
                 const FilterEditorOptions& options)
        : values(Some(WallpaperLabels { rstd::move(source), rstd::move(translations), rstd::move(locale) })),
          renderers(options.renderers.clone()), messages(l10n::filters::messages(values->locale.as_str())) {}

    auto value(ref<str> raw) const -> String {
        return values ? values->value(raw) : String::make(raw);
    }

    auto orientation(FilterOrientation value) const -> String {
        switch (value) {
        case FilterOrientation::Landscape: return messages.orientation_landscape();
        case FilterOrientation::Portrait: return messages.orientation_portrait();
        case FilterOrientation::Square: return messages.orientation_square();
        case FilterOrientation::Unknown: return messages.orientation_unknown();
        }
        rstd::unreachable();
    }

    auto type(ref<str> raw) const -> String {
        if (renderers && values) {
            auto translated =
                (*renderers)->type_label(raw, *values->translations, values->locale.as_str());
            if (translated.as_str() != raw) return translated;
        }
        if (raw == "image"_str) return messages.type_image();
        if (raw == "video"_str) return messages.type_video();
        if (raw == "scene"_str) return messages.type_scene();
        if (raw == "web"_str) return messages.type_web();
        return String::make(raw);
    }
};

export using FilterLabelsView = rstd::rc::Rc<const FilterLabels>;

export class FilterOptionsFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<FilterEditorOptions>>>;
    RuntimeHandle                        runtime_;
    vui::FrameWaker                      wake_;
    Inbox                                inbox_ { Inbox::make(None()) };
    Option<AbortOnDropHandle<void>>      task_;
    Option<RendererPluginsSnapshot::Ptr> renderer_plugins_;
    Option<WallpaperLabelInputs> labels_;
    FilterEditorOptions                  view_;
    u64                                  generation_ {};
    bool                                 dirty_ {};

    static auto fetch(coro<Reply> tags, coro<Reply> ratings, Inbox inbox, vui::FrameWaker wake)
        -> coro<void> {
        FilterEditorOptions loaded;
        if (auto reply = co_await rstd::move(tags); reply.is_ok())
            loaded.tags = rstd::move(reply->o_payload->as_tag_list()->f_tags);
        if (auto reply = co_await rstd::move(ratings); reply.is_ok())
            loaded.content_ratings =
                rstd::move(reply->o_payload->as_content_rating_list()->f_ratings);
        *inbox->lock().unwrap() = Some(rstd::move(loaded));
        (void)wake.request();
    }

    void upsert(const control::M_LibraryInstance& value) {
        FilterLibraryOption choice { value.f_id,
                                     value.f_name.is_empty() ? value.f_path.clone()
                                                             : value.f_name.clone(),
                                     rstd::format("{} · {}", value.f_path.as_str(),
                                                  value.f_plugin_name.as_str()) };
        for (auto& item : view_.libraries) {
            if (item.id != choice.id) continue;
            item = rstd::move(choice);
            return;
        }
        view_.libraries.push(rstd::move(choice));
    }

public:
    FilterOptionsFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void set_label_inputs(WallpaperLabelInputs labels) {
        labels_ = Some(rstd::move(labels));
        dirty_ = true;
    }

    void activate(u64 generation, bool offline) {
        if (generation_ == generation && ! offline) return;
        generation_       = generation;
        task_             = None();
        inbox_            = Inbox::make(None());
        renderer_plugins_ = None();
        view_             = {};
        dirty_            = true;
    }

    void use_renderer_plugins(RendererPluginsSnapshot::Ptr snapshot) {
        if (snapshot->generation != generation_) return;
        renderer_plugins_ = Some(rstd::move(snapshot));
        dirty_            = true;
    }

    void consume(const Vec<control::M_Event>& events) {
        for (const auto& event : events) {
            if (! event.o_payload) continue;
            const auto& payload = *event.o_payload;
            if (payload.is_library_snapshot()) {
                view_.libraries.clear();
                for (const auto& library : payload.as_library_snapshot()->f_libraries)
                    upsert(*library);
                dirty_ = true;
            } else if (payload.is_library_changed()) {
                const auto& library = payload.as_library_changed()->f_library;
                if (library) {
                    upsert(**library);
                    dirty_ = true;
                }
            } else if (payload.is_library_removed()) {
                const auto id = payload.as_library_removed()->f_id;
                for (usize i; i < view_.libraries.len(); ++i) {
                    if (view_.libraries[i].id != id) continue;
                    (void)view_.libraries.remove(i);
                    dirty_ = true;
                    break;
                }
            }
        }
    }

    void refresh(const ControlSession* session) {
        if (! session || task_) return;
        using Payload = control::M_Request::C_o_payload;
        control::M_Request tags, ratings;
        tags.o_payload    = Some(Payload::make_tag_list(Box<control::M_TagListRequest>::make()));
        ratings.o_payload = Some(
            Payload::make_content_rating_list(Box<control::M_ContentRatingListRequest>::make()));
        task_.insert(AbortOnDropHandle(runtime_.spawn(fetch(session->request(rstd::move(tags)),
                                                            session->request(rstd::move(ratings)),
                                                            inbox_.clone(),
                                                            wake_))));
    }

    auto drain() -> Option<FilterOptionsView> {
        if (auto result = inbox_->lock().unwrap()->take()) {
            view_.tags            = rstd::move(result->tags);
            view_.content_ratings = rstd::move(result->content_ratings);
            task_                 = None();
            dirty_                = true;
        }
        if (! rstd::exchange(dirty_, false)) return None();
        FilterEditorOptions snapshot;
        snapshot.tags = view_.tags.clone();
        if (labels_) snapshot.labels = Some(WallpaperLabelInputs(*labels_));
        if (renderer_plugins_ && (*renderer_plugins_)->phase == RendererPluginsPhase::Loaded) {
            snapshot.wallpaper_types = (*renderer_plugins_)->supported_types.clone();
            snapshot.renderers = renderer_plugins_.clone();
        }
        snapshot.content_ratings = view_.content_ratings.clone();
        for (const auto& item : view_.libraries) {
            bool duplicate = false;
            for (const auto& other : view_.libraries) {
                if (other.id != item.id && other.name.as_str() == item.name.as_str()) {
                    duplicate = true;
                    break;
                }
            }
            snapshot.libraries.push({ item.id,
                                      duplicate
                                          ? rstd::format("{} (#{})", item.name.as_str(), item.id)
                                          : item.name.clone(), item.tooltip.clone() });
        }
        return Some(rstd::rc::make_rc<FilterEditorOptions>(rstd::move(snapshot)).to_const());
    }

    auto close() -> coro<void> {
        if (auto task = task_.take()) {
            task->abort();
            (void)co_await rstd::move(*task);
        }
    }
};
} // namespace waywallen::vui_ui
