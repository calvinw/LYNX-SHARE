// calvinw/LYNX-SHARE remote-api-ui: live listening's capture (core/LiveListen.h) and the Audio logger's post-fader
// position and newest-frames copy (core/RollingAudioLog.h). The audio thread is played by the test: frames pushed
// in sub-blocks, each followed by its endSubBlock, as AudioEngine's device callback does.

#include "core/LiveListen.h"
#include "core/MarkerPlan.h"
#include "core/RollingAudioLog.h"

namespace listentests
{
// a stream whose sample i is i (left) and -i (right): any frame missing, doubled or out of order shows
struct Feeder
{
    lynx::LiveListen& listen;
    std::int64_t next = 0;
    double tick = 0.0;
    void block (int n, double tps, bool songMode, double loopEnd, double wrapTo, bool playing = true, int latency = 0, std::uint32_t jumps = 0)
    {
        std::vector<float> l ((std::size_t) n), r ((std::size_t) n);
        for (int i = 0; i < n; ++i)
        {
            l[(std::size_t) i] = (float) (next + i);
            r[(std::size_t) i] = -(float) (next + i);
        }
        // the engine's split: a sub-block ends at the loop's end
        auto rest = n;
        auto at = 0;
        while (rest > 0)
        {
            auto part = rest;
            auto wrapped = false;
            if (songMode && playing)
            {
                const auto until = lynx::transportSamplesUntil (tick, loopEnd, tps, part);
                if (until <= part && tick + until * tps >= loopEnd - lynx::transportTickEpsilon)
                {
                    part = until;
                    wrapped = true;
                }
            }
            // pushed in two chunks, as the renderer's pieces
            const auto half = part / 2;
            listen.pushMaster (l.data() + at, r.data() + at, half);
            listen.pushMaster (l.data() + at + half, r.data() + at + half, part - half);
            lynx::LiveListen::SubBlock b;
            b.frames = part;
            b.playing = playing;
            b.startTick = tick;
            b.tps = tps;
            b.songMode = songMode;
            b.looping = songMode;
            b.regionOn = songMode;
            b.loopEnd = loopEnd;
            b.wrapTo = wrapTo;
            b.wrappedAtEnd = wrapped;
            b.userJumps = jumps;
            b.latency = latency;
            if (playing)
                tick = wrapped ? wrapTo : tick + part * tps;
            b.endTick = tick;
            listen.endSubBlock (b);
            at += part;
            rest -= part;
        }
        next += n;
    }
};

bool consecutive (const std::vector<float>& l, const std::vector<float>& r)
{
    for (std::size_t i = 1; i < l.size(); ++i)
        if (l[i] != l[i - 1] + 1.0f || r[i] != -l[i])
            return false;
    return ! l.empty();
}
} // namespace listentests

TEST (live_listen_song_loop_passes_are_exact)
{
    using namespace lynx;
    // a loop of 1000 ticks at 0.75 ticks per sample: 1333.33 samples a pass; blocks of 441 never line up with it
    for (const auto passes : { 1, 2, 3 })
    {
        LiveListen listen;
        listentests::Feeder f { listen };
        f.tick = 4000.0 + 300.0; // (in the middle of the loop 4000..5000)
        LiveListen::Request rq;
        rq.passes = passes;
        rq.maxFrames = 48000;
        rq.maxWaitFrames = 48000;
        CHECK (listen.arm (rq, 50000));
        CHECK (! listen.arm (rq, 50000)); // (busy)
        std::vector<std::int64_t> wrapFrames; // the stream values right after each wrap, as the feeder makes them
        for (int k = 0; k < 40 && listen.state() != LiveListen::State::complete; ++k)
        {
            const auto before = f.tick;
            const auto from = f.next;
            f.block (441, 0.75, true, 5000.0, 4000.0);
            if (f.tick < before)
                wrapFrames.push_back (from + (std::int64_t) std::ceil ((5000.0 - before - transportTickEpsilon) / 0.75));
        }
        CHECK (listen.state() == LiveListen::State::complete);
        std::vector<float> l, r;
        CHECK (listen.take (l, r));
        CHECK (listentests::consecutive (l, r));
        const auto res = listen.progress();
        CHECK (res.passesDone == passes);
        CHECK (res.loopKind == LiveListen::LoopKind::loopRegion);
        // it began at a wrap after the first block (the partial pass dropped) and ended at the wrap `passes` later
        auto first = -1;
        for (std::size_t k = 0; k < wrapFrames.size(); ++k)
            if ((float) wrapFrames[k] == l.front())
                first = (int) k;
        CHECK (first >= 0);
        if (first >= 0 && first + passes < (int) wrapFrames.size() + 1)
        {
            const auto end = (std::size_t) first + (std::size_t) passes < wrapFrames.size() ? wrapFrames[(std::size_t) first + (std::size_t) passes]
                                                                                          : (std::int64_t) l.back() + 1;
            CHECK ((std::int64_t) l.back() + 1 == end);
            for (int k = 1; k < passes; ++k)
                CHECK (res.boundaries[(std::size_t) k] == wrapFrames[(std::size_t) first + (std::size_t) k] - wrapFrames[(std::size_t) first]);
        }
        listen.release();
        CHECK (listen.state() == LiveListen::State::idle);
    }
}

