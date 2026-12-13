#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import wavsen.video;
import waywallen.video.playback_events;

using namespace rstd::prelude;
using rstd::time::Duration;
using rstd::time::Instant;
using wavsen::video::NextFrame;
using waywallen::video::PlaybackEvents;

TEST(PlaybackEvents, RequiresExplicitOptInAndAnActualFrame) {
    PlaybackEvents legacy(nullptr);
    legacy.submitted();
    EXPECT_FALSE(legacy.enabled());
    EXPECT_FALSE(legacy.completes(NextFrame::Looped));
    EXPECT_FALSE(legacy.completes(NextFrame::Eof));
    EXPECT_FALSE(PlaybackEvents("0").enabled());
    EXPECT_FALSE(PlaybackEvents("10").enabled());

    PlaybackEvents playback("1");
    EXPECT_TRUE(playback.enabled());
    EXPECT_FALSE(playback.completes(NextFrame::Eof));
    playback.submitted();
    EXPECT_FALSE(playback.completes(NextFrame::Ok));
    EXPECT_TRUE(playback.completes(NextFrame::Looped));
    EXPECT_TRUE(playback.completes(NextFrame::Eof));
}

TEST(PlaybackEvents, CountsEachPlaythroughOnceAcrossLoopChangesAndReopens) {
    PlaybackEvents playback("1");
    const auto     now = Instant::now();
    playback.submitted();
    playback.begin(NextFrame::Eof, None(), now, 1.0);
    EXPECT_TRUE(playback.finish() == NextFrame::Eof);
    EXPECT_EQ(playback.sequence(), 1u);
    EXPECT_FALSE(playback.completes(NextFrame::Eof));
    EXPECT_FALSE(playback.completes(NextFrame::Looped));
    playback.submitted();
    playback.begin(NextFrame::Looped, None(), now, 1.0);
    playback.reopen();
    EXPECT_FALSE(playback.pending());
    EXPECT_FALSE(playback.completes(NextFrame::Eof));
    playback.submitted();
    playback.begin(NextFrame::Looped, None(), now, 1.0);
    EXPECT_TRUE(playback.finish() == NextFrame::Looped);
    EXPECT_EQ(playback.sequence(), 2u);
}

TEST(PlaybackEvents, PausesAndRescalesFinalFrame) {
    PlaybackEvents playback("1");
    const auto     start = Instant::now();
    const auto     at    = [start](unsigned ms) {
        return start + Duration::from_millis(u64(ms));
    };
    playback.submitted();
    playback.begin(NextFrame::Looped, Some(at(500)), start, 1.0);
    EXPECT_TRUE(playback.update(at(250), true, 1.0).is_none());
    EXPECT_TRUE(playback.update(at(750), true, 2.0).is_none());
    EXPECT_TRUE(playback.pending());
    auto deadline = playback.update(at(1000), false, 2.0);
    ASSERT_TRUE(deadline.is_some());
    EXPECT_TRUE(*deadline == at(1125));
    EXPECT_TRUE(playback.update(at(1125), false, 2.0).is_none());
    EXPECT_TRUE(playback.finish() == NextFrame::Looped);
}
