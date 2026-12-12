export module waywallen.vui_ui:images.thumbnails;
export import :images.thumbnail_http;
import :images.thumbnail_disk;
import :images.thumbnail_decode;
import :settings.network_cache_preferences;
import licrypto;
import ncrequest;
import rstd;
import vui.compose;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::RuntimeHandle;
using rstd::async::JoinHandle;
using rstd::async::coro;
using rstd::bytes::Bytes;
using rstd::rc::Rc;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;
using rstd::time::Duration;
using rstd::time::Instant;
namespace cx = vui::compose;

namespace waywallen::vui_ui
{
using rstd::alloc::SharedAllocator;

auto thumbnail_control_memory() -> SharedAllocator {
    return vui::image_allocator(vui::ImageMemoryKind::Control);
}

template<class T>
using ThumbnailVector = ::alloc::vec::Vec<T, SharedAllocator>;

template<class T>
auto thumbnail_vector() -> ThumbnailVector<T> { return ThumbnailVector<T>(thumbnail_control_memory()); }

constexpr vui::Serial default_retained_decode_bytes = 64 * 1024 * 1024;
constexpr vui::Serial maximum_retained_decode_bytes = 512 * 1024 * 1024;
constexpr usize decoder_working_memory_limit { (512 + 128) * 1024 * 1024 };
constexpr unsigned    worker_limit = 3;
constexpr usize       flight_limit { 4 };
constexpr unsigned    source_check_limit = 2;
constexpr unsigned    retained_open_source_limit = 8;
constexpr vui::Serial parked_body_byte_limit = 32 * 1024 * 1024;
constexpr usize       parked_body_count_limit { 4 };
constexpr usize       network_proof_limit { 2048 };
constexpr vui::Index  max_extent   = 512;

auto local_thumbnail_input(ref<str> value) -> ref<str> {
    if (value.len() <= usize(16 * 1024) && ! value.contains("\0"_str) &&
        (value.starts_with("/"_str) || value.starts_with("file://"_str)))
        return value;
    return {};
}

auto remote_thumbnail_input(ref<str> value) -> bool {
    return (value.starts_with("http://"_str) || value.starts_with("https://"_str)) &&
           thumbnail_http_url(value);
}

auto thumbnail_input(ref<str> value) -> ref<str> {
    return remote_thumbnail_input(value) ? value : local_thumbnail_input(value);
}

auto copy_headers(slice<ThumbnailHttpHeader> headers) -> Vec<ThumbnailHttpHeader> {
    Vec<ThumbnailHttpHeader> copy;
    for (const auto& header : headers) {
        auto current = header.clone();
        current.name.as_mut_str().make_ascii_lowercase();
        usize next;
        while (next < copy.len() && copy[next].name < current.name) ++next;
        copy.insert(next, rstd::move(current));
    }
    return copy;
}

auto same_headers(slice<ThumbnailHttpHeader> left, slice<ThumbnailHttpHeader> right) -> bool {
    if (left.len() != right.len()) return false;
    for (usize i; i < left.len(); ++i)
        if (left[i] != right[i]) return false;
    return true;
}

auto extent_bucket(vui::Scalar pixels) -> vui::Index {
    if (! vui::finite(pixels) || pixels <= 0) return 0;
    if (pixels <= 128) return 128;
    if (pixels <= 256) return 256;
    if (pixels <= 384) return 384;
    return max_extent;
}

export struct ThumbnailRequest {
    String     preview;
    String     fallback;
    vui::Index extent;
    Vec<ThumbnailHttpHeader> headers;

    static auto from_sources(ref<str> preview, ref<str> fallback, vui::Scalar pixels,
                             slice<ThumbnailHttpHeader> headers = {}) -> ThumbnailRequest {
        preview  = thumbnail_input(preview);
        fallback = thumbnail_input(fallback);
        if (fallback == preview) fallback = {};
        if (! remote_thumbnail_input(preview)) headers = {};
        if (headers.len() > usize(16)) {
            preview = {};
            headers = {};
        }
        for (const auto& header : headers) {
            if (header.name.len() > usize(64) || header.value.len() > usize(8192)) {
                preview = {};
                headers = {};
                break;
            }
        }
        return { String::make(preview), String::make(fallback), extent_bucket(pixels),
                 copy_headers(headers) };
    }

    auto valid() const -> bool {
        return extent && extent <= max_extent && (! preview.is_empty() || ! fallback.is_empty());
    }

    auto clone() const -> ThumbnailRequest {
        Vec<ThumbnailHttpHeader> copy;
        for (const auto& header : headers) copy.push(header.clone());
        return { preview.clone(), fallback.clone(), extent, rstd::move(copy) };
    }
    auto operator==(const ThumbnailRequest& other) const -> bool {
        return preview.as_str() == other.preview.as_str() && fallback.as_str() == other.fallback.as_str() &&
               extent == other.extent && same_headers(headers.as_slice(), other.headers.as_slice());
    }
};
} // namespace waywallen::vui_ui

template<>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest> {
    auto clone() const -> waywallen::vui_ui::ThumbnailRequest { return this->self().clone(); }
};

namespace waywallen::vui_ui
{
auto thumbnail_request_digest(const ThumbnailRequest& request) -> Option<String> {
    auto identity = rstd::format("{}:{}{}:{}", request.preview.len(), request.preview.as_str(),
                                 request.fallback.len(), request.fallback.as_str());
    for (const auto& header : request.headers.as_slice())
        identity.push_str(rstd::format("{}:{}{}:{}", header.name.len(), header.name.as_str(),
                                       header.value.len(), header.value.as_str()));
    return licrypto::sha256_hex(identity.as_str()).ok();
}

struct ThumbnailCacheKey {};

auto thumbnail_source_key(ref<str> source, slice<ThumbnailHttpHeader> headers, vui::Serial generation,
                          const Option<LocalThumbnailVersion>& version, bool retain_gpu) -> vui::ImageKey {
    auto identity = rstd::format("{}:{}", source.len(), source);
    for (const auto& h : headers)
        identity.push_str(rstd::format("{}:{}{}:{}", h.name.len(), h.name.as_str(), h.value.len(), h.value.as_str()));
    if (version) {
        const auto modified = version->modified.as_unix_time();
        identity.push_str(rstd::format("|{}:{}:{}:{}.{}", version->device, version->inode, version->size,
                                        modified.seconds, modified.nanoseconds));
    }
    auto digest = licrypto::sha256_hex(identity.as_str()).unwrap_or_else([&](auto) {
        return rstd::format("unshared:{}", vui::new_session());
    });
    return vui::ImageKey::make<ThumbnailCacheKey>(rstd::move(digest), { generation, vui::Serial(retain_gpu) });
}

auto thumbnail_spec(vui::Index extent) -> vui::ImageDecodeSpec {
    return { { .max_encoded_bytes = 32 * 1024 * 1024,
               .max_decoded_bytes = 512 * 512 * 4,
               .max_working_bytes = 64 * 1024 * 1024 },
             extent, extent };
}

export struct ThumbnailPresentation {
    Option<DecodedThumbnail> frame;
    vui::ImageResidentRef    resident;
    vui::Serial              ticket {};
    u32                      resident_width {}, resident_height {};
    bool                     bound {};