TEST (live_listen_latency_shifts_the_passes)
{
    using namespace lynx;
    LiveListen listen;
    listentests::Feeder f { listen };
    f.tick = 4500.0;
    LiveListen::Request rq;
    rq.passes = 1;
    rq.maxFrames = 48000;
    rq.maxWaitFrames = 48000;
    CHECK (listen.arm (rq, 50000));
    for (int k = 0; k < 40 && listen.state() != LiveListen::State::complete; ++k)
        f.block (256, 1.0, true, 5000.0, 4000.0, true, 72);
    std::vector<float> l, r;
    CHECK (listen.take (l, r));
    CHECK (l.size() == 1000);
    // (the first block, values 0..255, only synced; the wrap comes after value 499, so the pass's audio from value 572)
    CHECK (l.front() == 572.0f);
    CHECK (listentests::consecutive (l, r));
}

TEST (live_listen_refuses_and_fails_cleanly)
{
    using namespace lynx;
    LiveListen::Request rq;
    rq.passes = 1;
    rq.maxFrames = 48000;
    rq.maxWaitFrames = 48000;
    {
        LiveListen listen; // stopped transport
        listentests::Feeder f { listen };
        CHECK (listen.arm (rq, 50000));
        f.block (256, 1.0, true, 5000.0, 4000.0, false);
        f.block (256, 1.0, true, 5000.0, 4000.0, false);
        CHECK (listen.state() == LiveListen::State::failed && listen.progress().failure == LiveListen::Failure::stopped);
        listen.release();
        CHECK (listen.arm (rq, 50000)); // (the next one is accepted)
    }
    {
        LiveListen listen; // a seek during the capture
        listentests::Feeder f { listen };
        f.tick = 4900.0;
        CHECK (listen.arm (rq, 50000));
        for (int k = 0; k < 3; ++k)
            f.block (256, 1.0, true, 5000.0, 4000.0);
        CHECK (listen.state() == LiveListen::State::capturing);
        f.block (256, 1.0, true, 5000.0, 4000.0, true, 0, 1);
        CHECK (listen.progress().failure == LiveListen::Failure::jumped);
    }
    {
        LiveListen listen; // the loop longer than allowed
        listentests::Feeder f { listen };
        f.tick = 0.0;
        auto small = rq;
        small.maxFrames = 2000;
        CHECK (listen.arm (small, 4000));
        for (int k = 0; k < 40 && listen.state() != LiveListen::State::failed; ++k)
            f.block (256, 1.0, true, 3000.0, 0.0);
        CHECK (listen.progress().failure == LiveListen::Failure::tooLong);
    }
    {
        LiveListen listen; // the Master's frames did not all arrive
        CHECK (listen.arm (rq, 50000));
        LiveListen::SubBlock b;
        b.frames = 100;
        b.playing = true;
        b.songMode = b.looping = true;
        b.loopEnd = 5000.0;
        b.tps = 1.0;
        listen.endSubBlock (b); // (sync)
        float x[50] {};
        listen.pushMaster (x, x, 50);
        listen.endSubBlock (b);
        CHECK (listen.progress().failure == LiveListen::Failure::missingAudio);
    }
    {
        LiveListen listen; // cancel while it waits: idle, buffer freed
        CHECK (listen.arm (rq, 50000));
        listen.release();
        CHECK (listen.state() == LiveListen::State::idle);
        float x[8] {};
        listen.pushMaster (x, x, 8); // (nothing happens)
    }
    {
        LiveListen listen; // bad requests
        auto bad = rq;
        bad.passes = 0;
        CHECK (! listen.arm (bad, 50000));
        bad.passes = LiveListen::maxPasses + 1;
        CHECK (! listen.arm (bad, 50000));
        auto frames = LiveListen::Request {};
        frames.mode = LiveListen::Mode::frames;
        CHECK (! listen.arm (frames, 50000));
    }
}

