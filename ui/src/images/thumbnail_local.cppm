export module waywallen.vui_ui:images.thumbnail_local;
import :images.thumbnail_cache;
import :images.thumbnail_disk;
import :images.thumbnail_jpeg;
import :images.thumbnail_request;
import :images.thumbnail_timeline;
import :images.thumbnail_video;
import :settings.disk_cache_preferences;
import licache;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::alloc::SharedAllocator;
using rstd::async::JoinHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::bytes::Bytes;
using rstd::bytes::BytesMut;
using rstd::string::SmallStr;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;

namespace waywallen::vui_ui {
namespace {
auto cacheable_thumbnail(const vui::DecodedImage &frame, vui::Index extent, bool video) -> bool {
    // Even an unscaled video frame is expensive to extract again.
    if (video)
        return frame.image.width() <= extent && frame.image.height() <= extent &&
               frame.intrinsic_width == frame.image.width() && frame.intrinsic_height == frame.image.height();
    return frame.intrinsic_width >= frame.image.width() && frame.intrinsic_height >= frame.image.height() &&
           (frame.intrinsic_width > extent || frame.intrinsic_height > extent) &&
           (frame.image.width() == extent || frame.image.height() == extent);
}

auto thumbnail_dimensions(const vui::DecodedImage &frame) -> Bytes {
    auto bytes = BytesMut::with_capacity(usize(16));
    for (auto value : { frame.intrinsic_width, frame.intrinsic_height, frame.image.width(), frame.image.height() }) {
        const auto field = u32(value).to_le_bytes();
        bytes.put_slice(field.as_slice());
    }
    return bytes.freeze();
}

auto read_local_frame(const licache::Snapshot &item, const vui::ImageDecodeSpec &spec, SharedAllocator working, bool video)
    -> Option<vui::DecodedImage> {
    if (item.length > u64(thumbnail_byte_limit.to_primitive()) || item.metadata.len() != usize(16))
        return None();
    const auto values = item.metadata.as_slice();
    auto dimension = [&](unsigned offset) {
        rstd::array<u8, 4> field {};
        for (usize i; i < field.len(); ++i)
            field[i] = values[usize(offset) + i];
        return u32::from_le_bytes(field).to_primitive();
    };
    auto bytes = item.read_all();
    if (!bytes)
        return None();
    auto frame = vui::ImageReader::decode_frame(rstd::move(bytes).unwrap(), spec, rstd::move(working));
    if (!frame || frame->intrinsic_width != dimension(8) || frame->intrinsic_height != dimension(12) ||
        frame->image.width() != frame->intrinsic_width || frame->image.height() != frame->intrinsic_height)
        return None();
    frame->intrinsic_width = dimension(0);
    frame->intrinsic_height = dimension(4);
    if (!cacheable_thumbnail(*frame, spec.max_width, video))
        return None();
    return rstd::move(frame).ok();
}
} // namespace

class LocalThumbnailCache {
    using Notice = LocalThumbnailCacheNotice;
    using Lookup = vui::AsyncImageCacheLookup;
    using Database = licache::Database;
    enum class Work { Open,
                      Refresh,
                      SetMaximum,
                      Clear };
    struct Outcome {
        Option<Database> disk;
        u32 maximum;
        Notice notice {};
    };
    struct Shared {
        RuntimeHandle runtime;
        vui::FrameWaker wake;
        Mutex<Option<Outcome>> outcome;
        Mutex<Vec<JoinHandle<void>>> writes;
        Mutex<empty> observing;
        Atomic<u64> epoch { u64() };
        Atomic<u64> bytes { u64() };

        Shared(RuntimeHandle handle, vui::FrameWaker waker) : runtime(rstd::move(handle)), wake(rstd::move(waker)) {}

        bool observe(const Database &disk) const {
            [[maybe_unused]] auto guard = observing.lock().unwrap();
            auto usage = disk.usage();
            if (!usage)
                return false;
            if (bytes.exchange(usage->total_bytes(), Ordering::AcqRel) != usage->total_bytes())
                (void)wake.request();
            return true;
        }
    };
    struct Source {
        struct Read {
            Option<vui::DecodedImage> hit;
            Option<u64> generation;
        };

        Arc<Shared> shared;
        Database disk;
        SmallStr key;
        u64 epoch;
        vui::Index extent;

        auto clone() const -> Source { return { shared.clone(), disk.clone(), key.clone(), epoch, extent }; }
        bool current() const { return epoch == shared->epoch.load(Ordering::Acquire); }

