#include "core/LiveListen.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <thread>

namespace lynx
{
namespace
{
// Scheduler.cpp's flSampleOf: the sample a position in samples falls on (round half to even within 1e-6)
double flSample (double samples) noexcept
{
    const auto below = std::floor (samples);
    if (std::abs (samples - below - 0.5) < 1.0e-6)
        return std::fmod (below, 2.0) == 0.0 ? below : below + 1.0;
    return std::nearbyint (samples);
}

bool running (int s) noexcept { return s == (int) LiveListen::State::waiting || s == (int) LiveListen::State::capturing; }
} // namespace

int LiveListen::patternBoundaries (double startTick, double tps, int frames, double length, int* out, int capacity) noexcept
{
    if (tps <= 0.0 || frames <= 0 || length <= 0.0 || capacity <= 0)
        return 0;
    // as emitOccurrences places a note at pattern tick 0: repetition k at k * length, on sample flSample(tick / tps)
    // counted from the block's first sample nearbyint(startTick / tps)
    const auto first = std::nearbyint (startTick / tps);
    const auto endTick = startTick + frames * tps;
    auto count = 0;
    for (auto k = std::ceil ((startTick - tps) / length); k * length < endTick && count < capacity; k += 1.0)
    {
        const auto offset = flSample (k * length / tps) - first;
        if (offset >= 0.0 && offset < (double) frames)
            out[count++] = (int) offset;
    }
    return count;
}

bool LiveListen::arm (const Request& r, std::size_t bufferFrames)
{
    const std::lock_guard<std::mutex> lock (control);
    if (stateNow.load (std::memory_order_acquire) != (int) State::idle)
        return false;
    if (r.mode == Mode::loops && (r.passes < 1 || r.passes > maxPasses || r.maxFrames <= 0 || r.maxWaitFrames <= 0))
        return false;
    if (r.mode == Mode::frames && r.frames <= 0)
        return false;
    const auto needed = r.mode == Mode::frames ? (std::size_t) r.frames : (std::size_t) r.maxFrames;
    if (bufferFrames < needed)
        return false;

    ring.reset (new (std::nothrow) float[bufferFrames * 2]());
    if (ring == nullptr)
        return false;
    capacity = bufferFrames;
    request = r;
    stream = 0;
    subPushed = 0;
    startFrame = -1;
    endFrame = -1;
    haveLast = false;
    lastEndTick = 0.0;
    lastUserJumps = 0;
    armedRestarts = restarts.load (std::memory_order_relaxed);
    latency = -1;
    latched = false;
    synced = false;
    lastPlaying = false;
    result = {};
    result.mode = r.mode;
    result.passesWanted = r.mode == Mode::loops ? r.passes : 0;
    keptNow.store (0, std::memory_order_relaxed);
    passesNow.store (0, std::memory_order_relaxed);
    stateNow.store ((int) State::waiting, std::memory_order_seq_cst);
    return true;
}

LiveListen::Result LiveListen::progress() const
{
    const std::lock_guard<std::mutex> lock (control);
    const auto s = stateNow.load (std::memory_order_acquire);
    if (running (s)) // (the audio thread owns `result` now: only the published counters)
    {
        Result r;
        r.state = (State) s;
        r.mode = request.mode;
        r.passesWanted = request.mode == Mode::loops ? request.passes : 0;
        r.passesDone = passesNow.load (std::memory_order_relaxed);
        r.framesKept = keptNow.load (std::memory_order_relaxed);
        return r;
    }
    auto r = result;
    r.state = (State) s;
    return r;
}

bool LiveListen::take (std::vector<float>& left, std::vector<float>& right) const
{
    const std::lock_guard<std::mutex> lock (control);
    if (stateNow.load (std::memory_order_acquire) != (int) State::complete || ring == nullptr || startFrame < 0 || endFrame < startFrame)
        return false;
    const auto n = (std::size_t) (endFrame - startFrame);
    if (n > capacity)
        return false;
    left.resize (n);
    right.resize (n);
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto at = (std::size_t) ((std::uint64_t) (startFrame + (std::int64_t) i) % capacity);
        left[i] = ring[at * 2];
        right[i] = ring[at * 2 + 1];
    }
    return true;
}

