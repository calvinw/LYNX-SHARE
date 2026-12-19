#pragma once

// calvinw/LYNX-SHARE remote-api-ui: live listening (Remote Control listen.*). Captures what the Master plays, after
// its fader (the Audio logger's tap), while playback goes on: the next complete passes of the loop that plays, or the
// next N frames.
//
// Real-time rules:
//  - the buffer is allocated by the control side (arm), never by the audio thread; idle costs one relaxed load per call;
//  - the audio thread takes no lock and never waits; the control side takes the buffer back with the handshake
//    RollingAudioLog uses (a seq_cst flag the writer holds for the length of one call);
//  - nothing here writes files, encodes or allocates on the audio thread.
//
// Where the passes are: the engine's device callback splits each device block into sub-blocks at the loop's end
// (AudioEngine::audioDeviceIOCallbackWithContext) and calls endSubBlock after the rack rendered each one, saying where
// the transport stood, whether it wrapped back at the sub-block's end and how many samples of delay compensation the
// Master carries. The Master's frames of that sub-block were pushed (pushMaster) during the render, so a wrap at the end
// of a sub-block is a frame index in the Master's stream; the audible pass boundary is that index plus the delay
// compensation (the Master's output lags the transport by it, as the real-time bounce trims it). Pattern mode never
// wraps the transport (the pattern is the position modulo its length): its passes start at the samples where the
// position crosses a multiple of the pattern's length, placed as the scheduler places a note there.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace lynx
{
class LiveListen
{
public:
    static constexpr int maxPasses = 8;

    enum class Mode
    {
        loops,
        frames
    };
    enum class State : int
    {
        idle,      // the control side owns everything
        waiting,   // armed: loops mode waits for the next pass to begin
        capturing, // frames are kept
        complete,  // the capture is in the buffer; the audio thread no longer touches it
        failed,    // see failure()
        cancelled
    };
    enum class Failure : int
    {
        none,
        stopped,         // the transport stopped (loops)
        notRepeating,    // playback does not loop (a linear recording, "Loop record" off, the song plays through)
        jumped,          // a seek / marker jump / user jump moved the position (loops)
        loopChanged,     // the loop range, the mode or the pattern's length changed (loops)
        tooLong,         // the passes are longer than the frames allowed
        noStart,         // no pass began within the wait allowed
        missingAudio,    // a sub-block's Master frames did not arrive (offline render, export hold, interruption)
        latencyChanged,  // the Master's delay compensation changed during the capture
        deviceRestarted, // the audio device restarted or changed rate
    };
    enum class LoopKind : int
    {
        none,
        loopRegion, // Song mode with the Playlist's loop region on
        wholeSong,  // Song mode without it: the whole song repeats (FL), from the start or its Loop marker
        pattern     // Pattern mode: the current pattern repeats
    };

    struct Request
    {
        Mode mode = Mode::loops;
        int passes = 1;               // loops
        std::int64_t frames = 0;      // frames mode: exactly this many
        std::int64_t maxFrames = 0;   // loops: the passes may not be longer than this
        std::int64_t maxWaitFrames = 0; // loops: the next pass must start within this many frames
    };

    // what the audio thread says about each sub-block of the device callback (its frames were pushed before)
    struct SubBlock
    {
        int frames = 0;
        bool playing = false;
        double startTick = 0.0;    // where the transport stood when the rack rendered it
        double endTick = 0.0;      // where it stands after it (after a wrap or jump: the target)
        double tps = 0.0;          // ticks per sample it advanced with
        bool songMode = false;
        bool looping = false;      // Song mode: a loop range is active (playbackLoop)
        bool regionOn = false;     // Song mode: it is the Playlist's loop region (else the whole song)
        double loopEnd = 0.0;      // Song mode: the wrap point
        double wrapTo = 0.0;       // Song mode: where the wrap goes back to
        bool wrappedAtStart = false; // the position was already past the loop's end and went back before this sub-block
        bool wrappedAtEnd = false;   // the loop wrapped right after this sub-block
        bool jumpedAtEnd = false;    // a marker / quantized user jump happened after this sub-block
        std::uint32_t userJumps = 0; // the transport's seek / rewind count
        bool linearPattern = false;  // Pattern mode plays once ("Loop record" off while recording)
        int latency = 0;             // the Master's delay compensation, in samples
    };

    struct Result
    {
        State state = State::idle;
        Failure failure = Failure::none;
        Mode mode = Mode::loops;
        LoopKind loopKind = LoopKind::none;
        double loopStartTick = 0.0, loopEndTick = 0.0;
        int passesWanted = 0, passesDone = 0;
        std::int64_t framesKept = 0;      // frames in the buffer so far
        std::int64_t framesWaited = 0;    // frames pushed before the first one kept
        std::array<std::int64_t, maxPasses + 1> boundaries {}; // frame offsets of the passes' starts (from the first kept)
        int boundaryCount = 0;
        // the Master's delay compensation (samples) while the capture ran, both modes: how far the Master's output lags
        // the transport. Loops mode shifts its pass boundaries by it; frames mode applies no shift to its start or end.
        int latency = 0;
        bool startedStopped = false, stoppedDuring = false, jumpedDuring = false; // frames mode: what the transport did
        // frames mode: the starts of a new pass of the playing loop heard inside the capture (frame offsets from its
        // first frame, 0 < offset < frames), at the same audible position loops mode uses (transport + latency). In
        // Song mode a pass starts where the transport wraps back; in Pattern mode the transport never wraps (the
        // pattern plays the position modulo its length), so a pass starts where the position crosses a multiple of the
        // pattern's length. joinsTotal counts them all; joins holds the first maxJoins.
        static constexpr int maxJoins = 1024;
        std::array<std::int64_t, maxJoins> joins {};
        int joinCount = 0;
        int joinsTotal = 0;
        bool joinsUnknownAtStart = false; // frames: the latency is longer than the sub-block before the first frame, so
                                          // a pass start in the first `latency` frames could come from a block not seen
        bool latencyChanged = false;      // frames: the Master's delay compensation changed during the capture
        bool loopChangedDuring = false;   // frames: the loop that plays (kind or range) changed during the capture
    };

    LiveListen() = default;
    LiveListen (const LiveListen&) = delete;
    LiveListen& operator= (const LiveListen&) = delete;

    // --- control side (one control thread at a time; serialised by a mutex the audio thread never touches) ---
    // Allocates the buffer and arms. False when busy (not idle) or when the request is invalid / memory is short.
    bool arm (const Request& r, std::size_t bufferFrames);
    // A snapshot of the capture's progress (safe at any time).
    Result progress() const;
    // complete: copies the frames out (left, right). False when not complete.
    bool take (std::vector<float>& left, std::vector<float>& right) const;
    // Ends whatever runs (waits for the audio thread's current call, at most one block) and frees the buffer: idle.
    void release();
    // Stops a capture in progress (cancelled), keeping the result for progress(); release() frees it.
    void cancel();
    State state() const noexcept { return (State) stateNow.load (std::memory_order_acquire); }
    // engine: the current pattern's length (Pattern mode's loop), 0 = none. Any thread.
    void setPatternLoop (std::int64_t ticks) noexcept { patternTicks.store (ticks, std::memory_order_relaxed); }
    // engine: the audio device restarted (or changed rate): a capture in progress fails at its next block.
    void deviceRestarted() noexcept { restarts.fetch_add (1, std::memory_order_relaxed); }

    // --- audio thread ---
    void pushMaster (const float* l, const float* r, int n) noexcept
    {
        if (stateNow.load (std::memory_order_relaxed) == (int) State::idle)
            return;
        pushBlock (l, r, n);
    }
    void endSubBlock (const SubBlock& b) noexcept
    {
        if (stateNow.load (std::memory_order_relaxed) == (int) State::idle)
            return;
        subBlock (b);
    }
    // the device callback produced no Master audio for `n` frames (an export holds the engine)
    void interrupted() noexcept
    {
        if (stateNow.load (std::memory_order_relaxed) == (int) State::idle)
            return;
        SubBlock b;
        b.frames = -1;
        subBlock (b);
    }

    // the pass boundaries of a Pattern-mode sub-block: the sample offsets (0..frames-1) where the position crosses a
    // multiple of `length`, placed as Scheduler's emitOccurrences places a note at that tick. Returns how many were
    // written (at most `capacity`). Public for the unit tests.
    static int patternBoundaries (double startTick, double tps, int frames, double length, int* out, int capacity) noexcept;

private:
    void pushBlock (const float* l, const float* r, int n) noexcept;
    void subBlock (const SubBlock& b) noexcept;
    void fail (Failure f) noexcept;
    void finish() noexcept;
    void boundary (std::int64_t at, const SubBlock& b) noexcept; // a pass starts at stream frame `at`
    void framesSubBlock (const SubBlock& b, std::int64_t subStart, bool syncBlock) noexcept; // frames mode's metadata
    void stopWriter() noexcept;

    // published state (audio thread writes it in waiting/capturing; the control side owns it otherwise)
    std::atomic<int> stateNow { (int) State::idle };
    std::atomic<bool> busy { false };
    std::atomic<std::int64_t> keptNow { 0 };
    std::atomic<int> passesNow { 0 };
    std::atomic<std::int64_t> patternTicks { 0 };
    std::atomic<std::uint32_t> restarts { 0 };

    // the audio thread's own (while waiting / capturing)
    Request request;
    std::unique_ptr<float[]> ring; // interleaved left / right
    std::size_t capacity = 0;      // frames
    std::int64_t stream = 0;       // Master frames pushed since arm
    std::int64_t subPushed = 0;    // ... in the current sub-block
    std::int64_t startFrame = -1;  // stream frame of the first kept frame (-1: not yet)
    std::int64_t endFrame = -1;    // stream frame just after the last kept frame (-1: not known yet)
    bool haveLast = false;
    double lastEndTick = 0.0;
    std::uint32_t lastUserJumps = 0;
    std::uint32_t armedRestarts = 0;
    int latency = -1;
    bool latched = false; // the loop's identity below was taken
    bool synced = false;  // an endSubBlock came since arm: the pushes from here on line up with the sub-blocks
    bool lastPlaying = false; // frames: the previous sub-block played
    Result result;

    mutable std::mutex control;
};
} // namespace lynx