TEST (live_listen_frames_mode_and_pattern_boundaries)
{
    using namespace lynx;
    LiveListen listen;
    listentests::Feeder f { listen };
    LiveListen::Request rq;
    rq.mode = LiveListen::Mode::frames;
    rq.frames = 1000;
    CHECK (listen.arm (rq, 1000));
    for (int k = 0; k < 10 && listen.state() != LiveListen::State::complete; ++k)
        f.block (300, 1.0, true, 1.0e9, 0.0);
    std::vector<float> l, r;
    CHECK (listen.take (l, r));
    CHECK (l.size() == 1000 && listentests::consecutive (l, r));
    CHECK (l.front() == 300.0f); // (the first whole sub-block after the arm)

    // Pattern mode: repetitions of a 3840-tick bar at 0.37 ticks per sample, placed as the scheduler places a note
    int at[8] {};
    CHECK (LiveListen::patternBoundaries (3840.0 - 10.0, 0.37, 512, 3840.0, at, 8) == 1);
    CHECK (at[0] == (int) (std::nearbyint (3840.0 / 0.37) - std::nearbyint (3830.0 / 0.37)));
    CHECK (LiveListen::patternBoundaries (0.0, 0.37, 512, 3840.0, at, 8) == 1 && at[0] == 0); // (a start on the downbeat counts)
    CHECK (LiveListen::patternBoundaries (100.0, 0.37, 512, 3840.0, at, 8) == 0);
}

// frames mode (listen seconds=): the starts of a new pass heard inside the capture, in Song mode (transport wraps) and
// Pattern mode (the transport never wraps: repetitions of the pattern), shifted by the Master's delay compensation; the
// capture's own start, length and frames stay as they were (no shift)
namespace listentests
{
lynx::LiveListen::Result framesCapture (lynx::LiveListen& listen, Feeder& f, std::int64_t frames, int block, double tps, bool songMode,
                                        double loopEnd, int latency, std::vector<float>& l, std::vector<float>& r, int stoppedBlocks = 0)
{
    lynx::LiveListen::Request rq;
    rq.mode = lynx::LiveListen::Mode::frames;
    rq.frames = frames;
    listen.arm (rq, (std::size_t) frames);
    for (int k = 0; k < 200 && listen.state() != lynx::LiveListen::State::complete; ++k)
        f.block (block, tps, songMode, loopEnd, 0.0, k >= stoppedBlocks, latency);
    listen.take (l, r);
    auto result = listen.progress();
    listen.release();
    return result;
}

std::vector<std::int64_t> joinsOf (const lynx::LiveListen::Result& c)
{
    return { c.joins.begin(), c.joins.begin() + c.joinCount };
}
} // namespace listentests

TEST (live_listen_frames_mode_reports_song_wraps)
{
    using namespace lynx;
    std::vector<float> l, r;
    {
        // a loop region of 1000 ticks at 1 tick per sample: wraps at device frames 1000, 2000, 3000, 4000; the capture
        // starts after the first (sync) sub-block, at device frame 300, and keeps 3500 frames
        LiveListen listen;
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 3500, 300, 1.0, true, 1000.0, 0, l, r);
        CHECK (c.state == LiveListen::State::complete);
        CHECK (l.size() == 3500 && listentests::consecutive (l, r) && l.front() == 300.0f); // (start and audio unchanged)
        CHECK (c.loopKind == LiveListen::LoopKind::loopRegion && c.loopEndTick == 1000.0);
        CHECK (c.joinsTotal == 3 && listentests::joinsOf (c) == (std::vector<std::int64_t> { 700, 1700, 2700 }));
        for (const auto at : listentests::joinsOf (c)) // (each join is the first frame of a pass in the audio)
            CHECK ((std::int64_t) l[(std::size_t) at] % 1000 == 0);
        CHECK (c.latency == 0 && ! c.joinsUnknownAtStart && ! c.latencyChanged && ! c.loopChangedDuring);
    }
    {
        // the same with 50 samples of delay compensation on the Master: the joins are heard 50 frames later; the
        // capture itself is not moved
        LiveListen listen;
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 3500, 300, 1.0, true, 1000.0, 50, l, r);
        CHECK (l.size() == 3500 && l.front() == 300.0f);
        CHECK (c.latency == 50 && listentests::joinsOf (c) == (std::vector<std::int64_t> { 750, 1750, 2750 }));
    }
    {
        // a delay longer than the sub-block before the capture: joins from blocks before it can't be placed
        LiveListen listen;
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 3500, 300, 1.0, true, 1000.0, 400, l, r);
        CHECK (c.latency == 400 && c.joinsUnknownAtStart);
        CHECK (listentests::joinsOf (c) == (std::vector<std::int64_t> { 1100, 2100, 3100 }));
    }
    {
        // no wrap inside the capture: none reported
        LiveListen listen;
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 600, 300, 1.0, true, 1000.0, 0, l, r);
        CHECK (c.joinsTotal == 0 && c.joinCount == 0 && c.loopKind == LiveListen::LoopKind::loopRegion);
    }
}

