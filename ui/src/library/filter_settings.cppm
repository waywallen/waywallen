export module waywallen.vui_ui:library.filter_settings;
import :backend.transport;
import :library.filter_rules;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
namespace {
template <class T>
bool same(const Vec<T> &left, const Vec<T> &right) {
    if (left.len() != right.len())
        return false;
    for (usize i; i < left.len(); ++i) {
        if constexpr (rstd::mtp::same_as<T, String>) {
            if (left[i].as_str() != right[i].as_str())
                return false;
        } else if (left[i] != right[i]) {
            return false;
        }
    }
    return true;
}

auto read_request() -> control::M_Request {
    control::M_Request request;
    request.o_payload = Some(control::M_Request::C_o_payload::make_settings_get(
        Box<control::M_SettingsGetRequest>::make()));
    return request;
}

auto orientation_exclusions(const Vec<i32> &skipped) -> Box<control::M_WallpaperOrientationExclusions> {
    auto wire = Box<control::M_WallpaperOrientationExclusions>::make();
    wire->f_values = skipped.clone();
    return wire;
}
} // namespace

export enum class BrowserSortKey {
    Name,
    Size,
    LastModified
};

export struct BrowserSort {
    BrowserSortKey key { BrowserSortKey::Name };
    bool ascending { true };

    bool operator==(const BrowserSort &) const = default;
};

export enum class QuickFilter { Type,
                                Tags,
                                ContentRating };
export enum class BrowserVisibility { NotHidden,
                                      HiddenOnly,
                                      All };

export struct BrowserFilterSnapshot {
    using Ptr = Arc<BrowserFilterSnapshot>;

    FilterRules rules;
    bool loaded {};
    bool loading {};
    bool saving {};
    String error;

    auto primary_sort() const -> Option<BrowserSort> {
        if (!loaded)
            return None();
        return sorts_.is_empty() ? Some(BrowserSort {}) : sorts_[usize()].decode();
    }

    auto has_other_filters() const -> bool {
        return !rules.rules().is_empty() || !skip_types_.is_empty() || !skip_orientations_.is_empty() ||
               !tags_.is_empty() || !skip_ratings_.is_empty() || hidden_filter_ != i32();
    }

    auto hidden_libraries() const -> slice<i64> { return hidden_libraries_.as_slice(); }

    auto quick_values(QuickFilter field) const -> slice<String> { return quick_list(field).as_slice(); }

    auto shows_orientation(FilterOrientation value) const -> bool {
        const auto code = orientation_code(value);
        for (auto skipped : skip_orientations_)
            if (skipped == code)
                return false;
        return true;
    }

    auto visibility() const -> BrowserVisibility {
        switch (hidden_filter_.to_primitive()) {
        case 1:
            return BrowserVisibility::HiddenOnly;
        case 2:
            return BrowserVisibility::All;
        default:
            return BrowserVisibility::NotHidden;
        }
    }

    auto library_is_hidden(i64 id) const -> bool {
        for (auto hidden : hidden_libraries_.as_slice())
            if (hidden == id)
                return true;
        return false;
    }

    auto matches_query(const BrowserFilterSnapshot &other) const -> bool {
        return loaded == other.loaded && rules == other.rules && same(sorts_, other.sorts_) &&
               same(skip_types_, other.skip_types_) && same(tags_, other.tags_) &&
               same(skip_orientations_, other.skip_orientations_) &&
               same(skip_ratings_, other.skip_ratings_) &&
               same(hidden_libraries_, other.hidden_libraries_) &&
               has_library_visibility_ == other.has_library_visibility_ &&
               hidden_filter_ == other.hidden_filter_;
    }

