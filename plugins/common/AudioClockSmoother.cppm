export module waywallen.plugin.audio_clock;

import rstd;

export namespace waywallen::plugin
{

// The audio device reports its playback position once per output callback
// (PulseAudio/PipeWire typically every ~21 ms at 48 kHz). The video renderer feeds that
// position to wavsen's PTS presenter as its external clock, so with audio enabled every
// frame deadline inherits the callback quantisation: frame intervals alternate instead of
// staying at one frame period (issue #385 measured 21-46 ms instead of 33 ms at 30 fps).
//
// Advance with the wall clock and correct towards the reported position by a bounded
// amount per sample. The output is smooth even when the reported position only moves in
// 21 ms steps, and a late callback cannot make the clock jump.
class AudioClockSmoother {
public:
    // Beyond these bounds the position is a seek, a loop wrap or the first sample after
    // a pause: snap instead of correcting gradually.
    double max_discontinuity { 0.1 };
    // Fraction of the remaining error corrected per sample.
    double correction_gain { 0.1 };
    // Upper bound for the correction applied by a single sample, in seconds.
    // 2 ms is roughly a quarter of a 120 fps frame: enough to follow the 21 ms device
    // quantisation without making the clock audibly jump.
    double max_correction { 0.002 };
    // Fraction of the elapsed time the correction may consume, so tightly repeated
    // samples (a drop loop or a seek retry) cannot apply the full cap back to back.
    double max_correction_rate { 0.25 };

    void reset() { primed_ = false; }

    auto sample(double raw_seconds, double playback_rate) -> double {
        return sample_at(raw_seconds, playback_rate, rstd::time::Instant::now());
    }

    auto sample_at(double raw_seconds, double playback_rate, rstd::time::Instant now) -> double {
        if (! rstd::f64(raw_seconds).is_finite()) {
            reset();
            return raw_seconds;
        }
        if (! (playback_rate > 0.0) || ! rstd::f64(playback_rate).is_finite()) playback_rate = 1.0;
        if (! primed_) {
            primed_   = true;
            smoothed_ = raw_seconds;
            last_now_ = now;
            return smoothed_;
        }
        auto elapsed = (now - last_now_).as_secs_f64();
        if (! (elapsed > 0.0)) elapsed = 0.0;
        last_now_            = now;
        const auto predicted = smoothed_ + elapsed * playback_rate;
        const auto error     = raw_seconds - predicted;
        if (error > max_discontinuity || error < -max_discontinuity) {
            smoothed_ = raw_seconds;
            return smoothed_;
        }
        auto       correction = error * correction_gain;
        auto       cap        = max_correction;
        const auto rate_cap   = elapsed * max_correction_rate;
        if (rate_cap < cap) cap = rate_cap;
        if (correction > cap) correction = cap;
        if (correction < -cap) correction = -cap;
        smoothed_ = predicted + correction;
        return smoothed_;
    }

private:
    bool                primed_ { false };
    double              smoothed_ { 0.0 };
    rstd::time::Instant last_now_ {};
};

} // namespace waywallen::plugin