TEST (live_listen_frames_mode_reports_pattern_repetitions)
{
    using namespace lynx;
    std::vector<float> l, r;
    {
        // Pattern mode never wraps the transport: a 960-tick pattern at 1 tick per sample repeats at device frames
        // 960, 1920, 2880, 3840; the capture starts at device frame 256 and keeps 4000 frames
        LiveListen listen;
        listen.setPatternLoop (960);
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 4000, 256, 1.0, false, 0.0, 0, l, r);
        CHECK (c.state == LiveListen::State::complete);
        CHECK (l.size() == 4000 && listentests::consecutive (l, r) && l.front() == 256.0f);
        CHECK (c.loopKind == LiveListen::LoopKind::pattern && c.loopEndTick == 960.0);
        CHECK (c.joinsTotal == 4 && listentests::joinsOf (c) == (std::vector<std::int64_t> { 704, 1664, 2624, 3584 }));
        for (const auto at : listentests::joinsOf (c))
            CHECK ((std::int64_t) l[(std::size_t) at] % 960 == 0);
        CHECK (c.latency == 0);
    }
    {
        // with 72 samples of delay compensation (a limiter's look-ahead): reported, and the joins heard 72 frames later
        LiveListen listen;
        listen.setPatternLoop (960);
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 4000, 256, 1.0, false, 0.0, 72, l, r);
        CHECK (c.latency == 72 && l.front() == 256.0f && l.size() == 4000);
        CHECK (listentests::joinsOf (c) == (std::vector<std::int64_t> { 776, 1736, 2696, 3656 }));
    }
    {
        // a pattern shorter than a block (100 ticks, blocks of 512): every repetition counts
        LiveListen listen;
        listen.setPatternLoop (100);
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 2048, 512, 1.0, false, 0.0, 0, l, r);
        CHECK (c.joinsTotal == 20); // (device frames 600 .. 2500 inside 512 .. 2560, the first frame excluded)
    }
    {
        // playback starting from stopped on the pattern's start begins a pass; it is not a repetition
        LiveListen listen;
        listen.setPatternLoop (960);
        listentests::Feeder f { listen };
        const auto c = listentests::framesCapture (listen, f, 3000, 256, 1.0, false, 0.0, 0, l, r, 3);
        CHECK (c.startedStopped && ! c.stoppedDuring);
        // the play starts at device frame 768 (capture frame 512) on tick 0; repeats at ticks 960, 1920 = frames 1472, 2432
        CHECK (listentests::joinsOf (c) == (std::vector<std::int64_t> { 1472, 2432 }));
    }
}

TEST (rolling_log_post_fader_and_latest_segment)
{
    using namespace lynx;
    RollingAudioLog log;
    log.setSampleRate (1000.0);
    log.setLengthSeconds (2); // 2000 frames
    log.setPosition (RollingAudioLog::Position::postEffects);
    log.setEnabled (true);
    std::vector<float> a (500, 0.5f), b (500, 0.25f);
    log.push (RollingAudioLog::Position::postEffects, a.data(), a.data(), 500);
    log.push (RollingAudioLog::Position::postFader, b.data(), b.data(), 500); // (not the position: ignored)
    RollingAudioLog::Latest out;
    log.latest (300, out);
    CHECK (out.left.size() == 300 && out.available == 500 && out.left[0] == 0.5f);
    // a position change: the old audio is not given as the new position's
    log.setPosition (RollingAudioLog::Position::postFader);
    log.latest (300, out);
    CHECK (out.left.empty() && out.position == RollingAudioLog::Position::postFader);
    log.push (RollingAudioLog::Position::postFader, b.data(), b.data(), 200);
    log.latest (1000, out);
    CHECK (out.left.size() == 200 && out.available == 200 && out.left[0] == 0.25f);
    // the whole-log dump (the Audio logger's own "Dump") is unchanged: it holds both
    RollingAudioLog::Dump d;
    CHECK (log.dump (d) && d.left.size() == 700);
    // wrapped: newest frames in order
    std::vector<float> ramp (3000);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = 0.001f + (float) i * 1.0e-4f;
    log.push (RollingAudioLog::Position::postFader, ramp.data(), ramp.data(), 3000);
    log.latest (100, out);
    CHECK (out.left.size() == 100 && out.left.back() == ramp.back() && out.left.front() == ramp[2900] && out.available == 2000);
    log.setEnabled (false);
    log.latest (100, out);
    CHECK (out.left.empty() && ! out.enabled);
}