    auto populate(control::M_WallpaperListRequest &request) const -> bool {
        if (!loaded)
            return false;
        auto wire = rules.encode();
        if (wire.is_err())
            return false;
        request.f_filters = rstd::move(wire->filters);
        request.f_filter_logics = rstd::move(wire->logics);
        request.f_sorts.clear();
        if (sorts_.is_empty()) {
            request.f_sorts.push(WireSort::encode({}).to_wire());
        } else {
            for (const auto &sort : sorts_)
                request.f_sorts.push(sort.to_wire());
        }
        request.f_skip_types = skip_types_.clone();
        request.f_orientation_exclusions = Some(orientation_exclusions(skip_orientations_));
        request.f_filter_tags = tags_.clone();
        request.f_skip_content_ratings = skip_ratings_.clone();
        request.f_hidden_filter = hidden_filter_;
        request.f_library_visibility = None();
        if (has_library_visibility_) {
            auto visibility = Box<control::M_WallpaperLibraryVisibility>::make();
            visibility->f_hidden_library_ids = hidden_libraries_.clone();
            request.f_library_visibility = Some(rstd::move(visibility));
        }
        return true;
    }

  private:
    struct WireSort {
        using Key = control::E_WallpaperSortKey;
        using Direction = control::E_SortDirection;

        i32 key;
        i32 direction;

        bool operator==(const WireSort &) const = default;

        static auto encode(BrowserSort sort) -> WireSort {
            auto key = Key::v_WALLPAPER_SORT_KEY_NAME;
            switch (sort.key) {
            case BrowserSortKey::Name:
                break;
            case BrowserSortKey::Size:
                key = Key::v_WALLPAPER_SORT_KEY_SIZE;
                break;
            case BrowserSortKey::LastModified:
                key = Key::v_WALLPAPER_SORT_KEY_LAST_MODIFIED;
                break;
            }
            const auto direction =
                sort.ascending ? Direction::v_SORT_DIRECTION_ASC : Direction::v_SORT_DIRECTION_DESC;
            return { i32(static_cast<int>(key)), i32(static_cast<int>(direction)) };
        }

        auto decode() const -> Option<BrowserSort> {
            BrowserSort sort;
            switch (static_cast<Key>(key.to_primitive())) {
            case Key::v_WALLPAPER_SORT_KEY_NAME:
                sort.key = BrowserSortKey::Name;
                break;
            case Key::v_WALLPAPER_SORT_KEY_SIZE:
                sort.key = BrowserSortKey::Size;
                break;
            case Key::v_WALLPAPER_SORT_KEY_LAST_MODIFIED:
                sort.key = BrowserSortKey::LastModified;
                break;
            default:
                return None();
            }
            switch (static_cast<Direction>(direction.to_primitive())) {
            case Direction::v_SORT_DIRECTION_UNSPECIFIED:
            case Direction::v_SORT_DIRECTION_ASC:
                sort.ascending = true;
                break;
            case Direction::v_SORT_DIRECTION_DESC:
                sort.ascending = false;
                break;
            default:
                return None();
            }
            return Some(BrowserSort(sort));
        }

        auto to_wire() const -> Box<control::M_WallpaperSortRule> {
            auto rule = Box<control::M_WallpaperSortRule>::make();
            rule->f_key = key;
            rule->f_direction = direction;
            return rule;
        }
    };

    Vec<WireSort> sorts_;
    Vec<String> skip_types_;
    Vec<i32> skip_orientations_;
    Vec<String> tags_;
    Vec<String> skip_ratings_;
    Vec<i64> hidden_libraries_;
    i32 hidden_filter_ {};
    bool has_library_visibility_ {};

    friend class FilterSettings;

    auto quick_list(QuickFilter field) const -> const Vec<String> & {
        switch (field) {
        case QuickFilter::Type:
            return skip_types_;
        case QuickFilter::Tags:
            return tags_;
        case QuickFilter::ContentRating:
            return skip_ratings_;
        }
        rstd::unreachable();
    }