    auto seen() const -> vui::Serial { return frame ? frame->image.id() : ticket; }
    auto intrinsic_width() const -> u32 { return frame ? frame->intrinsic_width : bound ? resident_width : u32(); }
    auto intrinsic_height() const -> u32 { return frame ? frame->intrinsic_height : bound ? resident_height : u32(); }
    auto clone() const -> ThumbnailPresentation {
        return { frame ? Some(DecodedThumbnail(*frame)) : None<DecodedThumbnail>(),
                 resident, ticket, resident_width, resident_height, bound };
    }
};

export struct NetworkThumbnailCacheView {
    u64  bytes_used{};
    u32  maximum_mib{network_cache_default_mib};
    bool available{}, busy{};

    auto operator==(const NetworkThumbnailCacheView&) const -> bool = default;
};

export enum class NetworkThumbnailCacheNotice { None, Cleared, Failed };

export struct NetworkThumbnailCacheUpdate {
    NetworkThumbnailCacheView   view;
    NetworkThumbnailCacheNotice notice{NetworkThumbnailCacheNotice::None};
};
} // namespace waywallen::vui_ui

template<>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailPresentation>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailPresentation> {
    auto clone() const -> waywallen::vui_ui::ThumbnailPresentation { return this->self().clone(); }
};

namespace waywallen::vui_ui
{
export class ThumbnailStore {
    using Ticket = vui::Serial;
    using Callback = rstd::dyn<Fn<void()>>;
    using Slots = rstd::async::Semaphore;
    using OpenImage = rstd::dyn<Fn<coro<Result<vui::AsyncImageInput, vui::ImageReadError>>(vui::AsyncImageCancellation)>>;
    using Validate = rstd::dyn<Fn<Result<empty, vui::ImageReadError>()>>;

    struct Encoded {
        Bytes bytes;
        Option<ThumbnailResourceVersion> version;
        Option<vui::ImageHttpCacheReceipt> cache;
        Ticket generation;
        bool from_disk {};
        mutable bool cache_handled {};

        Encoded(ThumbnailHttpResponse response, Ticket id)
            : bytes(rstd::move(response.bytes)), version(rstd::move(response.version)),
              cache(rstd::move(response.cache)), generation(id), from_disk(response.from_cache) {}
    };
    struct Prepared {
        vui::AsyncImageInput input;
        Option<Arc<Encoded>> encoded;
        Option<Arc<rstd::fs::File>> check;
        Option<LocalThumbnailVersion> version;
        bool retain_cpu {}, retain_gpu {};
    };
    struct StaticImage {
        vui::ImageKey key;
        vui::AsyncImageLease lease;
        Option<Prepared> prepared;
        vui::AsyncImageStamp seen;
        bool pixels_only {};
    };
    struct AnimationOutcome {
        Ticket ticket;
        Option<ThumbnailPlayback> playback;
        Option<DecodedThumbnail> frame;
        Option<vui::ImageReadStage> error;
        bool initial {};
    };
    struct NetworkOutcome {
        Ticket ticket;
        Option<Arc<Encoded>> body;
    };
    struct SourceOutcome {
        Ticket entry;
        Option<LocalThumbnailSource> source;
    };
    enum class CacheWork { Open, Refresh, SetMaximum, Clear };
    struct CacheResult {
        Option<Arc<ThumbnailDiskCache>> disk;
        Option<Arc<ncrequest::Session>> http;
        u32 maximum;
        Option<u64> bytes;
        NetworkThumbnailCacheNotice notice { NetworkThumbnailCacheNotice::None };
        bool opened {};
    };
    struct Inbox {
        Mutex<ThumbnailVector<AnimationOutcome>> animated { thumbnail_vector<AnimationOutcome>() };
        Mutex<ThumbnailVector<NetworkOutcome>> network { thumbnail_vector<NetworkOutcome>() };
        Mutex<ThumbnailVector<SourceOutcome>> sources { thumbnail_vector<SourceOutcome>() };
        Mutex<Option<CacheResult>> cache_result;
        Atomic<bool> disk_changed { false };
        vui::FrameWaker wake;
        explicit Inbox(vui::FrameWaker waker): wake(rstd::move(waker)) {}
    };
    struct Flight {
        Ticket ticket;
        String url;
        Vec<ThumbnailHttpHeader> headers;
        Arc<ncrequest::RequestControl> control;
        Option<Arc<Encoded>> encoded;
        bool done {}, bypass_disk {};

        auto accepts(ref<str> value, slice<ThumbnailHttpHeader> request_headers, bool bypass) const -> bool {
            return url.as_str() == value && bypass_disk == bypass && !control->is_canceled() &&
                   same_headers(headers.as_slice(), request_headers);
        }
    };
    struct NetworkProof {
        String url;
        Ticket sequence;
        Ticket generation;
        ThumbnailResourceVersion version;
    };
    struct Watch {
        Ticket id;
        cx::Action<void()> changed;
        Rc<bool> playing;
        bool pixels_only;
    };
    struct Notice {
        Ticket slot;
        Watch watch;
    };
    struct Entry {
        ThumbnailRequest request;
        Ticket ticket;
        ThumbnailVector<Watch> watches = thumbnail_vector<Watch>();
        Option<StaticImage> image;
        Option<Ticket> flight;
        Option<ThumbnailCancellation> checking;
        Option<ThumbnailCancellation> animating;
        Option<ThumbnailPlayback> playback;
        Option<DecodedThumbnail> frame, next_frame;
        vui::ImagePlaybackClock animation_clock;
        bool fallback {}, exhausted {}, bypass_disk {}, retried_local {};

