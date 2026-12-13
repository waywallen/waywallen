export module waywallen.video.playback_events;

import rstd;
import wavsen.video;

using namespace rstd::prelude;
using rstd::time::Duration;
using rstd::time::Instant;
using wavsen::video::NextFrame;

export namespace waywallen::video
{
class PlaybackEvents {
public:
    explicit PlaybackEvents(const char* setting)
        : enabled_(setting && setting[0] == '1' && setting[1] == '\0') {}

    bool enabled() const { return enabled_; }
    void submitted() { playing_ = enabled_; }
    void reopen() {
        playing_ = false;
        pending_ = None();
    }

    bool completes(NextFrame status) const {
        return playing_ && (status == NextFrame::Looped || status == NextFrame::Eof);
    }

    // Keep the first frame of the next loop queued until the final frame expires.
    void begin(NextFrame status, Option<Instant> deadline, Instant now, double rate) {
        playing_   = false;
        pending_   = Some(status);
        updated_   = now;
        rate_      = rate;
        remaining_ = deadline && *deadline > now ? (*deadline - now).as_secs_f64() * rate : 0.0;
    }

    auto pending() const -> bool { return pending_.is_some(); }

    auto update(Instant now, bool paused, double rate) -> Option<Instant> {
        if (! pending_) return None();
        remaining_ -= (now - updated_).as_secs_f64() * rate_;
        updated_ = now;
        rate_    = paused ? 0.0 : rate;
        if (paused || remaining_ <= 0.0) return None();
        return Some(now + Duration::from_secs_f64(remaining_ / rate));
    }

    auto finish() -> NextFrame {
        ++sequence_;
        return pending_.take().unwrap();
    }

    auto sequence() const -> rstd::uint64_t { return sequence_; }

private:
    bool              enabled_;
    bool              playing_ {};
    Option<NextFrame> pending_;
    rstd::uint64_t    sequence_ {};
    Instant           updated_ {};
    double            rate_ {};
    double            remaining_ {};
};
} // namespace waywallen::video