    auto ingest(const control::M_GlobalSettings &global) -> Result<empty, String> {
        auto decoded =
            FilterRules::decode(global.f_wallpaper_filters, global.f_wallpaper_filter_logics);
        if (decoded.is_err())
            return Err(rstd::move(decoded).unwrap_err());
        rules = rstd::move(decoded).unwrap();
        sorts_.clear();
        for (const auto &sort : global.f_wallpaper_sorts)
            sorts_.push(WireSort { sort->f_key, sort->f_direction });
        skip_types_ = global.f_wallpaper_skip_types.clone();
        skip_orientations_ = global.f_wallpaper_orientation_exclusions
                                 ? (*global.f_wallpaper_orientation_exclusions)->f_values.clone()
                                 : Vec<i32> {};
        tags_ = global.f_wallpaper_filter_tags.clone();
        skip_ratings_ = global.f_wallpaper_skip_content_ratings.clone();
        hidden_filter_ = global.f_wallpaper_hidden_filter;
        has_library_visibility_ = global.f_wallpaper_library_visibility.is_some();
        hidden_libraries_ =
            has_library_visibility_
                ? (*global.f_wallpaper_library_visibility)->f_hidden_library_ids.clone()
                : Vec<i64> {};
        return Ok(empty {});
    }

    auto copy() const -> BrowserFilterSnapshot {
        BrowserFilterSnapshot out;
        out.rules = rules.clone();
        out.loaded = loaded;
        out.loading = loading;
        out.saving = saving;
        out.error = error.clone();
        out.sorts_ = sorts_.clone();
        out.skip_types_ = skip_types_.clone();
        out.skip_orientations_ = skip_orientations_.clone();
        out.tags_ = tags_.clone();
        out.skip_ratings_ = skip_ratings_.clone();
        out.hidden_libraries_ = hidden_libraries_.clone();
        out.hidden_filter_ = hidden_filter_;
        out.has_library_visibility_ = has_library_visibility_;
        return out;
    }
};

export class FilterSettings {
    enum class Operation {
        Load,
        Prepare,
        Write,
        Confirm
    };

    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    using WireSort = BrowserFilterSnapshot::WireSort;

    enum class Edit {
        Filters,
        Sort,
        LibraryVisibility,
        QuickList,
        Orientations,
        Visibility
    };

    struct FilterEdit {
        FilterRules expected, replacement;
        FilterWire wire;
    };

    struct SortEdit {
        Vec<WireSort> expected;
        WireSort replacement;
    };

    struct LibraryVisibilityEdit {
        i64 id;
        bool hidden;
    };

    struct QuickListEdit {
        QuickFilter field;
        Vec<String> expected, replacement;
    };

    struct OrientationEdit {
        Vec<i32> expected, replacement;
    };

    struct VisibilityEdit {
        i32 expected, replacement;
    };

    using Mutation = rstd::Choice<rstd::choice_case<Edit::Filters, FilterEdit>,
                                  rstd::choice_case<Edit::Sort, SortEdit>,
                                  rstd::choice_case<Edit::LibraryVisibility, LibraryVisibilityEdit>,
                                  rstd::choice_case<Edit::QuickList, QuickListEdit>,
                                  rstd::choice_case<Edit::Orientations, OrientationEdit>,
                                  rstd::choice_case<Edit::Visibility, VisibilityEdit>>;

    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
        Operation operation;
        u64 event_count;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    u64 event_count_ {};
    Option<Pending> pending_;
    BrowserFilterSnapshot view_;
    Option<Mutation> mutation_;
    String write_error_;
    bool dirty_ { true };
    bool closed_ {};