        auto input() const -> ref<str> {
            return fallback ? request.fallback.as_str() : request.preview.as_str();
        }
        auto headers() const -> slice<ThumbnailHttpHeader> {
            return fallback ? slice<ThumbnailHttpHeader> {} : request.headers.as_slice();
        }
        bool playing() const {
            for (const auto& watch : watches.as_slice())
                if (watch.playing && *watch.playing) return true;
            return false;
        }
        bool pixels_only() const {
            for (const auto& watch : watches.as_slice())
                if (watch.pixels_only) return true;
            return false;
        }
        auto image_request(bool pixels) const -> vui::AsyncImageRequest {
            return { { request.extent, request.extent, 1 }, vui::ImageFit::Contain, pixels };
        }
        void cancel() {
            if (checking) checking->cancel();
            if (animating) animating->cancel();
        }
        void use_next_input() {
            image = None();
            flight = None();
            bypass_disk = false;
            retried_local = false;
            if (fallback || request.fallback.is_empty()) exhausted = true;
            else fallback = true;
        }
    };

    struct Local {
        ThumbnailVector<Entry> entries = thumbnail_vector<Entry>();
        Ticket serial {};

        auto index(const ThumbnailRequest& request) const -> Option<usize> {
            for (usize i; i < entries.len(); ++i)
                if (entries[i].request == request) return Some(i);
            return None();
        }

        bool watching(Ticket ticket, Ticket watch) const {
            for (const auto& entry : entries.as_slice())
                if (entry.ticket == ticket)
                    for (const auto& current : entry.watches.as_slice())
                        if (current.id == watch) return true;
            return false;
        }

        void release(Ticket ticket, Ticket watch) {
            for (usize i; i < entries.len(); ++i) {
                auto& entry = entries[i];
                if (entry.ticket != ticket) continue;
                usize j;
                while (j < entry.watches.len() && entry.watches[j].id != watch) ++j;
                if (j == entry.watches.len()) return;
                (void)entry.watches.remove(j);
                if (entry.watches.is_empty()) {
                    entry.cancel();
                    (void)entries.remove(i);
                }
                return;
            }
        }
    };

    RuntimeHandle runtime_;
    Arc<Inbox> inbox_;
    SharedAllocator working_memory_ = SharedAllocator::try_make_in(thumbnail_control_memory(),
        rstd::alloc::BudgetAllocator<SharedAllocator>::try_make_in(thumbnail_control_memory(), decoder_working_memory_limit,
            vui::image_allocator(vui::ImageMemoryKind::Decode)).unwrap()).unwrap();
    Arc<Slots> decode_slots_ = Arc<Slots>::make_in(thumbnail_control_memory(), usize(worker_limit));
    vui::AsyncImageLoader loader_;
    Rc<Local> local_ = rstd::rc::make_rc_in<Local>(thumbnail_control_memory());
    Option<Arc<ncrequest::Session>> http_;
    Option<Arc<ThumbnailDiskCache>> disk_;
    Option<JoinHandle<void>> cache_job_;
    ThumbnailVector<JoinHandle<void>> cache_writes_ = thumbnail_vector<JoinHandle<void>>();
    u32 network_cache_maximum_ { network_cache_default_mib };
    u64 network_cache_bytes_ {};
    bool http_initialized_ {}, closing_ {}, network_cache_busy_ {};
    Option<u32> queued_network_cache_maximum_;
    NetworkThumbnailCacheNotice network_cache_notice_ { NetworkThumbnailCacheNotice::None };
    NetworkThumbnailCacheView published_network_cache_;
    Option<Instant> cache_usage_observed_;
    ThumbnailVector<Flight> flights_ = thumbnail_vector<Flight>();
    ThumbnailVector<NetworkProof> network_proofs_ = thumbnail_vector<NetworkProof>();
    unsigned checking_ {};
    Ticket surface_generation_ {};
    Option<JoinHandle<void>> animation_timer_;
    Option<Instant> animation_deadline_;
    usize animation_next_;
    bool animation_active_ { true };

    static auto run_cache_work(RuntimeHandle runtime, Arc<Inbox> inbox, CacheWork work,
                               Option<Arc<ThumbnailDiskCache>> disk, u32 current, u32 value) -> coro<void> {
        using Notice = NetworkThumbnailCacheNotice;
        CacheResult result { .disk = rstd::move(disk), .maximum = current };
        if (work == CacheWork::Open) {
            auto pending = runtime.spawn_blocking([] {
                return read_network_cache_preference().unwrap_or(network_cache_default_mib);
            });
            if (pending) {
                auto preference = co_await rstd::move(pending).unwrap();
                if (preference) result.maximum = *preference;
            }
            if (auto opened = co_await open_thumbnail_disk_cache(runtime.clone(), result.maximum))
                result.disk = Some(Arc<ThumbnailDiskCache>::make_in(thumbnail_control_memory(), rstd::move(opened).unwrap()));
            if (result.disk) result.http = make_thumbnail_http(runtime.clone(), Some((*result.disk)->store()));
            if (!result.http) {
                if (result.disk) {
                    (void)co_await (*result.disk)->close();
                    result.disk = None();
                }
                result.http = make_thumbnail_http(runtime.clone());
            }
            result.opened = true;
        } else if (result.disk) {
            switch (work) {
            case CacheWork::Open:
            case CacheWork::Refresh: break;
            case CacheWork::Clear:
                result.notice = (co_await (*result.disk)->clear()).is_ok() ? Notice::Cleared : Notice::Failed;
                break;
            case CacheWork::SetMaximum:
                if ((co_await (*result.disk)->set_maximum(thumbnail_disk_capacity(value))).is_err()) {
                    result.notice = Notice::Failed;
                } else {
                    result.maximum = value;
                    auto pending = runtime.spawn_blocking([value] { return save_network_cache_preference(value); });
                    if (!pending || !(co_await rstd::move(pending).unwrap()).unwrap_or(false))
                        result.notice = Notice::Failed;
                }
                break;
            }
        } else if (work != CacheWork::Refresh) {
            result.notice = Notice::Failed;
        }
        if (result.disk) {
            auto usage = co_await (*result.disk)->usage();
            if (usage) result.bytes = Some(usage->total_bytes());
            else if (work != CacheWork::Open) result.notice = Notice::Failed;
        }
        *inbox->cache_result.lock().unwrap() = Some(rstd::move(result));
        (void)inbox->wake.request();
    }