void LiveListen::stopWriter() noexcept
{
    // pairs with pushBlock / subBlock: either the audio thread sees the terminal state, or this sees `busy` and waits
    // for that one call
    for (;;)
    {
        auto s = stateNow.load (std::memory_order_seq_cst);
        if (! running (s) || stateNow.compare_exchange_strong (s, (int) State::cancelled, std::memory_order_seq_cst))
            break;
    }
    while (busy.load (std::memory_order_seq_cst))
        std::this_thread::yield();
}

void LiveListen::cancel()
{
    const std::lock_guard<std::mutex> lock (control);
    stopWriter();
}

void LiveListen::release()
{
    const std::lock_guard<std::mutex> lock (control);
    stopWriter();
    stateNow.store ((int) State::idle, std::memory_order_seq_cst);
    ring.reset();
    capacity = 0;
}

void LiveListen::fail (Failure f) noexcept
{
    result.failure = f;
    result.framesKept = startFrame >= 0 ? std::max<std::int64_t> (0, stream - startFrame) : 0;
    auto s = stateNow.load (std::memory_order_seq_cst);
    if (running (s))
        stateNow.compare_exchange_strong (s, (int) State::failed, std::memory_order_seq_cst);
}

void LiveListen::finish() noexcept
{
    result.framesKept = endFrame - startFrame;
    result.framesWaited = startFrame;
    if (request.mode == Mode::loops) // (frames mode took it when it began)
        result.latency = std::max (0, latency);
    result.passesDone = passesNow.load (std::memory_order_relaxed);
    keptNow.store (result.framesKept, std::memory_order_relaxed);
    auto s = stateNow.load (std::memory_order_seq_cst);
    if (running (s))
        stateNow.compare_exchange_strong (s, (int) State::complete, std::memory_order_seq_cst);
}

void LiveListen::pushBlock (const float* l, const float* r, int n) noexcept
{
    busy.store (true, std::memory_order_seq_cst);
    const auto s = stateNow.load (std::memory_order_seq_cst);
    if (running (s) && synced && l != nullptr && n > 0)
    {
        if (r == nullptr)
            r = l;
        if (request.mode == Mode::frames && startFrame < 0) // the first frame after arm (and after a sub-block boundary)
        {
            startFrame = stream;
            endFrame = stream + request.frames;
            stateNow.store ((int) State::capturing, std::memory_order_seq_cst);
        }
        // past the end nothing is kept, so the frames already kept stay in the ring
        const auto count = endFrame >= 0 ? (int) std::clamp<std::int64_t> (endFrame - stream, 0, n) : n;
        auto* out = ring.get();
        for (int i = 0; i < count; ++i)
        {
            const auto at = (std::size_t) ((std::uint64_t) (stream + i) % capacity);
            out[at * 2] = l[i];
            out[at * 2 + 1] = r[i];
        }
        stream += n;
        subPushed += n;
        if (startFrame >= 0)
            keptNow.store (std::max<std::int64_t> (0, std::min (stream, endFrame >= 0 ? endFrame : stream) - startFrame), std::memory_order_relaxed);
        // (frames mode completes at the sub-block's end, in subBlock, once its transport facts are known)
    }
    busy.store (false, std::memory_order_seq_cst);
}

void LiveListen::boundary (std::int64_t at, const SubBlock& b) noexcept
{
    if (endFrame >= 0)
        return; // (the last pass is already placed)
    if (stateNow.load (std::memory_order_relaxed) == (int) State::waiting)
    {
        startFrame = at;
        result.boundaries[0] = 0;
        result.boundaryCount = 1;
        stateNow.store ((int) State::capturing, std::memory_order_seq_cst);
        (void) b;
        return;
    }
    const auto done = passesNow.load (std::memory_order_relaxed) + 1;
    passesNow.store (done, std::memory_order_relaxed);
    if (result.boundaryCount < (int) result.boundaries.size())
        result.boundaries[(std::size_t) result.boundaryCount++] = at - startFrame;
    if (done >= request.passes)
        endFrame = at;
}

