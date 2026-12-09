#include <algorithm>
#include <cmath>
#include <limits>

#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import waywallen.plugin.audio_clock;

using namespace rstd::prelude;
using rstd::time::Duration;
using rstd::time::Instant;
using waywallen::plugin::AudioClockSmoother;

namespace
{
constexpr auto kCallback48k  = 1024.0 / 48000.0;
constexpr auto kCallback441k = 1024.0 / 44100.0;

// Run a quantised device clock (position only moves once per callback) through the
// smoother at a fixed frame rate and return the worst frame-interval error.
auto max_frame_error(double fps, double callback_period, int frames) -> double {
    AudioClockSmoother smoother;
    const auto         start    = Instant::now();
    double             previous = 0.0;
    double             worst    = 0.0;
    const auto         frame    = 1.0 / fps;

    for (int i = 0; i < frames; ++i) {
        const auto time = i * frame;
        const auto raw  = std::floor(time / callback_period) * callback_period;
        const auto out  = smoother.sample_at(raw, 1.0, start + Duration::from_secs_f64(time));
        if (i > 5) worst = std::max(worst, std::fabs((out - previous) - frame));
        previous = out;
    }
    return worst;
}
} // namespace

TEST(AudioClock, StaysWithinFrameBudgetForCommonRates) {
    for (const double fps : { 24.0, 30.0, 60.0, 120.0 }) {
        for (const double callback : { kCallback48k, kCallback441k }) {
            // The raw clock moves in 21-23 ms steps; the smoothed output must stay well
            // inside one frame period instead of inheriting that step.
            EXPECT_LT(max_frame_error(fps, callback, 240), 0.0025)
                << "fps=" << fps << " callback=" << callback;
        }
    }
}

TEST(AudioClock, CapsCorrectionPerSample) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    EXPECT_NEAR(smoother.sample_at(0.0, 1.0, start), 0.0, 1e-9);

    // Predicted 33.33 ms, raw 80 ms: the 10 % gain would ask for 4.7 ms, but the cap is
    // 2 ms (the elapsed-time cap is 8.3 ms here, so the fixed cap wins).
    const auto out = smoother.sample_at(0.08, 1.0, start + Duration::from_secs_f64(1.0 / 30.0));
    EXPECT_NEAR(out, 1.0 / 30.0 + 0.002, 1e-6);
}

TEST(AudioClock, CapsCorrectionByElapsedTime) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    EXPECT_NEAR(smoother.sample_at(0.0, 1.0, start), 0.0, 1e-9);

    const auto first  = smoother.sample_at(0.08, 1.0, start + Duration::from_millis(u64(33)));
    const auto second = smoother.sample_at(0.0805, 1.0, start + Duration::from_millis(u64(34)));

    // The second sample is only 1 ms after the first, so it may correct at most 0.25 ms
    // even though the remaining error is still large.
    EXPECT_LE(std::fabs(second - (first + 0.001)), 0.00025 + 1e-9);
}

TEST(AudioClock, SnapsOnlyBeyondTheDiscontinuityBound) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    EXPECT_NEAR(smoother.sample_at(0.0, 1.0, start), 0.0, 1e-9);

    const auto small = smoother.sample_at(0.09, 1.0, start + Duration::from_millis(u64(16)));
    EXPECT_LT(small, 0.09); // 90 ms error is corrected gradually, not snapped

    const auto big = smoother.sample_at(0.5, 1.0, start + Duration::from_millis(u64(32)));
    EXPECT_NEAR(big, 0.5, 1e-9); // 500 ms error is a seek/loop: snap
}

TEST(AudioClock, ConvergesOnASteadyOffset) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    smoother.sample_at(0.0, 1.0, start);

    double out = 0.0;
    for (int i = 1; i <= 60; ++i) {
        const auto time = i / 60.0;
        out = smoother.sample_at(time + 0.02, 1.0, start + Duration::from_secs_f64(time));
    }
    EXPECT_NEAR(out, 1.0 + 0.02, 0.002);
}

TEST(AudioClock, FollowsPlaybackRateChanges) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    smoother.sample_at(0.0, 1.0, start);

    // 1.5x playback: the raw clock and the predicted clock both advance faster; the
    // smoother must not treat that as a discontinuity.
    double out = 0.0;
    for (int i = 1; i <= 120; ++i) {
        const auto time = i / 60.0;
        out = smoother.sample_at(time * 1.5, 1.5, start + Duration::from_secs_f64(time));
    }
    EXPECT_NEAR(out, 2.0 * 1.5, 0.01);
}

TEST(AudioClock, ResetReprimesOnNextSample) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    smoother.sample_at(0.0, 1.0, start);
    smoother.reset();
    EXPECT_NEAR(smoother.sample_at(9.0, 1.0, start + Duration::from_millis(u64(16))), 9.0, 1e-9);
}

TEST(AudioClock, HandlesInvalidInputs) {
    AudioClockSmoother smoother;
    const auto         start = Instant::now();
    const auto         nan   = std::numeric_limits<double>::quiet_NaN();

    EXPECT_TRUE(std::isnan(smoother.sample_at(nan, 1.0, start)));
    EXPECT_NEAR(smoother.sample_at(3.0, 1.0, start), 3.0, 1e-9);

    // A zero/negative rate is treated as normal playback.
    smoother.reset();
    smoother.sample_at(0.0, 1.0, start);
    EXPECT_NEAR(smoother.sample_at(0.1, 0.0, start + Duration::from_millis(u64(100))), 0.1, 1e-6);
}
