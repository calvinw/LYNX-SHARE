#pragma once

// calvinw/LYNX-SHARE remote-api-ui: the jobs behind Remote Control's listen.start / listen.status / listen.cancel.
//
// A job captures the Master after its fader (core/LiveListen.h) while playback goes on, or copies the newest audio of
// the Audio logger's memory (core/RollingAudioLog.h), and writes it to a 32-bit float stereo WAV in a private folder
// of LYNX's own (listenFolder()). start returns a job id at once; the capture runs on the audio thread, the copy and
// the file on a worker thread; status reports waiting, capturing, writing, ready, cancelled or failed. One job runs at
// a time (a second start is "busy"). A timer moves the job on even if nobody asks, so a client that went away leaves
// nothing running: every job ends by itself (its capture completes, fails, or reaches its deadline).
//
// Files: listen-<time>-<id>.wav, written under a temporary name and renamed when complete, so a listed file is always
// whole. They are kept for retentionMinutes after they are written; older ones (only files of this exact pattern, and
// only in this service's own folder) are deleted when a job starts and when LYNX starts. Nothing is written anywhere
// else; no client path is accepted. A disposable profile (LYNX_PROFILE_DIR) gets a folder of its own inside the
// profile, so a test LYNX never writes to, or cleans, the normal folder or another profile's.
//
// Message thread only (start / status / cancel / the timer).

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "core/LiveListen.h"

namespace lynx
{
class AudioEngine;

class ListenService final : private juce::Timer
{
public:
    static constexpr int maxLoops = LiveListen::maxPasses; // passes in one capture
    static constexpr double maxSeconds = 120.0;            // audio in one file (loops, seconds or last_seconds)
    static constexpr double maxWaitSeconds = 120.0;        // loops: for the next pass to begin
    static constexpr int retentionMinutes = 30;            // files are kept this long

    // folder: where the files go and the only folder cleaned (listenFolder() by default; the self-test passes its own)
    explicit ListenService (AudioEngine& engine, juce::File folder = listenFolder());
    ~ListenService() override;

    // args: exactly one of loops (integer 1..8), seconds (0 < s <= 120), last_seconds (0 < s <= 120); optional
    // requestId (a client's retry with the same id gets the same job). Throws RemoteError.
    juce::var start (const juce::var& args);
    juce::var status (const juce::var& args);
    juce::var cancel (const juce::var& args);

    // The folder of this LYNX process: <LYNX_PROFILE_DIR>/cache/LYNX listen under a disposable profile, else
    // <JUCE temp folder>/LYNX listen (macOS ~/Library/Caches/LYNX/LYNX listen, Linux /tmp/LYNX listen, Windows
    // %TEMP%\LYNX listen; unchanged from before).
    static juce::File listenFolder();
    const juce::File& folder() const noexcept { return filesFolder; }
    // Deletes the files in `folder` (not in its sub-folders, not through links) that this service wrote, last modified
    // before `olderThan`: listen-<yyyymmdd>-<hhmmss>-<12 hex>.wav, its hidden ".<that>.partial" and the MCP's 16-bit
    // copy "listen-...-<12 hex>-pcm16.wav" beside it. Returns how many.
    static int cleanOldFiles (const juce::File& folder, juce::Time olderThan);
    // a file name this service writes (the only names cleanOldFiles may delete)
    static bool isListenFileName (const juce::String& name);
    // tests: run the timer's step now
    void step() { timerCallback(); }

private:
    enum class Phase
    {
        waiting,
        capturing,
        writing,
        ready,
        cancelled,
        failed
    };
    enum class Kind
    {
        loops,
        seconds,
        history
    };
    struct Job
    {
        juce::String id, requestId;
        Kind kind = Kind::loops;
        int loops = 0;
        double seconds = 0.0;
        double rate = 0.0;
        std::string projectId;
        double createdMs = 0.0, deadlineMs = 0.0, finishedMs = 0.0;
        Phase phase = Phase::waiting;
        juce::String error, code;
        juce::StringArray warnings;
        juce::var metadata; // (ready) the WAV's facts
        juce::File file;
        bool usesCapture = false; // holds the engine's LiveListen until it is released
        LiveListen::Result capture;
        // the worker's
        std::thread worker;
        std::atomic<bool> workerDone { false };
        bool workerOk = false;
        juce::String workerError;
        juce::var workerMetadata;
    };

    void timerCallback() override;
    void advance (Job& job);
    void finishFailed (Job& job, const juce::String& code, const juce::String& why);
    void startWriter (Job& job);
    juce::var describe (const Job& job) const;
    Job& jobOf (const juce::var& args);
    Job* active();
    void forget();
    void cleanOldFiles();

    AudioEngine& engine;
    const juce::File filesFolder;
    std::map<juce::String, std::unique_ptr<Job>> jobs;
};
} // namespace lynx