    void start_cache_work(CacheWork work, u32 value = {}) {
        if (closing_ || network_cache_busy_) return;
        network_cache_busy_ = true;
        cache_job_ = Some(runtime_.spawn(run_cache_work(runtime_.clone(), inbox_.clone(), work,
            disk_ ? Some((*disk_).clone()) : None<Arc<ThumbnailDiskCache>>(), network_cache_maximum_, value)));
        (void)inbox_->wake.request();
    }

    void finish_cache_work() {
        auto completed = inbox_->cache_result.lock().unwrap()->take();
        if (!completed) return;
        disk_ = rstd::move(completed->disk);
        if (completed->opened) {
            http_ = rstd::move(completed->http);
            http_initialized_ = true;
        }
        network_cache_maximum_ = completed->maximum;
        if (completed->bytes) network_cache_bytes_ = *completed->bytes;
        cache_usage_observed_ = Some(Instant::now());
        network_cache_busy_ = false;
        network_cache_notice_ = completed->notice;
        if (auto maximum = queued_network_cache_maximum_.take())
            start_cache_work(CacheWork::SetMaximum, *maximum);
    }

    static auto finish_disk_receipt(Arc<Inbox> inbox, vui::ImageHttpCacheReceipt receipt, bool good) -> coro<void> {
        const bool changed = good ? co_await receipt.publish() : co_await receipt.invalidate();
        if (changed) {
            inbox->disk_changed.store(true, Ordering::Release);
            (void)inbox->wake.request();
        }
    }

    void finish_disk(const Arc<Encoded>& body, bool good) {
        if (closing_ || !body->cache || (!good && !body->from_disk) || body->cache_handled) return;
        body->cache_handled = true;
        cache_writes_.push(runtime_.spawn(finish_disk_receipt(inbox_.clone(), body->cache->clone(), good)));
    }

    void notice(Vec<Notice>& notices, const Entry& entry) {
        for (const auto& watch : entry.watches.as_slice()) notices.push({ entry.ticket, watch });
    }

    void notify(slice<Notice> notices) {
        for (const auto& n : notices)
            if (local_.get()->watching(n.slot, n.watch.id)) n.watch.changed();
    }

    auto proof_index(ref<str> url) const -> Option<usize> {
        for (usize i; i < network_proofs_.len(); ++i)
            if (network_proofs_[i].url.as_str() == url) return Some(i);
        return None();
    }

    void revoke(const NetworkProof& proof) {
        loader_.invalidate(thumbnail_source_key(proof.url.as_str(), {}, proof.generation, None(), true));
        loader_.invalidate(thumbnail_source_key(proof.url.as_str(), {}, proof.generation, None(), false));
    }

    void observe_resource(Flight& flight) {
        if (!flight.encoded || flight.control->is_canceled() ||
            !thumbnail_public_cacheable(flight.url.as_str(), flight.headers.as_slice()))
            return;
        auto body = flight.encoded->get_mut().unwrap();
        auto index = proof_index(flight.url.as_str());
        if (index) {
            auto& proof = network_proofs_[*index];
            if (flight.ticket < proof.sequence) {
                if (body->version && proof.version.same_entity(*body->version))
                    body->generation = proof.generation;
                else
                    body->version = None();
                return;
            }
            if (body->version && proof.version.same_entity(*body->version)) {
                body->generation = proof.generation;
                proof.sequence = flight.ticket;
                proof.version = *body->version;
                return;
            }
            revoke(proof);
            (void)network_proofs_.remove(*index);
        }
        if (!body->version) return;
        if (network_proofs_.len() == network_proof_limit) {
            usize oldest;
            for (usize i(1); i < network_proofs_.len(); ++i)
                if (network_proofs_[i].sequence < network_proofs_[oldest].sequence) oldest = i;
            (void)network_proofs_.remove(oldest);
        }
        network_proofs_.push({ flight.url.clone(), flight.ticket, body->generation, *body->version });
    }

    auto lease(const Entry& entry, const vui::ImageKey& key, const Prepared* prepared) -> vui::AsyncImageLease {
        Option<vui::AsyncImageSource> source;
        if (prepared) {
            Option<Box<Validate>> validate;
            if (prepared->check && prepared->version) {
                validate = Some(Box<Validate>::make([file = (*prepared->check).clone(), version = *prepared->version] {
                    return LocalThumbnailSource::validate(file, version);
                }));
            }
            source = Some(vui::AsyncImageSource {
                .open = Box<OpenImage>::make([input = prepared->input.clone()](vui::AsyncImageCancellation cancel)
                    -> coro<Result<vui::AsyncImageInput, vui::ImageReadError>> {
                        if (cancel.cancelled()) co_return Err(vui::ImageReadError { vui::ImageReadStage::Cancelled });
                        co_return Ok(input.clone());
                    }),
                .options = thumbnail_spec(entry.request.extent).options,
                .retain_cpu = prepared->retain_cpu,
                .retain_gpu = prepared->retain_gpu,
                .validate = rstd::move(validate),
            });
        }
        const auto request = entry.image_request(entry.pixels_only());
        const auto seen = loader_.sample(key, request).stamp();
        return loader_.watch(key.clone(), request, rstd::move(source), seen,
            Box<Callback>::make([wake = inbox_->wake] { (void)wake.request(); }));
    }

    void start_pixels(Entry& entry, vui::ImageKey key, Option<Prepared> prepared) {
        const bool pixels = entry.pixels_only();
        auto watch = lease(entry, key, prepared ? rstd::addressof(*prepared) : nullptr);
        entry.image = Some(StaticImage { rstd::move(key), rstd::move(watch), rstd::move(prepared), {}, pixels });
    }

    bool reuse_public_remote(Entry& entry) {
        if (entry.bypass_disk || !entry.headers().is_empty()) return false;
        const auto index = proof_index(entry.input());
        if (!index || !network_proofs_[*index].version.fresh()) return false;
        const auto& proof = network_proofs_[*index];
        auto key = thumbnail_source_key(entry.input(), {}, proof.generation, None(), !entry.fallback);
        auto sample = loader_.sample(key, entry.image_request(entry.pixels_only()));
        if (sample.status != vui::AsyncImageState::Ready || !sample.sufficient) return false;
        start_pixels(entry, rstd::move(key), None());
        return true;
    }

