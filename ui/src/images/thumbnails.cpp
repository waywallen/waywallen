module waywallen.vui_ui;
import :images.thumbnails;
import :images.thumbnail_request;
import :images.thumbnail_http;
import :images.thumbnail_local;
import :images.thumbnail_disk;
import :images.thumbnail_decode;
import :images.thumbnail_timeline;
import :settings.disk_cache_preferences;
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

namespace waywallen::vui_ui {
using rstd::alloc::SharedAllocator;

auto thumbnail_control_memory() -> SharedAllocator {
    return vui::image_allocator(vui::ImageMemoryKind::Control);
}

template <class T>
using ThumbnailVector = ::alloc::vec::Vec<T, SharedAllocator>;

template <class T>
auto thumbnail_vector() -> ThumbnailVector<T> { return ThumbnailVector<T>(thumbnail_control_memory()); }

constexpr vui::Serial default_retained_decode_bytes = 64 * 1024 * 1024;
constexpr vui::Serial maximum_retained_decode_bytes = 512 * 1024 * 1024;
constexpr usize decoder_working_memory_limit { (512 + 128) * 1024 * 1024 };
constexpr unsigned worker_limit = 3;
constexpr usize flight_limit { 4 };
constexpr unsigned source_check_limit = 2;
constexpr unsigned retained_open_source_limit = 8;
constexpr vui::Serial parked_body_byte_limit = 32 * 1024 * 1024;
constexpr usize parked_body_count_limit { 4 };
constexpr usize network_proof_limit { 2048 };

struct ThumbnailCacheKey {};

auto thumbnail_source_id(ref<str> source, slice<ThumbnailHttpHeader> headers, ref<str> version = {}) -> String {
    auto identity = rstd::format("{}:", source.len());
    identity.push_str(source);
    for (const auto &h : headers)
        identity.push_str(rstd::format("{}:{}{}:{}", h.name.len(), h.name.as_str(), h.value.len(), h.value.as_str()));
    identity.push_str(version);
    return licrypto::sha256_hex(identity.as_str()).unwrap_or_else([&](auto) {
        return rstd::format("unshared:{}", vui::new_session());
    });
}

auto decode_embedded_image(ref<str> payload) -> Option<Bytes> {
    auto decoded = licrypto::base64_decode(payload);
    if (!decoded || decoded->is_empty())
        return None();
    return Some(Bytes::from_vec(rstd::move(decoded).unwrap()));
}

auto thumbnail_source_key(String id, vui::Serial generation, bool retain_gpu) -> vui::ImageKey {
    return vui::ImageKey::make<ThumbnailCacheKey>(rstd::move(id), { generation, vui::Serial(retain_gpu) });
}

constexpr vui::ImageReadOptions thumbnail_options {
    .max_encoded_bytes = 32 * 1024 * 1024,
    .max_decoded_bytes = thumbnail_byte_limit.to_primitive(),
    .max_working_bytes = 64 * 1024 * 1024,
};

constexpr auto local_thumbnail_options() -> vui::ImageReadOptions {
    auto options = thumbnail_options;
    options.max_encoded_bytes = 256 * 1024 * 1024;
    // A 4096x4096 WebP needs 64 MiB for RGBA plus the VP8 decoder's YUV planes.
    options.max_working_bytes = 128 * 1024 * 1024;
    options.max_source_pixels = 256 * 1024 * 1024;
    options.max_png_image_bytes = 1024 * 1024 * 1024;
    return options;
}

class ThumbnailStore::State {
    using Callback = rstd::dyn<Fn<void()>>;
    using Slots = rstd::async::Semaphore;
    using OpenImage = rstd::dyn<Fn<coro<Result<vui::AsyncImageInput, vui::ImageReadError>>(vui::AsyncImageCancellation)>>;
    using Validate = rstd::dyn<Fn<Result<empty, vui::ImageReadError>()>>;

    struct Encoded {
        Bytes bytes;
        Option<ThumbnailResourceVersion> version;
        Option<vui::ImageHttpCacheReceipt> cache;
        Ticket generation {};
        bool from_disk {};
        mutable bool cache_handled {};

        explicit Encoded(Bytes data) : bytes(rstd::move(data)) {}
        Encoded(ThumbnailHttpResponse response, Ticket id)
            : bytes(rstd::move(response.bytes)), version(rstd::move(response.version)),
              cache(rstd::move(response.cache)), generation(id), from_disk(response.from_cache) {}
    };
    struct Prepared {
        Option<Arc<Encoded>> encoded;
        Option<Arc<LocalThumbnailSource>> local;
        bool reusable {}, retain_still_gpu {};

        auto input() const -> vui::AsyncImageInput {
            return local ? (*local)->first.input.clone() : vui::AsyncImageInput((*encoded)->bytes.clone());
        }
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
        Option<Arc<LocalThumbnailSource>> source;
        Option<Bytes> embedded;
    };
    enum class CacheWork { Open,
                           Refresh,
                           SetMaximum,
                           Clear };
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
        explicit Inbox(vui::FrameWaker waker) : wake(rstd::move(waker)) {}
    };
    struct Flight {
        Ticket ticket;
        String source_id;
        Arc<ncrequest::RequestControl> control;
        Option<Arc<Encoded>> encoded;
        bool done {}, bypass_disk {};

        auto accepts(ref<str> id, bool bypass) const -> bool {
            return source_id.as_str() == id && bypass_disk == bypass && !control->is_canceled();
        }
    };
    struct NetworkProof {
        String source_id;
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
        String cached_source_id;
        Option<ThumbnailCancellation> checking;
        Option<ThumbnailCancellation> animating;
        Ticket animation_ticket {};
        Option<ThumbnailPlayback> playback;
        Option<DecodedThumbnail> frame, next_frame;
        Rc<vui::state::Cell<vui::ImageData>> animation_image;
        vui::ImagePlaybackClock animation_clock;
        bool fallback {}, exhausted {}, bypass_disk {}, retried_local {};