    static auto send(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void start(Operation operation, control::M_Request request) {
        auto inbox = Inbox::make(None());
        auto task =
            runtime_.spawn(send(session_->request(rstd::move(request)), inbox.clone(), wake_));
        pending_.insert(Pending {
            rstd::move(inbox),
            AbortOnDropHandle(rstd::move(task)),
            operation,
            event_count_ });
        dirty_ = true;
        (void)wake_.request();
    }

    void finish(String error) {
        view_.loading = false;
        view_.saving = false;
        view_.error = rstd::move(error);
        mutation_ = None();
        write_error_ = {};
        dirty_ = true;
    }

    auto accept(const control::M_GlobalSettings &global) -> bool {
        auto decoded = view_.ingest(global);
        if (decoded.is_err()) {
            view_.loaded = false;
            view_.error = rstd::move(decoded).unwrap_err();
            dirty_ = true;
            return false;
        }
        view_.loaded = true;
        dirty_ = true;
        return true;
    }

    void prepare_write(control::M_SettingsGetResponse &latest, bool changed) {
        if (changed) {
            finish("Settings changed while preparing this save. Try again."_Str);
            return;
        }
        if (!latest.f_global || !accept(**latest.f_global)) {
            finish("Could not read the current settings. No changes were sent."_Str);
            return;
        }
        auto &global = **latest.f_global;
        if (mutation_->is<Edit::Sort>()) {
            const auto &edit = mutation_->as<Edit::Sort>();
            if (!same(view_.sorts_, edit.expected)) {
                finish("The sort order changed in another window. Try again."_Str);
                return;
            }
            global.f_wallpaper_sorts.clear();
            global.f_wallpaper_sorts.push(edit.replacement.to_wire());
        } else if (mutation_->is<Edit::LibraryVisibility>()) {
            const auto &edit = mutation_->as<Edit::LibraryVisibility>();
            if (view_.library_is_hidden(edit.id) == edit.hidden) {
                finish({});
                return;
            }
            auto visibility = Box<control::M_WallpaperLibraryVisibility>::make();
            for (auto id : view_.hidden_libraries())
                if (id != edit.id)
                    visibility->f_hidden_library_ids.push(i64(id));
            if (edit.hidden)
                visibility->f_hidden_library_ids.push(i64(edit.id));
            global.f_wallpaper_library_visibility = Some(rstd::move(visibility));
        } else if (mutation_->is<Edit::QuickList>()) {
            const auto &edit = mutation_->as<Edit::QuickList>();
            if (!same(view_.quick_list(edit.field), edit.expected)) {
                finish("Quick filters changed in another window. Review them before trying again."_Str);
                return;
            }
            switch (edit.field) {
            case QuickFilter::Type:
                global.f_wallpaper_skip_types = edit.replacement.clone();
                break;
            case QuickFilter::Tags:
                global.f_wallpaper_filter_tags = edit.replacement.clone();
                break;
            case QuickFilter::ContentRating:
                global.f_wallpaper_skip_content_ratings = edit.replacement.clone();
                break;
            }
        } else if (mutation_->is<Edit::Orientations>()) {
            const auto &edit = mutation_->as<Edit::Orientations>();
            if (!same(view_.skip_orientations_, edit.expected)) {
                finish("Quick filters changed in another window. Review them before trying again."_Str);
                return;
            }
            global.f_wallpaper_orientation_exclusions = Some(orientation_exclusions(edit.replacement));
        } else if (mutation_->is<Edit::Visibility>()) {
            const auto &edit = mutation_->as<Edit::Visibility>();
            if (view_.hidden_filter_ != edit.expected) {
                finish("Visibility changed in another window. Review it before trying again."_Str);
                return;
            }
            global.f_wallpaper_hidden_filter = edit.replacement;
        } else {
            auto &edit = mutation_->as<Edit::Filters>();
            if (!(view_.rules == edit.expected)) {
                finish("Filters changed in another window. Reopen them before saving."_Str);
                return;
            }
            global.f_wallpaper_filters = rstd::move(edit.wire.filters);
            global.f_wallpaper_filter_logics = rstd::move(edit.wire.logics);
        }
        auto replacement = Box<control::M_SettingsSetRequest>::make();
        replacement->f_global = rstd::move(latest.f_global);
        replacement->f_plugins = rstd::move(latest.f_plugins);
        control::M_Request request;
        request.o_payload =
            Some(control::M_Request::C_o_payload::make_settings_set(rstd::move(replacement)));
        start(Operation::Write, rstd::move(request));
    }

    void begin_mutation(Mutation mutation) {
        mutation_.insert(rstd::move(mutation));
        view_.saving = true;
        view_.error = {};
        start(Operation::Prepare, read_request());
    }

    auto mutation_confirmed() const -> bool {
        if (mutation_->is<Edit::Sort>()) {
            return view_.sorts_.len() == usize(1) &&
                   view_.sorts_[usize()] == mutation_->as<Edit::Sort>().replacement;
        }
        if (mutation_->is<Edit::LibraryVisibility>()) {
            const auto &edit = mutation_->as<Edit::LibraryVisibility>();
            return view_.library_is_hidden(edit.id) == edit.hidden;
        }
        if (mutation_->is<Edit::QuickList>()) {
            const auto &edit = mutation_->as<Edit::QuickList>();
            return same(view_.quick_list(edit.field), edit.replacement);
        }
        if (mutation_->is<Edit::Orientations>())
            return same(view_.skip_orientations_, mutation_->as<Edit::Orientations>().replacement);
        if (mutation_->is<Edit::Visibility>())
            return view_.hidden_filter_ == mutation_->as<Edit::Visibility>().replacement;
        return view_.rules == mutation_->as<Edit::Filters>().replacement;
    }

    void complete(Operation operation, u64 read_event_count, Reply reply) {
        const bool changed = event_count_ != read_event_count;
        if (operation == Operation::Write) {
            if (reply.is_err()) {
                const auto kind = reply.unwrap_err().kind;
                write_error_ =
                    kind == ControlErrorKind::Rejected
                        ? "Waywallen reported an error while saving the wallpaper settings."_Str
                        : "Waywallen did not confirm the wallpaper settings changes."_Str;
            }
            // Some daemon errors are reported after settings were persisted.
            start(Operation::Confirm, read_request());
            return;
        }
        if (reply.is_err()) {
            if (operation == Operation::Confirm) {
                finish("Could not verify the saved settings. Refresh before trying again."_Str);
            } else if (operation == Operation::Prepare) {
                finish("Could not read the current settings. No changes were sent."_Str);
            } else {
                finish("Could not load the wallpaper settings."_Str);
            }
            return;
        }
        auto &latest = *reply->o_payload->as_settings_get();
        if (operation == Operation::Prepare) {
            prepare_write(latest, changed);
            return;
        }
        if (!changed) {
            if (!latest.f_global) {
                finish("Waywallen did not return the global settings."_Str);
                return;
            }
            if (!accept(**latest.f_global)) {
                finish(view_.error.clone());
                return;
            }
        }
        if (operation == Operation::Confirm) {
            if (!view_.loaded) {
                finish("Could not verify the saved settings."_Str);
                return;
            }
            if (!mutation_confirmed() && write_error_.is_empty()) {
                finish("The saved settings changed. Review them before trying again."_Str);
                return;
            }
        }
        finish(rstd::move(write_error_));
    }

  public:
    FilterSettings(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        if (auto retired = pending_.take())
            retired->task.abort();
        session_ = session;
        generation_ = generation;
        event_count_ = {};
        view_ = {};
        finish({});
        if (session_)
            refresh();
    }

    void consume(const Vec<control::M_Event> &events) {
        if (closed_ || !session_)
            return;
        for (const auto &event : events) {
            if (!event.o_payload || !event.o_payload->is_settings_changed())
                continue;
            const auto &state = *event.o_payload->as_settings_changed();
            if (!state.f_global)
                continue;
            ++event_count_;
            const bool had_settings = view_.loaded;
            if (accept(**state.f_global) && !view_.saving && !had_settings)
                view_.error = {};
        }
    }

    void apply(FilterRules rules) {
        if (closed_ || !session_ || pending_ || !view_.loaded)
            return;
        if (rules == view_.rules) {
            finish({});
            (void)wake_.request();
            return;
        }
        auto wire = rules.encode();
        if (wire.is_err()) {
            finish(rstd::move(wire).unwrap_err());
            (void)wake_.request();
            return;
        }
        begin_mutation(Mutation::with<Edit::Filters>(FilterEdit {
            view_.rules.clone(),
            rstd::move(rules),
            rstd::move(wire).unwrap() }));
    }

    void apply_sort(BrowserSort sort) {
        if (closed_ || !session_ || pending_ || !view_.loaded)
            return;
        const auto wire = WireSort::encode(sort);
        if ((view_.sorts_.is_empty() && sort == BrowserSort {}) ||
            (view_.sorts_.len() == usize(1) && view_.sorts_[usize()] == wire)) {
            finish({});
            (void)wake_.request();
            return;
        }
        begin_mutation(Mutation::with<Edit::Sort>(SortEdit { view_.sorts_.clone(), wire }));
    }

    void toggle_library_hidden(i64 id) {
        if (closed_ || !session_ || pending_ || !view_.loaded || id <= i64())
            return;
        begin_mutation(Mutation::with<Edit::LibraryVisibility>(
            LibraryVisibilityEdit { id, !view_.library_is_hidden(id) }));
    }

    void set_quick_list(QuickFilter field, Vec<String> selection) {
        if (closed_ || !session_ || pending_ || !view_.loaded)
            return;
        const auto &saved = view_.quick_list(field);
        if (!same(saved, selection))
            begin_mutation(Mutation::with<Edit::QuickList>(QuickListEdit {
                field,
                saved.clone(),
                rstd::move(selection) }));
    }

    void toggle_quick_skip(QuickFilter field, ref<str> value) {
        if (field == QuickFilter::Tags || value.is_empty())
            return;
        auto selection = view_.quick_list(field).clone();
        const auto count = selection.len();
        selection.retain([value](const String &item) {
            return item.as_str() != value;
        });
        if (selection.len() == count)
            selection.push(String::make(value));
        set_quick_list(field, rstd::move(selection));
    }

    void toggle_orientation(FilterOrientation value) {
        if (closed_ || !session_ || pending_ || !view_.loaded)
            return;
        auto skipped = view_.skip_orientations_.clone();
        if (view_.shows_orientation(value))
            skipped.push(orientation_code(value));
        else
            skipped.retain([code = orientation_code(value)](i32 item) {
                return item != code;
            });
        begin_mutation(Mutation::with<Edit::Orientations>(
            OrientationEdit { view_.skip_orientations_.clone(), rstd::move(skipped) }));
    }

    void set_visibility(BrowserVisibility visibility) {
        if (closed_ || !session_ || pending_ || !view_.loaded)
            return;
        const auto value = i32(static_cast<int>(visibility));
        if (value != view_.hidden_filter_)
            begin_mutation(Mutation::with<Edit::Visibility>(
                VisibilityEdit { view_.hidden_filter_, value }));
    }

    void refresh() {
        if (closed_ || !session_ || pending_)
            return;
        view_.loading = true;
        view_.error = {};
        start(Operation::Load, read_request());
    }

    auto drain() -> Option<BrowserFilterSnapshot::Ptr> {
        if (closed_)
            return None();
        if (pending_) {
            auto reply = pending_->inbox->lock().unwrap()->take();
            if (reply) {
                auto operation = pending_->operation;
                auto event_count = pending_->event_count;
                pending_ = None();
                complete(operation, event_count, rstd::move(reply).unwrap());
            }
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        return Some(BrowserFilterSnapshot::Ptr::make(view_.copy()));
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        if (auto pending = pending_.take()) {
            pending->task.abort();
            (void)co_await rstd::move(pending->task);
        }
    }
};
} // namespace waywallen::vui_ui