    bool start_source_check(Entry& entry) {
        if (checking_ >= source_check_limit) return false;
        auto open = checking_;
        for (const auto& item : local_.get()->entries.as_slice())
            if (item.image && item.image->prepared && !item.image->prepared->encoded) ++open;
        if (open >= retained_open_source_limit) return false;
        auto cancel = ThumbnailCancellation::make();
        if (!cancel) {
            entry.use_next_input();
            (void)inbox_->wake.request();
            return false;
        }
        auto job = runtime_.spawn_blocking([inbox = inbox_.clone(), path = String::make(entry.input()),
                                            ticket = entry.ticket, cancel = cancel->clone()] {
            auto source = open_local_thumbnail(path.as_str(), cancel).ok();
            inbox->sources.lock().unwrap()->push({ ticket, rstd::move(source) });
            (void)inbox->wake.request();
        });
        if (!job) {
            entry.use_next_input();
            (void)inbox_->wake.request();
            return false;
        }
        entry.checking = rstd::move(cancel);
        ++checking_;
        return true;
    }

    void drain_sources(Local& local) {
        auto ready = [&] {
            auto source = inbox_->sources.lock().unwrap();
            return rstd::exchange(*source, thumbnail_vector<SourceOutcome>());
        }();
        for (auto& result : ready) {
            --checking_;
            for (auto& entry : local.entries) {
                if (entry.ticket != result.entry) continue;
                entry.checking = None();
                if (!result.source) {
                    entry.use_next_input();
                    break;
                }
                auto& source = *result.source;
                const bool reusable = bool(source.version);
                const bool gpu = reusable && !entry.fallback;
                auto key = thumbnail_source_key(entry.input(), {}, reusable ? 0 : entry.ticket, source.version, gpu);
                if (auto sample = loader_.sample(key, entry.image_request(entry.pixels_only()));
                    sample.status == vui::AsyncImageState::Ready && sample.sufficient) {
                    start_pixels(entry, rstd::move(key), None());
                } else {
                    start_pixels(entry, rstd::move(key), Some(Prepared {
                        rstd::move(source.input), None(), rstd::move(source.check), source.version, reusable, gpu }));
                }
                break;
            }
        }
    }

    static auto fetch(Arc<Inbox> inbox, Ticket ticket, String url,
                      Vec<ThumbnailHttpHeader> headers, Option<Arc<ncrequest::Session>> session,
                      Arc<ncrequest::RequestControl> control, bool cache_enabled, bool bypass_disk) -> coro<void> {
        Option<Arc<Encoded>> encoded;
        if (session && !control->is_canceled()) {
            auto response = co_await fetch_thumbnail_http((*session).clone(), rstd::move(url), rstd::move(headers),
                                                           control.clone(), cache_enabled, bypass_disk);
            if (response && !control->is_canceled())
                encoded = Some(Arc<Encoded>::make_in(thumbnail_control_memory(), rstd::move(response).unwrap(), ticket));
        }
        inbox->network.lock().unwrap()->push({ ticket, rstd::move(encoded) });
        (void)inbox->wake.request();
    }

    auto find_flight(Ticket ticket) -> Flight* {
        for (auto& flight : flights_)
            if (flight.ticket == ticket) return rstd::addressof(flight);
        return nullptr;
    }

    void prune_flights(const Local& local) {
        flights_.retain([&](const Flight& flight) {
            for (const auto& entry : local.entries.as_slice())
                if (entry.flight == Some(flight.ticket)) return true;
            if (flight.done) return false;
            flight.control->cancel();
            return true;
        });
    }

    auto join_flight(Entry& entry, Local& local) -> Flight* {
        for (auto& flight : flights_) {
            if (flight.accepts(entry.input(), entry.headers(), entry.bypass_disk)) {
                entry.flight = Some(flight.ticket);
                return rstd::addressof(flight);
            }
        }
        if (!http_initialized_ || closing_ || flights_.len() >= flight_limit) return nullptr;
        auto url = String::make(entry.input());
        auto headers = copy_headers(entry.headers());
        auto ticket = ++local.serial;
        auto control = Arc<ncrequest::RequestControl>::make_in(thumbnail_control_memory());
        auto session = http_ ? Some((*http_).clone()) : None<Arc<ncrequest::Session>>();
        (void)runtime_.spawn(fetch(inbox_.clone(), ticket, url.clone(), copy_headers(headers.as_slice()),
                                  rstd::move(session), control.clone(), bool(disk_), entry.bypass_disk));
        flights_.push({ ticket, rstd::move(url), rstd::move(headers), rstd::move(control),
                        None(), false, entry.bypass_disk });
        entry.flight = Some(ticket);
        return nullptr;
    }

    bool room_for_body(const Encoded& incoming) const {
        Vec<const Encoded*> seen;
        auto bytes = vui::Serial(incoming.bytes.len().to_primitive());
        for (const auto& entry : local_.get()->entries.as_slice()) {
            if (!entry.image || !entry.image->prepared || !entry.image->prepared->encoded) continue;
            const auto* data = rstd::addressof(**entry.image->prepared->encoded);
            if (data == &incoming) return true;
            bool present {};
            for (const auto* old : seen.as_slice())
                if (old == data) present = true;
            if (present) continue;
            seen.push(rstd::move(data));
            bytes += data->bytes.len().to_primitive();
        }
        return seen.len() < parked_body_count_limit && bytes <= parked_body_byte_limit;
    }

    void prepare_next(Entry& entry, Local& local) {
        while (!entry.image && !entry.checking && !entry.animating && !entry.frame && !entry.exhausted) {
            if (entry.input().is_empty()) {
                entry.use_next_input();
                continue;
            }
            if (!remote_thumbnail_input(entry.input())) {
                (void)start_source_check(entry);
                break;
            }
            if (!entry.flight && reuse_public_remote(entry)) break;
            auto* flight = entry.flight ? find_flight(*entry.flight) : join_flight(entry, local);
            if (!flight || !flight->done) break;
            if (!flight->encoded) {
                entry.use_next_input();
                continue;
            }
            auto& body = *flight->encoded;
            if (!room_for_body(*body)) break;
            const bool reusable = body->version && body->version->fresh();
            const bool gpu = reusable && !entry.fallback;
            auto key = thumbnail_source_key(entry.input(), entry.headers(), body->generation, None(), gpu);
            start_pixels(entry, rstd::move(key),
                         Some(Prepared { vui::AsyncImageInput(body->bytes.clone()), Some(body.clone()),
                                         None(), None(), reusable, gpu }));
            entry.flight = None();
        }
    }