        auto input() const -> ref<str> {
            return request.input(fallback);
        }
        bool remote() const { return request.remote(fallback); }
        auto headers() const -> slice<ThumbnailHttpHeader> {
            return request.headers(fallback);
        }
        auto source_id() -> const String & {
            if (cached_source_id.is_empty())
                cached_source_id = thumbnail_source_id(input(), headers());
            return cached_source_id;
        }
        auto embedded_key() -> vui::ImageKey {
            return thumbnail_source_key(source_id().clone(), 0, true);
        }
        bool playing() const {
            for (const auto &watch : watches.as_slice())
                if (watch.playing && *watch.playing)
                    return true;
            return false;
        }
        bool pixels_only() const {
            for (const auto &watch : watches.as_slice())
                if (watch.pixels_only)
                    return true;
            return false;
        }
        void cancel() {
            if (checking)
                checking->cancel();
            if (animating)
                animating->cancel();
        }
        void use_next_input() {
            image = None();
            flight = None();
            cached_source_id = {};
            bypass_disk = false;
            retried_local = false;
            if (fallback || !request.has_fallback())
                exhausted = true;
            else
                fallback = true;
        }
    };

    struct Local {
        vui::state::Graph animation_images {};
        ThumbnailVector<Entry> entries = thumbnail_vector<Entry>();
        Ticket serial {};

        auto index(const ThumbnailRequest &request) const -> Option<usize> {
            for (usize i; i < entries.len(); ++i)
                if (entries[i].request == request)
                    return Some(i);
            return None();
        }

        bool watching(Ticket ticket, Ticket watch) const {
            for (const auto &entry : entries.as_slice())
                if (entry.ticket == ticket)
                    for (const auto &current : entry.watches.as_slice())
                        if (current.id == watch)
                            return true;
            return false;
        }

        void release(Ticket ticket, Ticket watch) {
            for (usize i; i < entries.len(); ++i) {
                auto &entry = entries[i];
                if (entry.ticket != ticket)
                    continue;
                usize j;
                while (j < entry.watches.len() && entry.watches[j].id != watch)
                    ++j;
                if (j == entry.watches.len())
                    return;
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
    LocalThumbnailCache local_cache_;
    SharedAllocator working_memory_ = SharedAllocator::try_make_in(thumbnail_control_memory(),
                                                                   rstd::alloc::BudgetAllocator<SharedAllocator>::try_make_in(thumbnail_control_memory(), decoder_working_memory_limit,
                                                                                                                              vui::image_allocator(vui::ImageMemoryKind::Decode))
                                                                       .unwrap())
                                          .unwrap();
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
    PreviewQuality quality_ { PreviewQuality::Balanced };
    u32 gif_fps_ { 60 };

    auto preview_extent(const Entry &entry) const -> vui::Index {
        return rstd::cmp::min(entry.request.extent(), preview_limit(quality_));
    }

    auto image_request(const Entry &entry, bool pixels) const -> vui::AsyncImageRequest {
        const auto extent = preview_extent(entry);
        return { { extent, extent, 1 }, vui::ImageFit::Contain, pixels };
    }

    auto animation_spec(const Entry &entry) const -> vui::ImageDecodeSpec {
        const auto extent = preview_extent(entry);
        return { .options = thumbnail_options, .max_width = extent, .max_height = extent, .compress_texture = quality_ != PreviewQuality::Full };
    }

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
                if (preference)
                    result.maximum = *preference;
            }
            if (auto opened = co_await open_thumbnail_disk_cache(runtime.clone(), result.maximum))
                result.disk = Some(Arc<ThumbnailDiskCache>::make_in(thumbnail_control_memory(), rstd::move(opened).unwrap()));
            if (result.disk)
                result.http = make_thumbnail_http(runtime.clone(), Some((*result.disk)->store()));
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
            case CacheWork::Refresh:
                break;
            case CacheWork::Clear:
                result.notice = (co_await (*result.disk)->clear()).is_ok() ? Notice::Cleared : Notice::Failed;
                break;
            case CacheWork::SetMaximum:
                if ((co_await (*result.disk)->set_maximum(thumbnail_disk_capacity(value))).is_err()) {
                    result.notice = Notice::Failed;
                } else {
                    result.maximum = value;
                    auto pending = runtime.spawn_blocking([value] {
                        return save_network_cache_preference(value);
                    });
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
            if (usage)
                result.bytes = Some(usage->total_bytes());
            else if (work != CacheWork::Open)
                result.notice = Notice::Failed;
        }
        *inbox->cache_result.lock().unwrap() = Some(rstd::move(result));
        (void)inbox->wake.request();
    }

    void start_cache_work(CacheWork work, u32 value = {}) {
        if (closing_ || network_cache_busy_)
            return;
        network_cache_busy_ = true;
        cache_job_ = Some(runtime_.spawn(run_cache_work(runtime_.clone(), inbox_.clone(), work, disk_ ? Some((*disk_).clone()) : None<Arc<ThumbnailDiskCache>>(), network_cache_maximum_, value)));
        (void)inbox_->wake.request();
    }