void LiveListen::framesSubBlock (const SubBlock& b, std::int64_t subStart, bool syncBlock) noexcept
{
    // the capture's first frame is stream frame 0 (pushBlock keeps from the first push after the sync sub-block)
    if (syncBlock)
    {
        latency = b.latency;
        result.latency = b.latency;
        result.joinsUnknownAtStart = b.latency > b.frames;
    }
    else
    {
        if (! b.playing && subStart <= 0)
            result.startedStopped = true;
        else if (! b.playing && lastPlaying) // (a stop after it played; staying stopped from the start is not one)
            result.stoppedDuring = true;
        if (b.latency != latency)
            result.latencyChanged = true;
        latency = b.latency;
    }
    const auto jumped = b.userJumps != lastUserJumps;
    if (! syncBlock && (jumped || b.jumpedAtEnd))
        result.jumpedDuring = true;

    if (b.playing && b.tps > 0.0)
    {
        // which loop plays (none: the playback does not repeat)
        auto kind = LoopKind::none;
        double loopStart = 0.0, loopEnd = 0.0;
        const auto pattern = (double) patternTicks.load (std::memory_order_relaxed);
        if (! b.songMode)
        {
            if (! b.linearPattern && pattern > 0.0)
            {
                kind = LoopKind::pattern;
                loopEnd = pattern;
            }
        }
        else if (b.looping)
        {
            kind = b.regionOn ? LoopKind::loopRegion : LoopKind::wholeSong;
            loopStart = b.wrapTo;
            loopEnd = b.loopEnd;
        }
        if (! latched)
        {
            latched = true;
            result.loopKind = kind;
            result.loopStartTick = loopStart;
            result.loopEndTick = loopEnd;
        }
        else if (kind != result.loopKind || loopStart != result.loopStartTick || loopEnd != result.loopEndTick)
            result.loopChangedDuring = true;

        // the passes that start in this sub-block, heard `latency` frames later
        std::array<int, 64> offsets {}; // (a pattern shorter than a block repeats more than once in it)
        auto count = 0;
        if (kind == LoopKind::pattern)
        {
            count = patternBoundaries (b.startTick, b.tps, b.frames, pattern, offsets.data(), (int) offsets.size());
            // playback starting (or a seek landing) on the pattern's start begins a pass, it doesn't repeat one
            if (count > 0 && offsets[0] == 0 && ! syncBlock && (! lastPlaying || jumped))
                std::copy (offsets.begin() + 1, offsets.begin() + count--, offsets.begin());
        }
        else if (kind != LoopKind::none)
        {
            if (b.wrappedAtStart)
                offsets[(std::size_t) count++] = 0;
            if (b.wrappedAtEnd)
                offsets[(std::size_t) count++] = b.frames;
        }
        for (int k = 0; k < count; ++k)
        {
            const auto at = subStart + offsets[(std::size_t) k] + b.latency;
            if (at <= 0 || at >= request.frames)
                continue;
            ++result.joinsTotal;
            if (result.joinCount < Result::maxJoins)
                result.joins[(std::size_t) result.joinCount++] = at;
        }
    }
    lastPlaying = b.playing;
    lastEndTick = b.endTick;
    lastUserJumps = b.userJumps;
    if (! syncBlock && endFrame >= 0 && stream >= endFrame)
        finish();
}