        void save(const vui::DecodedImage &frame, u64 generation) const {
            if (!cacheable_thumbnail(frame, extent, false))
                return;
            auto writes = shared->writes.lock().unwrap();
            writes->retain([](const JoinHandle<void> &job) {
                return !job.is_finished();
            });
            // Each pending job owns at most one 512 x 512 pixel buffer and one JPEG buffer.
            if (writes->len() >= usize(2) || !current())
                return;
            auto pending = shared->runtime.spawn_blocking([source = clone(), frame, generation]() mutable {
                if (!source.current())
                    return;
                auto bytes = encode_thumbnail_jpeg(frame.image);
                if (!bytes || !source.current())
                    return;
                (void)source.disk.put(rstd::move(source.key), generation, bytes.take().unwrap(), thumbnail_dimensions(frame));
                source.shared->observe(source.disk);
            });
            if (pending)
                writes->push(rstd::move(pending).unwrap());
        }

        auto read(const vui::ImageDecodeSpec &spec, SharedAllocator working, bool video) const -> Read {
            if (spec.max_width != extent || spec.max_height != extent ||
                spec.cover || spec.allow_gif_first_frame || !current())
                return {};
            auto found = disk.lookup(key);
            if (!found)
                return {};
            for (const auto &item : found->candidates.as_slice()) {
                auto hit = read_local_frame(item, spec, working.clone(), video);
                if (!current())
                    break;
                if (hit)
                    return { .hit = rstd::move(hit) };
                (void)disk.erase(item.id);
            }
            if (!found->candidates.is_empty()) {
                found->candidates.clear();
                shared->observe(disk);
            }
            if (!found->writable || !current())
                return {};
            return { .generation = Some(found->generation) };
        }
    };

    Arc<Shared> shared_;
    Option<Database> disk_;
    Option<JoinHandle<void>> job_;
    LocalThumbnailCacheView published_;
    u32 maximum_ { local_cache_default_mib };
    Option<u32> queued_maximum_;
    Notice notice_ {};
    bool closing_ {}, paused_ {};

    static void run(const Arc<Shared> &shared, Work work, Outcome result, u32 value) {
        if (work == Work::Open) {
            result.maximum = read_local_cache_preference().unwrap_or(local_cache_default_mib);
            if (auto root = open_thumbnail_disk_dir("local-thumbnails-v1"_str))
                result.disk = Database::open_in(rstd::move(root->dir), rstd::move(root->path), vui::image_allocator(vui::ImageMemoryKind::Control), { .max_bytes = thumbnail_disk_capacity(result.maximum), .max_idle_seconds = u64(30 * 86400) }).ok();
        } else if (!result.disk) {
            result.notice = Notice::Failed;
        } else if (work == Work::Clear) {
            result.notice = result.disk->clear() ? Notice::Cleared : Notice::Failed;
        } else if (work == Work::SetMaximum) {
            if (result.disk->set_maximum(thumbnail_disk_capacity(value))) {
                result.maximum = value;
                if (!save_local_cache_preference(value))
                    result.notice = Notice::Failed;
            } else
                result.notice = Notice::Failed;
        }
        if (result.disk && !shared->observe(*result.disk))
            result.notice = Notice::Failed;
        *shared->outcome.lock().unwrap() = Some(rstd::move(result));
        (void)shared->wake.request();
    }

    void start(Work work, u32 value = {}) {
        if (closing_ || job_)
            return;
        paused_ = work == Work::Clear || (work == Work::SetMaximum && value == u32());
        if (paused_)
            shared_->epoch.fetch_add(u64(1), Ordering::AcqRel);
        Outcome current { disk_ ? Some(disk_->clone()) : None<Database>(), maximum_ };
        auto job = shared_->runtime.spawn_blocking([shared = shared_.clone(), work, current = rstd::move(current), value]() mutable {
            run(shared, work, rstd::move(current), value);
        });
        if (job)
            job_ = Some(rstd::move(job).unwrap());
        else {
            paused_ = false;
            notice_ = Notice::Failed;
        }
        (void)shared_->wake.request();
    }

    auto source(ref<str> identity, vui::Index extent) const -> Option<Source> {
        if (!disk_ || closing_ || paused_ || maximum_ == u32())
            return None();
        auto name = rstd::format("jpeg-v1:{}:{}", extent, identity);
        return Some(Source { shared_.clone(), disk_->clone(), SmallStr::make_in(name.as_str(), disk_->allocator().clone()), shared_->epoch.load(Ordering::Acquire), extent });
    }