    static auto wake_animation(vui::FrameWaker wake, Instant deadline) -> coro<void> {
        const auto now = Instant::now();
        if (now < deadline) co_await rstd::async::sleep(deadline - now);
        (void)wake.request();
    }

    void arm_animation(Option<Instant> deadline) {
        if (deadline == animation_deadline_ && animation_timer_ && ! animation_timer_->is_finished()) return;
        if (animation_timer_) animation_timer_->abort();
        animation_timer_ = None();
        animation_deadline_ = deadline;
        if (deadline) animation_timer_ = Some(runtime_.spawn(wake_animation(inbox_->wake, *deadline)));
    }

    bool start_animation(Entry& entry, bool initial) {
        auto permit = decode_slots_->try_acquire_owned();
        if (!permit) return false;
        auto cancel = initial ? ThumbnailCancellation::make() : Some(entry.playback->cancel.clone());
        if (!cancel) return false;
        auto prepared = initial ? Some(entry.image->prepared->input.clone()) : None<vui::AsyncImageInput>();
        auto playback = entry.playback.take();
        auto job = runtime_.spawn_blocking([inbox = inbox_.clone(), ticket = entry.ticket, initial,
                                            prepared = rstd::move(prepared), playback = rstd::move(playback),
                                            spec = thumbnail_spec(entry.request.extent),
                                            working = working_memory_.clone(), stop = cancel->clone(),
                                            slot = Some(rstd::move(permit).unwrap())]() mutable {
            AnimationOutcome outcome { .ticket = ticket, .initial = initial };
            if (prepared) {
                auto opened = open_thumbnail_animation(*prepared, spec, rstd::move(working), stop);
                if (opened) {
                    auto result = rstd::move(opened).unwrap();
                    outcome.frame = Some(rstd::move(result.first));
                    outcome.playback = rstd::move(result.playback);
                } else {
                    outcome.error = Some(opened.unwrap_err().stage);
                }
            } else {
                auto frame = playback->advance();
                if (frame) outcome.frame = rstd::move(frame).unwrap();
                if (outcome.frame) outcome.playback = rstd::move(playback);
            }
            // The next owner tick can schedule work as soon as it receives this result.
            (void)slot.take();
            inbox->animated.lock().unwrap()->push(rstd::move(outcome));
            (void)inbox->wake.request();
        });
        if (!job) return false;
        entry.animating = rstd::move(cancel);
        return true;
    }

    void fail_image(Entry& entry, Option<vui::ImageReadStage> stage) {
        using Stage = vui::ImageReadStage;
        if (stage == Some(Stage::Cancelled) && !remote_thumbnail_input(entry.input()) && !entry.retried_local) {
            auto key = entry.image->key.clone();
            loader_.invalidate(key);
            entry.image = None();
            entry.retried_local = true;
            return;
        }
        if (entry.image && entry.image->prepared && entry.image->prepared->encoded &&
            (stage == Some(Stage::InvalidInput) || stage == Some(Stage::Decode))) {
            const auto& body = *entry.image->prepared->encoded;
            if (body->from_disk && !entry.bypass_disk) {
                finish_disk(body, false);
                if (const auto index = proof_index(entry.input()); index && network_proofs_[*index].generation == body->generation) {
                    revoke(network_proofs_[*index]);
                    (void)network_proofs_.remove(*index);
                }
                entry.image = None();
                entry.flight = None();
                entry.bypass_disk = true;
                return;
            }
        }
        entry.use_next_input();
    }

    void drain_animation_results(Local& local, Vec<Notice>& notices) {
        auto done = [&] {
            auto ready = inbox_->animated.lock().unwrap();
            return rstd::exchange(*ready, thumbnail_vector<AnimationOutcome>());
        }();
        for (auto& outcome : done) {
            for (auto& entry : local.entries) {
                if (entry.ticket != outcome.ticket || !entry.animating) continue;
                const bool canceled = entry.animating->cancelled();
                entry.animating = None();
                if (canceled) break;
                if (outcome.initial) {
                    if (outcome.frame) {
                        if (entry.image && entry.image->prepared && entry.image->prepared->encoded)
                            finish_disk(*entry.image->prepared->encoded, true);
                        entry.image = None();
                        entry.frame = rstd::move(outcome.frame);
                        entry.playback = rstd::move(outcome.playback);
                        notice(notices, entry);
                    } else {
                        fail_image(entry, outcome.error);
                    }
                } else {
                    entry.playback = rstd::move(outcome.playback);
                    entry.next_frame = rstd::move(outcome.frame);
                    if (!entry.playback) entry.animation_clock.reset();
                }
                break;
            }
        }
    }

    void advance_animations(Local& local, Vec<Notice>& notices) {
        const auto now = Instant::now();
        Option<Instant> deadline;
        for (auto& entry : local.entries) {
            if (!entry.frame) continue;
            const bool playing = animation_active_ && entry.playing() && (entry.playback || entry.animating);
            entry.animation_clock.update(now, playing, entry.frame->duration);
            if (!entry.next_frame) continue;
            if (entry.animation_clock.due(now)) {
                entry.frame = entry.next_frame.take();
                entry.animation_clock.presented(now, entry.frame->duration);
                for (const auto& watch : entry.watches)
                    if (watch.playing && *watch.playing) notices.push({ entry.ticket, watch });
            } else if (const auto due = entry.animation_clock.deadline(); due && (!deadline || *due < *deadline)) {
                deadline = due;
            }
        }
        const auto count = local.entries.len();
        if (animation_active_ && count != usize()) {
            auto index = animation_next_ % count;
            for (usize scanned; scanned < count; ++scanned) {
                auto& entry = local.entries[index];
                index = (index + usize(1)) % count;
                if (entry.playback && !entry.animating && !entry.next_frame && entry.playing()) {
                    if (!start_animation(entry, false)) break;
                    animation_next_ = index;
                }
            }
        }
        arm_animation(deadline);
    }