void LiveListen::subBlock (const SubBlock& b) noexcept
{
    busy.store (true, std::memory_order_seq_cst);
    struct Leave
    {
        std::atomic<bool>& flag;
        ~Leave() { flag.store (false, std::memory_order_seq_cst); }
    } leave { busy };

    if (! running (stateNow.load (std::memory_order_seq_cst)))
        return;
    if (restarts.load (std::memory_order_relaxed) != armedRestarts)
        return fail (Failure::deviceRestarted);
    if (! synced)
    {
        // the first sub-block boundary after arm: from here on every sub-block's frames are pushed whole
        if (b.frames < 0)
            return;
        synced = true;
        subPushed = 0;
        haveLast = true;
        lastEndTick = b.endTick;
        lastUserJumps = b.userJumps;
        if (request.mode == Mode::loops && ! b.playing)
            return fail (Failure::stopped);
        if (request.mode == Mode::frames) // (its frames came before the capture's first: it may still place a join)
            return framesSubBlock (b, -(std::int64_t) b.frames, true);
        // the loop wrapped right after it: the next frame pushed is a pass's first (its own frames weren't kept, but
        // none of the new pass is lost)
        if (request.mode == Mode::loops && b.songMode && b.looping && b.wrappedAtEnd)
        {
            latched = true;
            result.loopKind = b.regionOn ? LoopKind::loopRegion : LoopKind::wholeSong;
            result.loopStartTick = b.wrapTo;
            result.loopEndTick = b.loopEnd;
            latency = b.latency;
            boundary (latency, b);
        }
        return;
    }
    if (b.frames < 0 || subPushed != b.frames)
        return fail (Failure::missingAudio);
    subPushed = 0;
    const auto subStart = stream - b.frames;

    if (request.mode == Mode::frames)
        return framesSubBlock (b, subStart, false);

    // --- loops ---
    if (! b.playing)
        return fail (Failure::stopped);
    const auto capturing = stateNow.load (std::memory_order_relaxed) == (int) State::capturing;

    // which loop plays
    LoopKind kind;
    double loopStart, loopEnd;
    const auto pattern = (double) patternTicks.load (std::memory_order_relaxed);
    if (! b.songMode)
    {
        if (b.linearPattern || pattern <= 0.0)
            return fail (Failure::notRepeating);
        kind = LoopKind::pattern;
        loopStart = 0.0;
        loopEnd = pattern;
    }
    else
    {
        if (! b.looping)
            return fail (Failure::notRepeating);
        kind = b.regionOn ? LoopKind::loopRegion : LoopKind::wholeSong;
        loopStart = b.wrapTo;
        loopEnd = b.loopEnd;
    }
    if (latched && (kind != result.loopKind || loopStart != result.loopStartTick || loopEnd != result.loopEndTick))
    {
        if (capturing)
            return fail (Failure::loopChanged);
        latched = false;
    }
    if (! latched)
    {
        latched = true;
        result.loopKind = kind;
        result.loopStartTick = loopStart;
        result.loopEndTick = loopEnd;
    }
    if (latency >= 0 && b.latency != latency && capturing)
        return fail (Failure::latencyChanged);
    latency = b.latency;

    // the position went on from where the last sub-block left it, unless it wrapped back
    const auto expected = lastEndTick;
    const auto continuous = b.userJumps == lastUserJumps
                            && (b.wrappedAtStart || std::abs (b.startTick - expected) <= 1.0e-6 * std::max (1.0, std::abs (expected)));
    lastEndTick = b.endTick;
    lastUserJumps = b.userJumps;
    if (! continuous && capturing)
        return fail (Failure::jumped);

    // the passes that start in this sub-block
    std::array<int, 64> offsets {}; // (a pattern shorter than a block repeats more than once in it)
    auto count = 0;
    if (kind == LoopKind::pattern)
        count = patternBoundaries (b.startTick, b.tps, b.frames, pattern, offsets.data(), (int) offsets.size());
    else
    {
        if (b.wrappedAtStart)
            offsets[(std::size_t) count++] = 0;
        if (b.wrappedAtEnd)
            offsets[(std::size_t) count++] = b.frames;
    }
    for (int k = 0; k < count; ++k)
        boundary (subStart + offsets[(std::size_t) k] + latency, b);

    if (b.jumpedAtEnd && stateNow.load (std::memory_order_relaxed) == (int) State::capturing && endFrame < 0)
        return fail (Failure::jumped);

    if (stateNow.load (std::memory_order_relaxed) == (int) State::waiting)
    {
        if (stream > request.maxWaitFrames + latency)
            return fail (Failure::noStart);
        return;
    }
    if (endFrame < 0 && stream - startFrame > request.maxFrames)
        return fail (Failure::tooLong);
    if (endFrame >= 0 && endFrame - startFrame > request.maxFrames)
        return fail (Failure::tooLong);
    if (endFrame >= 0 && stream >= endFrame)
        finish();
}
} // namespace lynx