    void finish_cache_work() {
        auto completed = inbox_->cache_result.lock().unwrap()->take();
        if (!completed)
            return;
        disk_ = rstd::move(completed->disk);
        if (completed->opened) {
            http_ = rstd::move(completed->http);
            http_initialized_ = true;
        }
        network_cache_maximum_ = completed->maximum;
        if (completed->bytes)
            network_cache_bytes_ = *completed->bytes;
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

    void finish_disk(const Arc<Encoded> &body, bool good) {
        if (closing_ || !body->cache || (!good && !body->from_disk) || body->cache_handled)
            return;
        body->cache_handled = true;
        cache_writes_.push(runtime_.spawn(finish_disk_receipt(inbox_.clone(), body->cache->clone(), good)));
    }

    void notice(Vec<Notice> &notices, const Entry &entry) {
        for (const auto &watch : entry.watches.as_slice())
            notices.push({ entry.ticket, watch });
    }

    void notify(slice<Notice> notices) {
        for (const auto &n : notices)
            if (local_.get()->watching(n.slot, n.watch.id))
                n.watch.changed();
    }

    auto proof_index(ref<str> id) const -> Option<usize> {
        for (usize i; i < network_proofs_.len(); ++i)
            if (network_proofs_[i].source_id.as_str() == id)
                return Some(i);
        return None();
    }

    void revoke(const NetworkProof &proof) {
        loader_.invalidate(thumbnail_source_key(proof.source_id.clone(), proof.generation, true));
        loader_.invalidate(thumbnail_source_key(proof.source_id.clone(), proof.generation, false));
    }

    void observe_resource(Flight &flight) {
        if (!flight.encoded || flight.control->is_canceled())
            return;
        auto body = flight.encoded->get_mut().unwrap();
        auto index = proof_index(flight.source_id.as_str());
        if (index) {
            auto &proof = network_proofs_[*index];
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
        if (!body->version)
            return;
        if (network_proofs_.len() == network_proof_limit) {
            usize oldest;
            for (usize i(1); i < network_proofs_.len(); ++i)
                if (network_proofs_[i].sequence < network_proofs_[oldest].sequence)
                    oldest = i;
            (void)network_proofs_.remove(oldest);
        }
        network_proofs_.push({ flight.source_id.clone(), flight.ticket, body->generation, *body->version });
    }

    auto lease(const Entry &entry, const vui::ImageKey &key, const Prepared *prepared) -> vui::AsyncImageLease {
        Option<vui::AsyncImageSource> source;
        if (prepared) {
            Option<Box<Validate>> validate;
            Option<Box<vui::AsyncImageSource::Lookup>> lookup;
            Option<Box<vui::AsyncImageSource::Decode>> decode;
            if (prepared->local) {
                const auto &local = *prepared->local;
                validate = Some(Box<Validate>::make([local = local.clone()] {
                    return local->validate();
                }));
                if (local->resource == ThumbnailResource::Video)
                    decode = Some(local_cache_.video_decoder(key.source(), preview_extent(entry), local.clone()));
                else if (local->reusable())
                    lookup = local_cache_.lookup(key.source(), preview_limit(quality_));
                if (local->resource == ThumbnailResource::Timeline)
                    decode = Some(Box<vui::AsyncImageSource::Decode>::make(
                        [local = local.clone()](const vui::AsyncImageInput &input, const vui::ImageDecodeSpec &spec, SharedAllocator working, const vui::AsyncImageCancellation &cancel) {
                            return local->decode_timeline(input, spec, rstd::move(working), cancel);
                        }));
            }
            source = Some(vui::AsyncImageSource {
                .open = Box<OpenImage>::make([input = prepared->input()](vui::AsyncImageCancellation cancel)
                                                 -> coro<Result<vui::AsyncImageInput, vui::ImageReadError>> {
                    if (cancel.cancelled())
                        co_return Err(vui::ImageReadError { vui::ImageReadStage::Cancelled });
                    co_return Ok(input.clone());
                }),
                .options = prepared->local ? local_thumbnail_options() : thumbnail_options,
                .retain_cpu = prepared->reusable,
                .retain_gpu = prepared->retain_still_gpu,
                .validate = rstd::move(validate),
                .lookup = rstd::move(lookup),
                .decode = rstd::move(decode),
                .compress_texture = quality_ == PreviewQuality::Economy,
                .retain_animation_gpu = Some(bool(prepared->reusable)),
            });
        }
        const auto request = image_request(entry, entry.pixels_only());
        const auto seen = loader_.sample(key, request).stamp();
        return loader_.watch(key.clone(), request, rstd::move(source), seen, Box<Callback>::make([wake = inbox_->wake] {
                                 (void)wake.request();
                             }));
    }

    void start_pixels(Entry &entry, vui::ImageKey key, Option<Prepared> prepared) {
        const bool pixels = entry.pixels_only();
        auto watch = lease(entry, key, prepared ? rstd::addressof(*prepared) : nullptr);
        entry.image = Some(StaticImage { rstd::move(key), rstd::move(watch), rstd::move(prepared), {}, pixels });
    }

    bool reuse_pixels(Entry &entry, vui::ImageKey key) {
        auto sample = loader_.sample(key, image_request(entry, entry.pixels_only()));
        if (sample.status != vui::AsyncImageState::Ready || !sample.sufficient)
            return false;
        start_pixels(entry, rstd::move(key), None());
        return true;
    }

    bool reuse_remote(Entry &entry) {
        if (entry.bypass_disk)
            return false;
        const auto index = proof_index(entry.source_id().as_str());
        if (!index || !network_proofs_[*index].version.fresh())
            return false;
        const auto &proof = network_proofs_[*index];
        return reuse_pixels(entry, thumbnail_source_key(proof.source_id.clone(), proof.generation, !entry.fallback));
    }

    bool start_source_check(Entry &entry) {
        if (checking_ >= source_check_limit)
            return false;
        auto open = checking_;
        for (const auto &item : local_.get()->entries.as_slice())
            if (item.image && item.image->prepared && !item.remote())
                ++open;
        if (open >= retained_open_source_limit)
            return false;
        auto cancel = ThumbnailCancellation::make();
        if (!cancel) {
            entry.use_next_input();
            (void)inbox_->wake.request();
            return false;
        }
        const auto resource = entry.fallback ? entry.request.resource() : ThumbnailResource::Image;
        auto job = runtime_.spawn_blocking([inbox = inbox_.clone(), request = entry.request.clone(), fallback = entry.fallback, resource, ticket = entry.ticket, cancel = cancel->clone()] {
            SourceOutcome outcome { .entry = ticket };
            if (auto payload = request.embedded_image(fallback)) {
                if (!cancel.cancelled())
                    outcome.embedded = decode_embedded_image(*payload);
            } else {
                outcome.source = open_local_thumbnail(request.input(fallback), resource, cancel);
            }
            inbox->sources.lock().unwrap()->push(rstd::move(outcome));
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

    void drain_sources(Local &local) {
        auto ready = [&] {
            auto source = inbox_->sources.lock().unwrap();
            return rstd::exchange(*source, thumbnail_vector<SourceOutcome>());
        }();
        for (auto &result : ready) {
            --checking_;
            for (auto &entry : local.entries) {
                if (entry.ticket != result.entry)
                    continue;
                entry.checking = None();
                if (result.embedded) {
                    auto body = Arc<Encoded>::make_in(thumbnail_control_memory(), result.embedded.take().unwrap());
                    start_pixels(entry, entry.embedded_key(), Some(Prepared { Some(rstd::move(body)), None(), true, true }));
                    break;
                }
                if (!result.source) {
                    entry.use_next_input();
                    break;
                }
                const auto &source = **result.source;
                const bool reusable = source.reusable();
                const bool gpu = reusable && (!entry.fallback || source.resource == ThumbnailResource::Video);
                auto id = thumbnail_source_id(entry.input(), {}, source.identity.as_str());
                // The probe returns the scaled frame size, so each video extent needs its own cache key.
                if (source.resource == ThumbnailResource::Video)
                    id.push_str(rstd::format("|{}", preview_extent(entry)));
                auto key = thumbnail_source_key(rstd::move(id), reusable ? 0 : entry.ticket, gpu);
                if (auto sample = loader_.sample(key, image_request(entry, entry.pixels_only()));
                    sample.status == vui::AsyncImageState::Ready && sample.sufficient) {
                    start_pixels(entry, rstd::move(key), None());
                } else {
                    start_pixels(entry, rstd::move(key), Some(Prepared { None(), rstd::move(result.source), reusable, gpu }));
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
            auto response = co_await fetch_thumbnail_http((*session).clone(), rstd::move(url), rstd::move(headers), control.clone(), cache_enabled, bypass_disk);
            if (response && !control->is_canceled())
                encoded = Some(Arc<Encoded>::make_in(thumbnail_control_memory(), rstd::move(response).unwrap(), ticket));
        }
        inbox->network.lock().unwrap()->push({ ticket, rstd::move(encoded) });
        (void)inbox->wake.request();
    }

    auto find_flight(Ticket ticket) -> Flight * {
        for (auto &flight : flights_)
            if (flight.ticket == ticket)
                return rstd::addressof(flight);
        return nullptr;
    }

    void prune_flights(const Local &local) {
        flights_.retain([&](const Flight &flight) {
            for (const auto &entry : local.entries.as_slice())
                if (entry.flight == Some(flight.ticket))
                    return true;
            if (flight.done)
                return false;
            flight.control->cancel();
            return true;
        });
    }

    auto join_flight(Entry &entry, Local &local) -> Flight * {
        const auto &id = entry.source_id();
        for (auto &flight : flights_) {
            if (flight.accepts(id.as_str(), entry.bypass_disk)) {
                entry.flight = Some(flight.ticket);
                return rstd::addressof(flight);
            }
        }
        if (!http_initialized_ || closing_ || flights_.len() >= flight_limit)
            return nullptr;
        auto ticket = ++local.serial;
        auto control = Arc<ncrequest::RequestControl>::make_in(thumbnail_control_memory());
        auto session = http_ ? Some((*http_).clone()) : None<Arc<ncrequest::Session>>();
        (void)runtime_.spawn(fetch(inbox_.clone(), ticket, String::make(entry.input()), copy_headers(entry.headers()), rstd::move(session), control.clone(), bool(disk_), entry.bypass_disk));
        flights_.push({ ticket, id.clone(), rstd::move(control), None(), false, entry.bypass_disk });
        entry.flight = Some(ticket);
        return nullptr;
    }

    bool room_for_body(const Encoded &incoming) const {
        Vec<const Encoded *> seen;
        auto bytes = vui::Serial(incoming.bytes.len().to_primitive());
        for (const auto &entry : local_.get()->entries.as_slice()) {
            if (!entry.image || !entry.image->prepared || !entry.image->prepared->encoded)
                continue;
            const auto *data = rstd::addressof(**entry.image->prepared->encoded);
            if (data == &incoming)
                return true;
            bool present {};
            for (const auto *old : seen.as_slice())
                if (old == data)
                    present = true;
            if (present)
                continue;
            seen.push(rstd::move(data));
            bytes += data->bytes.len().to_primitive();
        }
        return seen.len() < parked_body_count_limit && bytes <= parked_body_byte_limit;
    }

    void prepare_next(Entry &entry, Local &local) {
        while (!entry.image && !entry.checking && !entry.animating && !entry.frame && !entry.exhausted) {
            if (entry.input().is_empty()) {
                entry.use_next_input();
                continue;
            }
            if (!entry.remote()) {
                if (entry.request.embedded_image(entry.fallback) && reuse_pixels(entry, entry.embedded_key()))
                    break;
                (void)start_source_check(entry);
                break;
            }
            if (!entry.flight && reuse_remote(entry))
                break;
            auto *flight = entry.flight ? find_flight(*entry.flight) : join_flight(entry, local);
            if (!flight || !flight->done)
                break;
            if (!flight->encoded) {
                entry.use_next_input();
                continue;
            }
            auto &body = *flight->encoded;
            if (!room_for_body(*body))
                break;
            const bool reusable = body->version && body->version->fresh();
            const bool gpu = reusable && !entry.fallback;
            auto key = thumbnail_source_key(flight->source_id.clone(), body->generation, gpu);
            start_pixels(entry, rstd::move(key), Some(Prepared { Some(body.clone()), None(), reusable, gpu }));
            entry.flight = None();
        }
    }

    static auto wake_animation(vui::FrameWaker wake, Instant deadline) -> coro<void> {
        const auto now = Instant::now();
        if (now < deadline)
            co_await rstd::async::sleep(deadline - now);
        (void)wake.request();
    }

    void arm_animation(Option<Instant> deadline) {
        if (deadline == animation_deadline_ && animation_timer_ && !animation_timer_->is_finished())
            return;
        if (animation_timer_)
            animation_timer_->abort();
        animation_timer_ = None();
        animation_deadline_ = deadline;
        if (deadline)
            animation_timer_ = Some(runtime_.spawn(wake_animation(inbox_->wake, *deadline)));
    }

    bool start_animation(Entry &entry, bool initial) {
        auto permit = decode_slots_->try_acquire_owned();
        if (!permit)
            return false;
        auto cancel = initial ? ThumbnailCancellation::make() : Some(entry.playback->cancel.clone());
        if (!cancel)
            return false;
        auto prepared = initial ? Some(entry.image->prepared->input()) : None<vui::AsyncImageInput>();
        auto cache = initial && entry.image->prepared->reusable ? loader_.animation_cache(entry.image->key)
                                                                : vui::ImageAnimationCache {};
        auto playback = entry.playback.take();
        const auto ticket = ++local_.get()->serial;
        auto job = runtime_.spawn_blocking([inbox = inbox_.clone(), ticket, initial, prepared = rstd::move(prepared), cache = rstd::move(cache), playback = rstd::move(playback), spec = animation_spec(entry), fps = gif_fps_, working = working_memory_.clone(), stop = cancel->clone(), slot = Some(rstd::move(permit).unwrap())]() mutable {
            AnimationOutcome outcome { .ticket = ticket, .initial = initial };
            if (prepared) {
                auto opened = open_thumbnail_animation(*prepared, spec, rstd::move(working), stop, rstd::move(cache), fps);
                if (opened) {
                    auto result = rstd::move(opened).unwrap();
                    outcome.frame = Some(rstd::move(result.first));
                    outcome.playback = rstd::move(result.playback);
                } else {
                    outcome.error = Some(opened.unwrap_err().stage);
                }
            } else {
                auto frame = playback->advance(fps);
                if (frame)
                    outcome.frame = rstd::move(frame).unwrap();
                if (outcome.frame)
                    outcome.playback = rstd::move(playback);
            }
            // The next owner tick can schedule work as soon as it receives this result.
            (void)slot.take();
            inbox->animated.lock().unwrap()->push(rstd::move(outcome));
            (void)inbox->wake.request();
        });
        if (!job)
            return false;
        entry.animation_ticket = ticket;
        entry.animating = rstd::move(cancel);
        return true;
    }

    void fail_image(Entry &entry, Option<vui::ImageReadStage> stage) {
        using Stage = vui::ImageReadStage;
        if (stage == Some(Stage::Cancelled) && !entry.remote() && !entry.retried_local) {
            auto key = entry.image->key.clone();
            loader_.invalidate(key);
            entry.image = None();
            entry.retried_local = true;
            return;
        }
        if (entry.image && entry.image->prepared && entry.image->prepared->encoded &&
            (stage == Some(Stage::InvalidInput) || stage == Some(Stage::Decode))) {
            const auto &body = *entry.image->prepared->encoded;
            if (body->from_disk && !entry.bypass_disk) {
                finish_disk(body, false);
                if (const auto index = proof_index(entry.image->key.source()); index && network_proofs_[*index].generation == body->generation) {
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

    void drain_animation_results(Local &local, Vec<Notice> &notices) {
        auto done = [&] {
            auto ready = inbox_->animated.lock().unwrap();
            return rstd::exchange(*ready, thumbnail_vector<AnimationOutcome>());
        }();
        for (auto &outcome : done) {
            for (auto &entry : local.entries) {
                if (!entry.animating || entry.animation_ticket != outcome.ticket)
                    continue;
                const bool canceled = entry.animating->cancelled();
                entry.animating = None();
                if (canceled)
                    break;
                if (outcome.initial) {
                    if (outcome.frame) {
                        if (entry.image && entry.image->prepared && entry.image->prepared->encoded)
                            finish_disk(*entry.image->prepared->encoded, true);
                        entry.image = None();
                        entry.frame = rstd::move(outcome.frame);
                        entry.playback = rstd::move(outcome.playback);
                        if (entry.playback) {
                            auto cell = local.animation_images.cell(entry.frame->image);
                            if (cell)
                                entry.animation_image = rstd::rc::make_rc_in<vui::state::Cell<vui::ImageData>>(
                                    thumbnail_control_memory(),
                                    rstd::move(cell).unwrap());
                        }
                        notice(notices, entry);
                    } else {
                        fail_image(entry, outcome.error);
                    }
                } else {
                    entry.playback = rstd::move(outcome.playback);
                    entry.next_frame = rstd::move(outcome.frame);
                    if (!entry.playback)
                        entry.animation_clock.reset();
                }
                break;
            }
        }
    }

    void advance_animations(Local &local, Vec<Notice> &notices) {
        const auto now = Instant::now();
        Option<Instant> deadline;
        for (auto &entry : local.entries) {
            if (!entry.frame)
                continue;
            const bool playing = animation_active_ && entry.playing() && (entry.playback || entry.animating);
            entry.animation_clock.update(now, playing, entry.frame->duration);
            if (entry.next_frame && entry.animation_clock.due(now)) {
                const bool resized = entry.frame->intrinsic_width != entry.next_frame->intrinsic_width ||
                                     entry.frame->intrinsic_height != entry.next_frame->intrinsic_height ||
                                     entry.frame->image.natural_size() != entry.next_frame->image.natural_size();
                entry.frame = entry.next_frame.take();
                entry.animation_clock.presented(now, entry.frame->duration);
                if (entry.animation_image && entry.animation_image.get()->set(entry.frame->image).is_err())
                    entry.animation_image.reset();
                if (resized || !entry.animation_image) {
                    for (const auto &watch : entry.watches)
                        if (watch.playing && *watch.playing)
                            notices.push({ entry.ticket, watch });
                }
            }
            if (playing && !entry.next_frame && entry.playback)
                entry.next_frame = entry.playback->advance_cached(gif_fps_);
            if (const auto due = entry.animation_clock.deadline(); entry.next_frame && due && (!deadline || *due < *deadline)) {
                deadline = due;
            }
        }
        const auto count = local.entries.len();
        if (animation_active_ && count != usize()) {
            auto index = animation_next_ % count;
            for (usize scanned; scanned < count; ++scanned) {
                auto &entry = local.entries[index];
                index = (index + usize(1)) % count;
                if (entry.playback && !entry.animating && !entry.next_frame && entry.playing()) {
                    if (!start_animation(entry, false))
                        break;
                    animation_next_ = index;
                }
            }
        }
        arm_animation(deadline);
    }

    void advance_pixels(Entry &entry, Vec<Notice> &notices) {
        using State = vui::AsyncImageState;
        if (!entry.image || entry.animating)
            return;
        auto &image = *entry.image;
        const bool pixels = entry.pixels_only();
        if (image.pixels_only != pixels) {
            image.lease = lease(entry, image.key, image.prepared ? rstd::addressof(*image.prepared) : nullptr);
            image.pixels_only = pixels;
        }
        auto sample = loader_.sample(image.key, image_request(entry, pixels));
        auto stamp = sample.stamp();
        if (rstd::exchange(image.seen, stamp) != stamp)
            notice(notices, entry);
        switch (sample.status) {
        case State::Ready:
            if (image.prepared && image.prepared->encoded)
                finish_disk(*image.prepared->encoded, true);
            if (image.prepared && (sample.sufficient || sample.error)) {
                image.lease = lease(entry, image.key, nullptr);
                image.prepared = None();
                (void)inbox_->wake.request();
            }
            if (!image.prepared && !sample.sufficient && !sample.error)
                entry.image = None();
            break;
        case State::Absent:
            entry.image = None();
            break;
        case State::Pending:
            if (!image.prepared)
                entry.image = None();
            break;
        case State::Failed:
            if (sample.error == Some(vui::ImageReadStage::Unsupported) && image.prepared) {
                if (start_animation(entry, true))
                    image.lease.reset();
                break;
            }
            fail_image(entry, sample.error);
            break;
        }
    }

  public:
    State(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), inbox_(Arc<Inbox>::make_in(thumbnail_control_memory(), rstd::move(wake))),
          local_cache_(runtime_.clone(), inbox_->wake),
          loader_(runtime_.clone(), Arc<Callback>::make_in(thumbnail_control_memory(), [wake = inbox_->wake] {
                      (void)wake.request();
                  }),
                  { .max_sources = network_proof_limit, .concurrency = worker_limit, .retained_bytes = default_retained_decode_bytes, .opening_concurrency = source_check_limit, .working_allocator = Some(working_memory_.clone()), .decode_slots = Some(decode_slots_.clone()) }) {
        start_cache_work(CacheWork::Open);
    }
    State(const State &) = delete;
    auto operator=(const State &) -> State & = delete;

    ~State() { request_stop(); }

    void request_stop() {
        if (rstd::exchange(closing_, true))
            return;
        local_cache_.request_stop();
        if (animation_timer_)
            animation_timer_->abort();
        for (auto &entry : local_.get()->entries)
            entry.cancel();
        loader_.reset();
        decode_slots_->close();
        for (const auto &flight : flights_.as_slice())
            flight.control->cancel();
        if (http_)
            (*http_)->request_close();
    }

    auto close() -> coro<void> {
        request_stop();
        co_await local_cache_.close();
        if (cache_job_)
            (void)co_await cache_job_.take().unwrap();
        finish_cache_work();
        if (http_)
            (void)co_await (*http_)->close();
        for (auto &job : cache_writes_)
            (void)co_await rstd::move(job);
        cache_writes_.clear();
        if (disk_)
            (void)co_await (*disk_)->close();
    }

    void set_animation_active(bool active) {
        if (rstd::exchange(animation_active_, active) != active)
            (void)inbox_->wake.request();
    }

    void set_preview_options(PreviewQuality quality, u32 gif_fps) {
        gif_fps_ = gif_fps;
        const auto previous = rstd::exchange(quality_, quality);
        if (closing_ || previous == quality)
            return;
        const bool reload_stills = previous == PreviewQuality::Economy || quality == PreviewQuality::Economy;
        if (reload_stills)
            loader_.reset();
        Vec<Notice> notices;
        for (auto &entry : local_.get()->entries) {
            if (!reload_stills && !entry.frame && !entry.animating)
                continue;
            if (entry.animating)
                entry.animating->cancel();
            entry.animating = None();
            entry.playback = None();
            entry.frame = None();
            entry.next_frame = None();
            entry.animation_image.reset();
            entry.animation_clock.reset();
            auto prior = entry.image.take();
            if (prior && prior->prepared)
                start_pixels(entry, rstd::move(prior->key), rstd::move(prior->prepared));
            notice(notices, entry);
        }
        notify(notices.as_slice());
        (void)inbox_->wake.request();
    }

    void set_thumbnail_playing(Rc<bool> playing, bool value) {
        if (rstd::exchange(*playing.get(), value) != value)
            (void)inbox_->wake.request();
    }

    void refresh_network_cache() { start_cache_work(CacheWork::Refresh); }
    void clear_network_cache() { start_cache_work(CacheWork::Clear); }
    void refresh_local_cache() { local_cache_.refresh(); }
    void clear_local_cache() { local_cache_.clear(); }
    void set_local_cache_maximum(u32 maximum) { local_cache_.set_maximum(maximum); }
    auto drain_local_cache() -> Option<LocalThumbnailCacheUpdate> { return local_cache_.drain(); }

    void set_network_cache_maximum(u32 maximum) {
        if (!valid_disk_cache_maximum(maximum))
            return;
        if (network_cache_busy_)
            queued_network_cache_maximum_ = Some(maximum);
        else
            start_cache_work(CacheWork::SetMaximum, maximum);
    }

    auto drain_network_cache() -> Option<NetworkThumbnailCacheUpdate> {
        const NetworkThumbnailCacheView view { network_cache_bytes_, network_cache_maximum_, bool(disk_), network_cache_busy_ };
        const auto result = rstd::exchange(network_cache_notice_, NetworkThumbnailCacheNotice::None);
        if (view == published_network_cache_ && result == NetworkThumbnailCacheNotice::None)
            return None();
        published_network_cache_ = view;
        return Some(NetworkThumbnailCacheUpdate { view, result });
    }

    auto set_retained_decode_bytes(vui::Serial bytes) -> bool {
        if (bytes > maximum_retained_decode_bytes)
            return false;
        loader_.set_retained_bytes(bytes);
        return true;
    }

    void set_surface_generation(Ticket generation) {
        if (rstd::exchange(surface_generation_, generation) == generation)
            return;
        loader_.set_surface_generation(generation);
    }

    void observe_residency(const vui::FrameIdentity &frame, slice<vui::ImageResidentResult> results) {
        loader_.observe_resident(frame.surface_generation, results);
    }

    auto sample_frame(const ThumbnailRequest &request) const -> Option<DecodedThumbnail> {
        const auto &local = *local_.get();
        const auto i = local.index(request);
        if (!i)
            return None();
        const auto &entry = local.entries[*i];
        if (entry.frame)
            return Some(DecodedThumbnail(*entry.frame));
        if (!entry.image)
            return None();
        auto sample = loader_.sample(entry.image->key, image_request(entry, true));
        if (!sample.image)
            return None();
        return Some(DecodedThumbnail { sample.image.take().unwrap(), u32(sample.intrinsic_width), u32(sample.intrinsic_height) });
    }

    auto sample_presentation(const ThumbnailRequest &request) const -> ThumbnailPresentation {
        const auto &local = *local_.get();
        const auto i = local.index(request);
        if (!i)
            return {};
        const auto &entry = local.entries[*i];
        if (entry.frame)
            return { .frame = Some(DecodedThumbnail(*entry.frame)),
                     .animated = bool(entry.playback || entry.animating || entry.next_frame),
                     .animation_image = entry.animation_image.to_const() };
        if (!entry.image)
            return {};
        auto sample = loader_.sample(entry.image->key, image_request(entry, false));
        const auto width = u32(sample.intrinsic_width), height = u32(sample.intrinsic_height);
        if (sample.image)
            return { .frame = Some(DecodedThumbnail { sample.image.take().unwrap(), width, height }) };
        if (sample.resident)
            return { .resident = sample.resident->image, .ticket = sample.resident->ticket, .resident_width = width, .resident_height = height, .bound = sample.resident_bound };
        return {};
    }

    auto watch(const ThumbnailRequest &request, Ticket seen, cx::Action<void()> changed,
               bool accepts_residency, Rc<bool> playing) -> cx::EffectLease {
        if (closing_ || !request.valid())
            return {};
        auto &local = *local_.get();
        auto i = local.index(request);
        if (!i) {
            i = Some(local.entries.len());
            local.entries.push(Entry { .request = request.clone(), .ticket = ++local.serial });
        }
        const auto now = accepts_residency ? sample_presentation(request).seen() : sample_frame(request).map([](DecodedThumbnail value) {
                                                                                                            return value.image.id();
                                                                                                        })
                                                                                       .unwrap_or(0);
        auto &entry = local.entries[*i];
        const auto slot = entry.ticket;
        const auto id = ++local.serial;
        entry.watches.push({ id, changed, rstd::move(playing), !accepts_residency });
        (void)inbox_->wake.request();
        if (seen != now)
            changed();
        return cx::EffectLease([local = local_.downgrade(), wake = inbox_->wake, slot, id] {
            if (auto live = local.upgrade()) {
                (*live).get()->release(slot, id);
                (void)wake.request();
            }
        });
    }

    void drain() {
        if (closing_)
            return;
        local_cache_.advance();
        finish_cache_work();
        if (disk_ && !network_cache_busy_ && (!cache_usage_observed_ || Instant::now() - *cache_usage_observed_ >= Duration::from_millis(u64(500))) &&
            inbox_->disk_changed.exchange(false, Ordering::AcqRel)) {
            start_cache_work(CacheWork::Refresh);
        }
        cache_writes_.retain([](const JoinHandle<void> &job) {
            return !job.is_finished();
        });
        auto &local = *local_.get();
        drain_sources(local);
        auto fetched = [&] {
            auto ready = inbox_->network.lock().unwrap();
            return rstd::exchange(*ready, thumbnail_vector<NetworkOutcome>());
        }();
        for (auto &result : fetched) {
            if (auto *flight = find_flight(result.ticket)) {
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
        for (auto &entry : local.entries) {
            advance_pixels(entry, notices);
            prepare_next(entry, local);
        }
        prune_flights(local);
        notify(notices.as_slice());
    }
};

ThumbnailStore::ThumbnailStore(RuntimeHandle runtime, vui::FrameWaker wake)
    : state_(decltype(state_)::make_in(thumbnail_control_memory(), rstd::move(runtime), rstd::move(wake))) {}

ThumbnailStore::~ThumbnailStore() = default;

void ThumbnailStore::request_stop() { state_->request_stop(); }
auto ThumbnailStore::close() -> coro<void> { return state_->close(); }
void ThumbnailStore::set_animation_active(bool active) { state_->set_animation_active(active); }
void ThumbnailStore::set_preview_options(PreviewQuality quality, u32 gif_fps) { state_->set_preview_options(quality, gif_fps); }
void ThumbnailStore::set_thumbnail_playing(Rc<bool> playing, bool value) { state_->set_thumbnail_playing(rstd::move(playing), value); }
void ThumbnailStore::refresh_network_cache() { state_->refresh_network_cache(); }
void ThumbnailStore::clear_network_cache() { state_->clear_network_cache(); }
void ThumbnailStore::refresh_local_cache() { state_->refresh_local_cache(); }
void ThumbnailStore::clear_local_cache() { state_->clear_local_cache(); }
void ThumbnailStore::set_local_cache_maximum(u32 maximum) { state_->set_local_cache_maximum(maximum); }
auto ThumbnailStore::drain_local_cache() -> Option<LocalThumbnailCacheUpdate> { return state_->drain_local_cache(); }
void ThumbnailStore::set_network_cache_maximum(u32 maximum) { state_->set_network_cache_maximum(maximum); }
auto ThumbnailStore::drain_network_cache() -> Option<NetworkThumbnailCacheUpdate> { return state_->drain_network_cache(); }
auto ThumbnailStore::set_retained_decode_bytes(vui::Serial bytes) -> bool { return state_->set_retained_decode_bytes(bytes); }
void ThumbnailStore::set_surface_generation(Ticket generation) { state_->set_surface_generation(generation); }
void ThumbnailStore::observe_residency(const vui::FrameIdentity &frame, slice<vui::ImageResidentResult> results) { state_->observe_residency(frame, results); }
auto ThumbnailStore::sample_frame(const ThumbnailRequest &request) const -> Option<DecodedThumbnail> { return state_->sample_frame(request); }
auto ThumbnailStore::sample_presentation(const ThumbnailRequest &request) const -> ThumbnailPresentation { return state_->sample_presentation(request); }
auto ThumbnailStore::watch(const ThumbnailRequest &request, Ticket seen, cx::Action<void()> changed,
                           bool accepts_residency, Rc<bool> playing) -> cx::EffectLease { return state_->watch(request, seen, rstd::move(changed), accepts_residency, rstd::move(playing)); }
void ThumbnailStore::drain() { state_->drain(); }

auto thumbnail_item_visible(const cx::LazyLayoutInfo &layout, vui::Index index) -> bool {
    for (const auto &item : layout.visible_items())
        if (item.index == index)
            return true;
    return false;
}

auto thumbnail_watch_keys(ThumbnailStore *store, const ThumbnailRequest &request) -> Option<cx::EffectKeys> {
    if (!store || !request.valid())
        return None();
    return Some(cx::EffectKeys { cx::Key { vui::Serial(reinterpret_cast<rstd::uintptr_t>(store)) },
                                 cx::StableValue<ThumbnailRequest> { request.clone() } });
}

auto inline_thumbnail(ThumbnailStore *store, const ThumbnailRequest &request) -> Option<DecodedThumbnail> {
    auto keys = thumbnail_watch_keys(store, request);
    if (!keys)
        return None();
    const auto revision = cx::state(vui::Serial {});
    (void)cx::snapshot(revision.value());
    auto frame = store->sample_frame(request);
    const auto seen = frame ? frame->image.id() : 0;
    cx::effect(rstd::move(keys).unwrap(), [store, request = request.clone(), seen, revision](cx::CommittedContext &) {
        return store->watch(request, seen, cx::Action<void()> { [revision] {
                                (void)revision.update([](vui::Serial value) {
                                    return value + 1;
                                });
                            } });
    });
    return frame;
}

auto with_thumbnail(ThumbnailStore *store, const ThumbnailRequest &request, const ThumbnailContent &content,
                    Option<ThumbnailViewport> viewport)
    -> cx::Element {
    const auto slot = cx::Key { "thumbnail-content"_str };
    auto watch_keys = thumbnail_watch_keys(store, request);
    if (!watch_keys)
        return content.compose(slot, ThumbnailPresentation {});
    auto frame = store->sample_presentation(request);
    const auto revision = cx::state(vui::Serial {});
    (void)cx::snapshot(revision.value());
    const auto changed = [revision] {
        (void)revision.update([](vui::Serial n) {
            return n + 1;
        });
    };
    const auto seen = frame.seen();
    const auto visibility = *cx::require(cx::remember_ref<Rc<bool>>([visible = !viewport] {
                                             return rstd::rc::make_rc<bool>(visible);
                                         }).get());
    if (viewport && frame.animated) {
        if (!*visibility)
            frame.animation_image.reset();
        const auto layout = viewport->scroll.layout_info_value().unwrap();
        cx::effect({ cx::Key { layout.graph().id() }, cx::Key { vui::Serial(viewport->index) }, cx::Key { vui::Serial(reinterpret_cast<rstd::uintptr_t>(store)) } },
                   [store, visibility, changed, layout, item = *viewport](cx::CommittedContext &) -> cx::ComposeResult<cx::EffectLease> {
                       const auto update = [store, visibility, changed, item] {
                           const auto info = item.scroll.current_layout_info();
                           const bool visible = info && thumbnail_item_visible(*info, item.index);
                           if (visible != *visibility) {
                               store->set_thumbnail_playing(visibility, visible);
                               changed();
                           }
                       };
                       auto subscription = layout.graph().watch(layout, [update](vui::state::Invalidation) {
                           update();
                       });
                       if (!subscription)
                           return Err(cx::state_error(subscription.unwrap_err()));
                       update();
                       return Ok(cx::EffectLease([watch = rstd::move(subscription).unwrap()]() mutable {
                           watch.disconnect();
                       }));
                   });
    }
    cx::effect(rstd::move(watch_keys).unwrap(),
               [store, request = request.clone(), seen, changed, visibility](cx::CommittedContext &) {
                   return store->watch(request, seen, cx::Action<void()> { changed }, true, visibility);
               });
    return content.compose(slot, rstd::move(frame));
}

auto thumbnail_artwork(ThumbnailPresentation frame, vui::ImageFit fit) -> cx::Element {
    if (frame.frame) {
        auto artwork = cx::image(rstd::move(frame.frame).unwrap().image, fit);
        if (!frame.animation_image)
            return artwork;
        const auto source = frame.animation_image->value();
        // A retained element can outlive its store subscription during remount.
        return cx::observe_node(rstd::move(artwork), source, [owner = rstd::move(frame.animation_image)](vui::StateUpdateContext &update, vui::UiId target, const vui::ImageData &image) {
            return update.document().set_image(target, Some(vui::ImageData(image)));
        });
    }
    if (frame.resident.valid())
        return cx::resident_image(frame.resident, frame.ticket, fit);
    return {};
}

auto thumbnail(ThumbnailStore *store, const ThumbnailRequest &request, cx::Element placeholder,
               vui::ImageFit fit, Option<vui::Size> extent, Option<ThumbnailViewport> viewport) -> cx::Element {
    return with_thumbnail(store, request, ThumbnailContent { [placeholder, fit, extent](ThumbnailPresentation frame) -> cx::Element {
                              if (!frame.frame && !frame.resident.valid())
                                  return placeholder;
                              const bool pending = !frame.frame && !frame.bound;
                              auto artwork = thumbnail_artwork(rstd::move(frame), fit);
                              if (extent)
                                  artwork = rstd::move(artwork).modifier(cx::Modifier {}.size(*extent));
                              artwork = rstd::move(artwork).hit_test_visible(false);
                              if (pending)
                                  return cx::stack({ placeholder, rstd::move(artwork) });
                              return artwork;
                          } },
                          rstd::move(viewport));
}

auto thumbnail(ThumbnailStore *store, ref<str> preview, ref<str> fallback_image,
               vui::Scalar pixel_extent, cx::Element placeholder,
               vui::ImageFit fit, Option<vui::Size> extent,
               slice<ThumbnailHttpHeader> headers)
    -> cx::Element {
    const auto request = ThumbnailRequest::from_sources(preview, fallback_image, pixel_extent, headers);
    return thumbnail(store, request, rstd::move(placeholder), fit, extent);
}
} // namespace waywallen::vui_ui