    void advance_pixels(Entry& entry, Vec<Notice>& notices) {
        using State = vui::AsyncImageState;
        if (!entry.image || entry.animating) return;
        auto& image = *entry.image;
        const bool pixels = entry.pixels_only();
        if (image.pixels_only != pixels) {
            image.lease = lease(entry, image.key, image.prepared ? rstd::addressof(*image.prepared) : nullptr);
            image.pixels_only = pixels;
        }
        auto sample = loader_.sample(image.key, entry.image_request(pixels));
        auto stamp = sample.stamp();
        if (rstd::exchange(image.seen, stamp) != stamp) notice(notices, entry);
        switch (sample.status) {
        case State::Ready:
            if (image.prepared && image.prepared->encoded) finish_disk(*image.prepared->encoded, true);
            if (image.prepared && (sample.sufficient || sample.error)) {
                image.lease = lease(entry, image.key, nullptr);
                image.prepared = None();
                (void)inbox_->wake.request();
            }
            if (!image.prepared && !sample.sufficient && !sample.error) entry.image = None();
            break;
        case State::Absent:
            entry.image = None();
            break;
        case State::Pending:
            if (!image.prepared) entry.image = None();
            break;
        case State::Failed:
            if (sample.error == Some(vui::ImageReadStage::Unsupported) && image.prepared) {
                if (start_animation(entry, true)) image.lease.reset();
                break;
            }
            fail_image(entry, sample.error);
            break;
        }
    }

public:
    ThumbnailStore(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), inbox_(Arc<Inbox>::make_in(thumbnail_control_memory(), rstd::move(wake))),
          loader_(runtime_.clone(), Arc<Callback>::make_in(thumbnail_control_memory(),
                   [wake = inbox_->wake] { (void)wake.request(); }),
                   { .max_sources = network_proof_limit, .concurrency = worker_limit,
                     .retained_bytes = default_retained_decode_bytes, .opening_concurrency = source_check_limit,
                     .working_allocator = Some(working_memory_.clone()), .decode_slots = Some(decode_slots_.clone()) }) {
        start_cache_work(CacheWork::Open);
    }
    ThumbnailStore(const ThumbnailStore&) = delete;
    auto operator=(const ThumbnailStore&) -> ThumbnailStore& = delete;

    ~ThumbnailStore() { request_stop(); }

    void request_stop() {
        if (rstd::exchange(closing_, true)) return;
        if (animation_timer_) animation_timer_->abort();
        for (auto& entry : local_.get()->entries) entry.cancel();
        loader_.reset();
        decode_slots_->close();
        for (const auto& flight : flights_.as_slice()) flight.control->cancel();
        if (http_) (*http_)->request_close();
    }

    auto close() -> coro<void> {
        request_stop();
        if (cache_job_) (void)co_await cache_job_.take().unwrap();
        finish_cache_work();
        if (http_) (void)co_await (*http_)->close();
        for (auto& job : cache_writes_) (void)co_await rstd::move(job);
        cache_writes_.clear();
        if (disk_) (void)co_await (*disk_)->close();
    }

    void set_animation_active(bool active) {
        if (rstd::exchange(animation_active_, active) != active) (void)inbox_->wake.request();
    }

    void set_thumbnail_playing(Rc<bool> playing, bool value) {
        if (rstd::exchange(*playing.get(), value) != value) (void)inbox_->wake.request();
    }

    void refresh_network_cache() { start_cache_work(CacheWork::Refresh); }
    void clear_network_cache() { start_cache_work(CacheWork::Clear); }

    void set_network_cache_maximum(u32 maximum) {
        if (!valid_network_cache_maximum(maximum)) return;
        if (network_cache_busy_) queued_network_cache_maximum_ = Some(maximum);
        else start_cache_work(CacheWork::SetMaximum, maximum);
    }

    auto drain_network_cache() -> Option<NetworkThumbnailCacheUpdate> {
        const NetworkThumbnailCacheView view{ network_cache_bytes_, network_cache_maximum_, bool(disk_), network_cache_busy_ };
        const auto result = rstd::exchange(network_cache_notice_, NetworkThumbnailCacheNotice::None);
        if (view == published_network_cache_ && result == NetworkThumbnailCacheNotice::None) return None();
        published_network_cache_ = view;
        return Some(NetworkThumbnailCacheUpdate { view, result });
    }

    auto set_retained_decode_bytes(vui::Serial bytes) -> bool {
        if (bytes > maximum_retained_decode_bytes) return false;
        loader_.set_retained_bytes(bytes);
        return true;
    }

    void set_surface_generation(Ticket generation) {
        if (rstd::exchange(surface_generation_, generation) == generation) return;
        loader_.set_surface_generation(generation);
    }

    void observe_residency(const vui::FrameIdentity& frame, slice<vui::ImageResidentResult> results) {
        loader_.observe_resident(frame.surface_generation, results);
    }

    auto sample_frame(const ThumbnailRequest& request) const -> Option<DecodedThumbnail> {
        const auto& local = *local_.get();
        const auto i = local.index(request);
        if (!i) return None();
        const auto& entry = local.entries[*i];
        if (entry.frame) return Some(DecodedThumbnail(*entry.frame));
        if (!entry.image) return None();
        auto sample = loader_.sample(entry.image->key, entry.image_request(true));
        if (!sample.image) return None();
        return Some(DecodedThumbnail { sample.image.take().unwrap(), u32(sample.intrinsic_width),
                                       u32(sample.intrinsic_height) });
    }

    auto sample_presentation(const ThumbnailRequest& request) const -> ThumbnailPresentation {
        const auto& local = *local_.get();
        const auto i = local.index(request);
        if (!i) return {};
        const auto& entry = local.entries[*i];
        if (entry.frame) return { .frame = Some(DecodedThumbnail(*entry.frame)) };
        if (!entry.image) return {};
        auto sample = loader_.sample(entry.image->key, entry.image_request(false));
        const auto width = u32(sample.intrinsic_width), height = u32(sample.intrinsic_height);
        if (sample.image) return { .frame = Some(DecodedThumbnail { sample.image.take().unwrap(), width, height }) };
        if (sample.resident)
            return { .resident = sample.resident->image, .ticket = sample.resident->ticket,
                     .resident_width = width, .resident_height = height,
                     .bound = sample.resident_bound };
        return {};
    }