  public:
    LocalThumbnailCache(RuntimeHandle runtime, vui::FrameWaker wake)
        : shared_(Arc<Shared>::make_in(vui::image_allocator(vui::ImageMemoryKind::Control), rstd::move(runtime), rstd::move(wake))) {
        start(Work::Open);
    }

    auto lookup(ref<str> identity, vui::Index extent) const -> Option<Box<vui::AsyncImageSource::Lookup>> {
        auto cache = source(identity, extent);
        if (!cache)
            return None();
        return Some(Box<vui::AsyncImageSource::Lookup>::make(
            [cache = cache.take().unwrap()](const vui::ImageDecodeSpec &spec, SharedAllocator working) -> Lookup {
                auto result = cache.read(spec, rstd::move(working), false);
                if (!result.generation)
                    return { .hit = rstd::move(result.hit) };
                return { .store = Some(Box<Lookup::Store>::make([source = cache.clone(), generation = *result.generation](const vui::DecodedImage &frame) {
                             source.save(frame, generation);
                         })) };
            }));
    }

    auto video_decoder(ref<str> identity, vui::Index extent, Arc<LocalThumbnailSource> local) const -> Box<vui::AsyncImageSource::Decode> {
        auto cache = local->reusable() ? source(identity, extent) : None<Source>();
        return Box<vui::AsyncImageSource::Decode>::make(
            [cache = rstd::move(cache), local = rstd::move(local)](const vui::AsyncImageInput &, const vui::ImageDecodeSpec &spec, SharedAllocator working, const vui::AsyncImageCancellation &cancel) -> Result<vui::DecodedImage, vui::ImageReadError> {
                Option<licache::PreparedFile> prepared;
                if (cache) {
                    auto result = cache->read(spec, working.clone(), true);
                    if (result.hit)
                        return Ok(result.hit.take().unwrap());
                    if (result.generation && !cancel.cancelled())
                        prepared = cache->disk.prepare_file(cache->key.clone(), {}, *result.generation, u64(thumbnail_byte_limit.to_primitive())).ok();
                }
                auto frame = video_preview(local->video_path.as_path(), prepared, spec, rstd::move(working), cancel);
                if (prepared) {
                    if (frame && cache->current() && !cancel.cancelled() && local->validate() && cacheable_thumbnail(*frame, cache->extent, true))
                        (void)prepared->commit(thumbnail_dimensions(*frame));
                    else
                        (void)prepared->abort();
                    cache->shared->observe(cache->disk);
                }
                return frame;
            });
    }

    void refresh() { start(Work::Refresh); }
    void clear() { start(Work::Clear); }
    void set_maximum(u32 maximum) {
        if (!valid_disk_cache_maximum(maximum))
            return;
        if (job_)
            queued_maximum_ = Some(maximum);
        else
            start(Work::SetMaximum, maximum);
    }

    void advance() {
        if (!job_)
            return;
        auto result = shared_->outcome.lock().unwrap()->take();
        if (!result)
            return;
        job_ = None();
        paused_ = false;
        disk_ = rstd::move(result->disk);
        maximum_ = result->maximum;
        notice_ = result->notice;
        if (auto maximum = queued_maximum_.take())
            start(Work::SetMaximum, *maximum);
    }

    auto drain() -> Option<LocalThumbnailCacheUpdate> {
        LocalThumbnailCacheView view { shared_->bytes.load(Ordering::Acquire), maximum_, bool(disk_), bool(job_) };
        const auto notice = rstd::exchange(notice_, Notice::None);
        if (published_ == view && notice == Notice::None)
            return None();
        published_ = view;
        return Some(LocalThumbnailCacheUpdate { view, notice });
    }

    void request_stop() {
        if (rstd::exchange(closing_, true))
            return;
        shared_->epoch.fetch_add(u64(1), Ordering::AcqRel);
    }

    auto close() -> coro<void> {
        request_stop();
        if (job_) {
            (void)co_await rstd::move(*job_);
            advance();
        }
        auto jobs = rstd::exchange(*shared_->writes.lock().unwrap(), Vec<JoinHandle<void>> {});
        for (auto &job : jobs)
            (void)co_await rstd::move(job);
        if (disk_) {
            disk_->request_close();
            auto job = shared_->runtime.spawn_blocking([disk = disk_->clone()] {
                (void)disk.close();
            });
            if (job)
                (void)co_await rstd::move(job).unwrap();
        }
    }
};
} // namespace waywallen::vui_ui