    auto watch(const ThumbnailRequest& request, Ticket seen, cx::Action<void()> changed,
               bool accepts_residency = false, Rc<bool> playing = {}) -> cx::EffectLease {
        if (closing_ || !request.valid()) return {};
        auto& local = *local_.get();
        auto i = local.index(request);
        if (!i) {
            i = Some(local.entries.len());
            local.entries.push(Entry { .request = request.clone(), .ticket = ++local.serial });
        }
        const auto now = accepts_residency ? sample_presentation(request).seen() :
            sample_frame(request).map([](DecodedThumbnail value) { return value.image.id(); }).unwrap_or(0);
        auto& entry = local.entries[*i];
        const auto slot = entry.ticket;
        const auto id = ++local.serial;
        entry.watches.push({ id, changed, rstd::move(playing), !accepts_residency });
        (void)inbox_->wake.request();
        if (seen != now) changed();
        return cx::EffectLease([local = local_.downgrade(), wake = inbox_->wake, slot, id] {
            if (auto live = local.upgrade()) {
                (*live).get()->release(slot, id);
                (void)wake.request();
            }
        });
    }

    void drain() {
        if (closing_) return;
        finish_cache_work();
        if (disk_ && !network_cache_busy_ && (!cache_usage_observed_ ||
            Instant::now() - *cache_usage_observed_ >= Duration::from_millis(u64(500))) &&
            inbox_->disk_changed.exchange(false, Ordering::AcqRel)) {
            start_cache_work(CacheWork::Refresh);
        }
        cache_writes_.retain([](const JoinHandle<void>& job) { return !job.is_finished(); });
        auto& local = *local_.get();
        drain_sources(local);
        auto fetched = [&] {
            auto ready = inbox_->network.lock().unwrap();
            return rstd::exchange(*ready, thumbnail_vector<NetworkOutcome>());
        }();
        for (auto& result : fetched) {
            if (auto* flight = find_flight(result.ticket)) {
                flight->done = true;
                flight->encoded = rstd::move(result.body);
                observe_resource(*flight);
            }
        }

        Vec<Notice> notices;
        drain_animation_results(local, notices);
        // Give continuing GIFs a chance to obtain a decode slot before filling the static queue.
        advance_animations(local, notices);
        loader_.advance();
        prune_flights(local);
        for (auto& entry : local.entries) {
            advance_pixels(entry, notices);
            prepare_next(entry, local);
        }
        prune_flights(local);
        notify(notices.as_slice());
    }
};

export using ThumbnailContent = cx::ContentFor<ThumbnailPresentation>;

export auto thumbnail_item_visible(const cx::LazyLayoutInfo& layout, vui::Index index) -> bool {
    for (const auto& item : layout.visible_items())
        if (item.index == index) return true;
    return false;
}

export auto thumbnail_watch_keys(ThumbnailStore* store, const ThumbnailRequest& request) -> Option<cx::EffectKeys> {
    if (! store || ! request.valid()) return None();
    auto key = thumbnail_request_digest(request);
    if (! key) return None();
    return Some(cx::EffectKeys{cx::Key{vui::Serial(reinterpret_cast<rstd::uintptr_t>(store))},
                               cx::Key{key->as_str()}, cx::Key{vui::Serial(request.extent)}});
}

export [[vui::compose]]
auto with_thumbnail(ThumbnailStore* store, const ThumbnailRequest& request, const ThumbnailContent& content,
                    bool playing = true)
    -> cx::Element {
    const auto slot = cx::Key{"thumbnail-content"_str};
    auto watch_keys = thumbnail_watch_keys(store, request);
    if (! watch_keys) return content.compose(slot, ThumbnailPresentation{});
    auto       frame    = store->sample_presentation(request);
    const auto revision = cx::state(vui::Serial {});
    (void)cx::snapshot(revision.value());
    const auto seen = frame.seen();
    const auto visibility = *cx::require(cx::remember_ref<Rc<bool>>([playing] {
        return rstd::rc::make_rc<bool>(playing);
    }).get());
    cx::on_commit([store, visibility, playing](cx::CommittedContext&) -> cx::ComposeResult<empty> {
        store->set_thumbnail_playing(visibility, playing);
        return Ok(empty{});
    });
    cx::effect(rstd::move(watch_keys).unwrap(),
               [store, request = request.clone(), seen, revision, visibility](cx::CommittedContext&) {
                   return store->watch(request, seen, cx::Action<void()> { [revision] {
                                           (void)revision.update([](vui::Serial n) {
                                               return n + 1;
                                           });
                                       } }, true, visibility);
               });
    return content.compose(slot, rstd::move(frame));
}

export auto thumbnail_artwork(ThumbnailPresentation frame, vui::ImageFit fit) -> cx::Element {
    if (frame.frame) return cx::image(rstd::move(frame.frame).unwrap().image, fit);
    if (frame.resident.valid()) return cx::resident_image(frame.resident, frame.ticket, fit);
    return {};
}

export [[vui::compose]]
auto thumbnail(ThumbnailStore* store, ref<str> preview, ref<str> fallback_image,
               vui::Scalar pixel_extent, cx::Element placeholder,
               vui::ImageFit fit = vui::ImageFit::Cover, Option<vui::Size> extent = {},
               slice<ThumbnailHttpHeader> headers = {}, bool playing = true)
    -> cx::Element {
    const auto request = ThumbnailRequest::from_sources(preview, fallback_image, pixel_extent, headers);
    return with_thumbnail(store, request, ThumbnailContent{
        [placeholder, fit, extent](ThumbnailPresentation frame) -> cx::Element {
            if (! frame.frame && ! frame.resident.valid()) return placeholder;
            const bool pending = ! frame.frame && ! frame.bound;
            auto artwork = thumbnail_artwork(rstd::move(frame), fit);
            if (extent)
                artwork = rstd::move(artwork).style(
                    vui::NodeStyleBuilder {}.width(extent->width).height(extent->height).build());
            artwork = rstd::move(artwork).hit_test_visible(false);
            if (pending) return cx::Stack { placeholder, rstd::move(artwork) };
            return artwork;
        }}, playing);
}
} // namespace waywallen::vui_ui
