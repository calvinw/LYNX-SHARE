#include "engine/ListenService.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "engine/AudioEngine.h"
#include "engine/RemoteError.h"
#include "platform/Paths.h"

namespace lynx
{
namespace
{
[[noreturn]] void invalid (const juce::String& why) { throw RemoteError ("invalid", why.toStdString()); }

juce::var object (std::initializer_list<std::pair<const char*, juce::var>> values)
{
    auto* o = new juce::DynamicObject();
    for (const auto& [key, value] : values)
        o->setProperty (key, value);
    return juce::var (o);
}

juce::var dbfs (double level)
{
    if (! (level > 0.0) || ! std::isfinite (level))
        return {}; // silence: null, never -inf in JSON
    return std::round (2000.0 * std::log10 (level)) / 100.0;
}

const char* phaseName (int p)
{
    static const char* names[] = { "waiting", "capturing", "writing", "ready", "cancelled", "failed" };
    return names[std::clamp (p, 0, 5)];
}

const char* loopKindName (LiveListen::LoopKind k)
{
    switch (k)
    {
        case LiveListen::LoopKind::loopRegion: return "loopRegion";
        case LiveListen::LoopKind::wholeSong: return "wholeSong";
        case LiveListen::LoopKind::pattern: return "pattern";
        default: return "none";
    }
}

const char* positionName (RollingAudioLog::Position p)
{
    switch (p)
    {
        case RollingAudioLog::Position::preEffects: return "masterPreEffects";
        case RollingAudioLog::Position::postEffects: return "masterPostEffectsPreFader";
        default: return "masterPostFader";
    }
}

std::pair<const char*, juce::String> failureText (LiveListen::Failure f)
{
    using F = LiveListen::Failure;
    switch (f)
    {
        case F::stopped: return { "failed", "Playback stopped before the capture finished. listen(loops) needs the loop playing; nothing was kept" };
        case F::notRepeating:
            return { "invalid", "Playback does not repeat here (the song plays through: a recording, a punch, or Pattern mode with Loop record "
                                "off), so there is no loop to capture. Use seconds instead" };
        case F::jumped: return { "failed", "The playhead jumped (a seek, a marker jump or a skip) during the capture; nothing was kept. Ask again" };
        case F::loopChanged:
            return { "failed", "The loop changed during the capture (the loop range, Song/Pattern mode, the current pattern or its length); "
                               "nothing was kept. Ask again" };
        case F::tooLong: return { "limit", "The passes are longer than " + juce::String (ListenService::maxSeconds, 0) + " s; ask for fewer loops, or seconds" };
        case F::noStart: return { "failed", "No pass of the loop began within " + juce::String (ListenService::maxWaitSeconds, 0) + " s" };
        case F::missingAudio: return { "failed", "The Master's audio was interrupted (an export or offline render held the engine); nothing was kept" };
        case F::latencyChanged:
            return { "failed", "The Master's delay compensation changed during the capture (a plugin with latency was added, removed or "
                               "bypassed); nothing was kept. Ask again" };
        case F::deviceRestarted: return { "failed", "The audio device restarted during the capture; nothing was kept" };
        default: return { "failed", "The capture failed" };
    }
}

// the levels of one side, off the audio thread
void levels (const std::vector<float>& x, double& peak, double& rms)
{
    peak = 0.0;
    double sum = 0.0;
    for (const auto v : x)
    {
        peak = std::max (peak, (double) std::abs (v));
        sum += (double) v * (double) v;
    }
    rms = x.empty() ? 0.0 : std::sqrt (sum / (double) x.size());
}

// 32-bit float stereo, written under a temporary name and renamed when whole
bool writeWav (const juce::File& target, const std::vector<float>& l, const std::vector<float>& r, double rate, juce::String& error)
{
    const auto partial = target.getSiblingFile ("." + target.getFileName() + ".partial");
    partial.deleteFile();
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream (partial.createOutputStream().release());
        if (stream == nullptr)
        {
            error = "can't create " + partial.getFullPathName();
            return false;
        }
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), rate, 2, 32, {}, 0));
        if (writer == nullptr)
        {
            error = "can't write a WAV file";
            return false;
        }
        (void) stream.release(); // (the writer owns it now)
        const float* channels[] = { l.data(), r.data() };
        if (! l.empty() && ! writer->writeFromFloatArrays (channels, 2, (int) l.size()))
        {
            writer.reset();
            partial.deleteFile();
            error = "writing " + partial.getFullPathName() + " failed (disk full?)";
            return false;
        }
    }
    if (! partial.moveFileTo (target))
    {
        partial.deleteFile();
        error = "can't rename the file to " + target.getFullPathName();
        return false;
    }
    return true;
}

juce::var audioFacts (const juce::File& file, const std::vector<float>& l, const std::vector<float>& r, double rate)
{
    double pl, pr, rl, rr;
    levels (l, pl, rl);
    levels (r, pr, rr);
    juce::Array<juce::var> peak { dbfs (pl), dbfs (pr) }, rms { dbfs (rl), dbfs (rr) };
    return object ({ { "path", file.getFullPathName() }, { "format", "wav float32" }, { "sampleRate", rate }, { "channels", 2 },
                     { "frames", (juce::int64) l.size() }, { "seconds", rate > 0.0 ? std::round ((double) l.size() / rate * 1.0e6) / 1.0e6 : 0.0 },
                     { "peakDbfs", peak }, { "rmsDbfs", rms }, { "silent", pl <= 0.0 && pr <= 0.0 } });
}

double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }
} // namespace

juce::File ListenService::listenFolder()
{
    // a disposable profile keeps its files (and so its cleanup) to itself; JUCE's temp folder is shared by every LYNX
    if (const auto profile = platform::profileOverride(); profile != juce::File())
        return profile.getChildFile ("cache").getChildFile ("LYNX listen");
    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LYNX listen");
}

bool ListenService::isListenFileName (const juce::String& name)
{
    auto core = name;
    if (core.startsWithChar ('.'))
    {
        if (! core.endsWith (".partial"))
            return false;
        core = core.substring (1, core.length() - 8);
    }
    // listen-YYYYMMDD-HHMMSS-<12 hex>.wav, or the MCP's 16-bit copy of it beside it: ...-pcm16.wav
    if (core.endsWith ("-pcm16.wav") && ! name.startsWithChar ('.'))
        core = core.dropLastCharacters (10) + ".wav";
    if (core.length() != 7 + 8 + 1 + 6 + 1 + 12 + 4 || ! core.startsWith ("listen-") || ! core.endsWith (".wav"))
        return false;
    for (int i = 7; i < core.length() - 4; ++i)
    {
        const auto c = core[i];
        const auto ok = (i == 15 || i == 22) ? c == '-' : i < 22 ? juce::CharacterFunctions::isDigit (c) : juce::CharacterFunctions::getHexDigitValue (c) >= 0;
        if (! ok)
            return false;
    }
    return true;
}

int ListenService::cleanOldFiles (const juce::File& folder, juce::Time olderThan)
{
    if (folder == juce::File() || ! folder.isDirectory() || folder.isSymbolicLink())
        return 0;
    auto deleted = 0;
    for (const auto& f : folder.findChildFiles (juce::File::findFiles, false, "*"))
        if (! f.isSymbolicLink() && f.getParentDirectory() == folder && isListenFileName (f.getFileName())
            && f.getLastModificationTime() < olderThan && f.deleteFile())
            ++deleted;
    return deleted;
}

void ListenService::cleanOldFiles()
{
    cleanOldFiles (filesFolder, juce::Time::getCurrentTime() - juce::RelativeTime::minutes (retentionMinutes));
}

ListenService::ListenService (AudioEngine& e, juce::File folder) : engine (e), filesFolder (std::move (folder))
{
    cleanOldFiles();
}

ListenService::~ListenService()
{
    stopTimer();
    for (auto& [id, job] : jobs)
    {
        if (job->worker.joinable())
            job->worker.join();
    }
    engine.getMeters().listen.release();
}

ListenService::Job* ListenService::active()
{
    for (auto& [id, job] : jobs)
        if (job->phase == Phase::waiting || job->phase == Phase::capturing || job->phase == Phase::writing)
            return job.get();
    return nullptr;
}

ListenService::Job& ListenService::jobOf (const juce::var& args)
{
    if (! args["jobId"].isString())
        invalid ("jobId must be a string (from listen.start)");
    const auto it = jobs.find (args["jobId"].toString());
    if (it == jobs.end())
        invalid ("No listen job " + args["jobId"].toString() + " (finished jobs are forgotten after 10 minutes, or LYNX restarted)");
    return *it->second;
}

void ListenService::forget()
{
    const auto now = nowMs();
    for (auto it = jobs.begin(); it != jobs.end();)
    {
        const auto& j = *it->second;
        const auto finished = j.phase == Phase::ready || j.phase == Phase::failed || j.phase == Phase::cancelled;
        if (finished && ! j.worker.joinable() && now - j.finishedMs > 10.0 * 60000.0)
            it = jobs.erase (it);
        else
            ++it;
    }
}

juce::var ListenService::start (const juce::var& args)
{
    auto* properties = args.getDynamicObject();
    if (properties == nullptr)
        invalid ("args must be an object");
    for (const auto& p : properties->getProperties())
        if (! juce::StringArray { "loops", "seconds", "last_seconds", "requestId" }.contains (p.name.toString()))
            invalid ("Unknown field: " + p.name.toString());

    juce::String requestId;
    if (args.hasProperty ("requestId"))
    {
        if (! args["requestId"].isString() || args["requestId"].toString().isEmpty() || args["requestId"].toString().length() > 64)
            invalid ("requestId must be a non-empty string of at most 64 characters");
        requestId = args["requestId"].toString();
        for (auto& [id, job] : jobs) // a retry of a start whose answer was lost: the same job
            if (job->requestId == requestId)
                return describe (*job);
    }

    const auto selectors = (int) args.hasProperty ("loops") + (int) args.hasProperty ("seconds") + (int) args.hasProperty ("last_seconds");
    if (selectors > 1)
        invalid ("Give at most one of loops, seconds and last_seconds");
    auto number = [&args] (const char* field) {
        const auto& v = args[field];
        if (v.isBool() || ! (v.isInt() || v.isInt64() || v.isDouble()))
            invalid (juce::String (field) + " must be a number");
        return (double) v;
    };
    auto kind = Kind::loops;
    int loops = 1;
    double seconds = 0.0;
    if (args.hasProperty ("loops"))
    {
        const auto n = number ("loops");
        if (! std::isfinite (n) || std::floor (n) != n)
            invalid ("loops must be a whole number");
        if (n < 1 || n > maxLoops)
            invalid ("loops must be from 1 to " + juce::String (maxLoops));
        loops = (int) n;
    }
    else if (args.hasProperty ("seconds") || args.hasProperty ("last_seconds"))
    {
        const auto history = args.hasProperty ("last_seconds");
        const auto* field = history ? "last_seconds" : "seconds";
        seconds = number (field);
        if (! std::isfinite (seconds) || seconds <= 0.0)
            invalid (juce::String (field) + " must be a positive, finite number");
        if (seconds > maxSeconds)
            throw RemoteError ("limit", (juce::String (field) + " is at most " + juce::String (maxSeconds, 0)).toStdString());
        kind = history ? Kind::history : Kind::seconds;
    }

    if (active() != nullptr)
        throw RemoteError ("busy", ("Another listen job is running (" + active()->id + "); wait for it or cancel it").toStdString());

    auto& transport = engine.getTransport();
    auto* device = engine.getDeviceManager().getCurrentAudioDevice();
    const auto rate = transport.sampleRate.load();
    if (kind != Kind::history && (device == nullptr || ! device->isPlaying() || rate <= 0.0))
        throw RemoteError ("failed", "No audio device is running in LYNX, so nothing plays to listen to (Settings › Audio)");

    auto job = std::make_unique<Job>();
    job->id = juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()).paddedLeft ('0', 16).substring (0, 12);
    job->requestId = requestId;
    job->kind = kind;
    job->loops = loops;
    job->seconds = seconds;
    job->rate = rate;
    job->projectId = engine.getSong().projectId;
    job->createdMs = nowMs();
    cleanOldFiles();

    const auto& folder = filesFolder;
    if (! folder.isDirectory() && ! folder.createDirectory())
        throw RemoteError ("failed", ("Can't create " + folder.getFullPathName()).toStdString());
    std::error_code ec;
    std::filesystem::permissions (folder.getFullPathName().toStdString(), std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, ec);
    job->file = folder.getChildFile ("listen-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + "-" + job->id + ".wav");

    if (kind == Kind::history)
    {
        auto& log = engine.getRollingLog();
        if (! log.isEnabled())
            throw RemoteError ("failed", "The Audio logger is off, so LYNX has no history to give. Turn on Tools › Audio logger › Enabled "
                                         "(and choose Settings › Recording position › Post fader to hear the Master's volume); it remembers "
                                         "what plays from then on");
        job->rate = log.sampleRate();
        job->phase = Phase::writing;
        job->deadlineMs = job->createdMs + 60000.0;
        auto* j = job.get();
        const auto wantedFrames = (std::size_t) std::llround (seconds * std::max (1.0, job->rate));
        j->worker = std::thread ([j, &log, wantedFrames, seconds] {
            RollingAudioLog::Latest latest;
            log.latest (wantedFrames, latest);
            auto audible = false; // (as the logger's own Dump: nothing above its silence level is "empty")
            for (std::size_t i = 0; i < latest.left.size() && ! audible; ++i)
                audible = std::abs (latest.left[i]) > RollingAudioLog::silenceLevel || std::abs (latest.right[i]) > RollingAudioLog::silenceLevel;
            if (! audible)
            {
                j->workerError = juce::String (latest.left.empty() ? "The Audio logger holds no audio at its current position yet ("
                                                                   : "The Audio logger holds only silence at its current position (")
                                 + positionName (latest.position) + "). It keeps what the Master plays from now on";
            }
            else if (writeWav (j->file, latest.left, latest.right, latest.rate, j->workerError))
            {
                auto facts = audioFacts (j->file, latest.left, latest.right, latest.rate);
                auto* o = facts.getDynamicObject();
                o->setProperty ("tap", positionName (latest.position));
                o->setProperty ("requestedSeconds", seconds);
                o->setProperty ("availableFrames", (juce::int64) latest.available);
                o->setProperty ("partial", latest.left.size() < wantedFrames);
                o->setProperty ("lostFrames", (juce::int64) latest.lost);
                juce::Array<juce::var> warnings;
                if (latest.left.size() < wantedFrames)
                    warnings.add ("Only " + juce::String ((double) latest.left.size() / latest.rate, 2) + " s of " + juce::String (seconds, 2)
                                  + " s were available at this position");
                if (latest.position != RollingAudioLog::Position::postFader)
                    warnings.add ("The Audio logger records before the Master's fader: the master volume, pan and mute are not in this audio");
                warnings.add ("This is retained audio time, not elapsed time: the Audio logger stops storing after 8 s of silence, and "
                              "keeps only the audio since its recording position last changed");
                if (latest.lost > 0)
                    warnings.add (juce::String ((juce::int64) latest.lost) + " frames were lost by the logger since it started (a stalled control thread)");
                o->setProperty ("warnings", warnings);
                j->workerMetadata = facts;
                j->workerOk = true;
            }
            j->workerDone.store (true);
        });
        auto& kept = *job;
        jobs[job->id] = std::move (job);
        startTimer (100);
        return describe (kept);
    }

    // a capture of what plays next
    auto& listen = engine.getMeters().listen;
    if (listen.state() != LiveListen::State::idle) // (an earlier job's capture not released: free it now)
        listen.release();
    LiveListen::Request request;
    std::size_t bufferFrames = 0;
    if (kind == Kind::loops)
    {
        if (! transport.playing.load())
            throw RemoteError ("failed", "Playback is stopped. Start the loop playing, then listen (it captures the next whole passes)");
        const auto& song = engine.getSong();
        const auto songMode = transport.songMode.load();
        const auto tps = transport.ticksPerSample();
        double ticks = 0.0;
        if (songMode)
        {
            const auto ls = transport.loopStart.load(), le = transport.loopEnd.load();
            ticks = le > ls ? le - ls : transport.songEnd.load();
            if (ticks <= 0.0)
                throw RemoteError ("invalid", "The song is empty, so playback does not loop; use seconds instead");
            if (le <= ls && song.hasLoop() && song.loopOff)
                job->warnings.add ("The Playlist's loop range is switched off, so playback repeats the whole song: that is what is captured");
            else if (le <= ls)
                job->warnings.add ("No loop region is on: the whole song repeats, so one pass is the whole song");
        }
        else if (! song.patterns.empty())
            ticks = (double) std::max<std::int64_t> (1, song.patterns[(std::size_t) std::clamp (song.currentPattern, 0, (int) song.patterns.size() - 1)]
                                                            .effectiveLength (song.meter()));
        if (tps > 0.0 && ticks > 0.0 && ticks / tps * loops > maxSeconds * rate * 1.01)
            throw RemoteError ("limit", ("At this tempo " + juce::String (loops) + " pass(es) take about " + juce::String (ticks / tps * loops / rate, 1)
                                         + " s; one capture holds at most " + juce::String (maxSeconds, 0) + " s")
                                            .toStdString());
        request.mode = LiveListen::Mode::loops;
        request.passes = loops;
        request.maxFrames = (std::int64_t) std::llround (maxSeconds * rate);
        request.maxWaitFrames = (std::int64_t) std::llround (maxWaitSeconds * rate);
        bufferFrames = (std::size_t) request.maxFrames + (std::size_t) std::llround (4.0 * rate); // (blocks and delay compensation)
        job->deadlineMs = job->createdMs + 1000.0 * (maxWaitSeconds + maxSeconds + 15.0);
    }
    else
    {
        request.mode = LiveListen::Mode::frames;
        request.frames = std::max<std::int64_t> (1, std::llround (seconds * rate));
        bufferFrames = (std::size_t) request.frames;
        job->deadlineMs = job->createdMs + 1000.0 * (seconds + 15.0);
        if (! transport.playing.load())
            job->warnings.add ("Playback is stopped: this captures what the Master plays anyway (live notes, effect tails, or silence)");
    }
    if (! listen.arm (request, bufferFrames))
        throw RemoteError ("failed", ("Can't set aside " + juce::String ((double) bufferFrames * 8.0 / 1048576.0, 0) + " MB for the capture").toStdString());
    job->usesCapture = true;
    auto& kept = *job;
    jobs[job->id] = std::move (job);
    startTimer (50);
    return describe (kept);
}

void ListenService::finishFailed (Job& job, const juce::String& code, const juce::String& why)
{
    if (job.usesCapture)
    {
        engine.getMeters().listen.release();
        job.usesCapture = false;
    }
    job.phase = Phase::failed;
    job.code = code;
    job.error = why;
    job.finishedMs = nowMs();
}

void ListenService::startWriter (Job& job)
{
    job.capture = engine.getMeters().listen.progress();
    job.phase = Phase::writing;
    auto* j = &job;
    auto* listen = &engine.getMeters().listen;
    j->worker = std::thread ([j, listen] {
        std::vector<float> l, r;
        const auto ok = listen->take (l, r);
        listen->release();
        if (! ok)
            j->workerError = "The capture could not be read back";
        else if (writeWav (j->file, l, r, j->rate, j->workerError))
        {
            auto facts = audioFacts (j->file, l, r, j->rate);
            auto* o = facts.getDynamicObject();
            const auto& c = j->capture;
            o->setProperty ("tap", "masterPostFader");
            // latencySamples: the Master's delay compensation (how far its output lags the transport); alignmentSamples:
            // how far the capture's boundaries were moved for it (loops: by the latency; seconds: not at all)
            o->setProperty ("latencySamples", c.latency);
            o->setProperty ("alignmentSamples", j->kind == Kind::loops ? c.latency : 0);
            if (j->kind == Kind::loops)
            {
                o->setProperty ("loopKind", loopKindName (c.loopKind));
                o->setProperty ("loopStartTicks", c.loopStartTick);
                o->setProperty ("loopEndTicks", c.loopEndTick);
                o->setProperty ("passes", c.passesDone);
                juce::Array<juce::var> wraps;
                for (int k = 1; k < c.boundaryCount - 1; ++k) // (the passes' joins inside the file)
                    wraps.add ((juce::int64) c.boundaries[(std::size_t) k]);
                o->setProperty ("wrapOffsets", wraps);
                o->setProperty ("framesWaited", (juce::int64) c.framesWaited);
            }
            else
            {
                o->setProperty ("requestedSeconds", j->seconds);
                o->setProperty ("loopKind", loopKindName (c.loopKind));
                if (c.loopKind != LiveListen::LoopKind::none)
                {
                    o->setProperty ("loopStartTicks", c.loopStartTick);
                    o->setProperty ("loopEndTicks", c.loopEndTick);
                }
                // the starts of a new pass heard inside the file: Song-mode wraps and Pattern-mode repetitions alike
                o->setProperty ("loopWraps", c.joinsTotal);
                juce::Array<juce::var> joins;
                for (int k = 0; k < c.joinCount; ++k)
                    joins.add ((juce::int64) c.joins[(std::size_t) k]);
                o->setProperty ("wrapOffsets", joins);
                o->setProperty ("wrapOffsetsTruncated", c.joinsTotal > c.joinCount);
                juce::Array<juce::var> warnings;
                if (c.joinsUnknownAtStart)
                    warnings.add ("The Master's delay compensation (" + juce::String (c.latency) + " samples) is longer than an audio block: a pass "
                                  "start in the first " + juce::String (c.latency) + " frames may be missing from wrapOffsets");
                if (c.latencyChanged)
                    warnings.add ("The Master's delay compensation changed during the capture; latencySamples is the value at its start");
                if (c.loopChangedDuring)
                    warnings.add ("The loop that plays changed during the capture (mode, range or pattern); loopKind is the one at its start");
                o->setProperty ("warnings", warnings);
                o->setProperty ("transportStoppedAtStart", c.startedStopped);
                o->setProperty ("transportStoppedDuring", c.stoppedDuring);
                o->setProperty ("positionJumped", c.jumpedDuring);
            }
            j->workerMetadata = facts;
            j->workerOk = true;
        }
        j->workerDone.store (true);
    });
    job.usesCapture = false; // (the worker releases it)
}

void ListenService::advance (Job& job)
{
    if (job.phase == Phase::writing)
    {
        if (job.workerDone.load())
        {
            if (job.worker.joinable())
                job.worker.join();
            job.finishedMs = nowMs();
            if (job.workerOk)
            {
                job.metadata = job.workerMetadata;
                if (auto* o = job.metadata.getDynamicObject())
                {
                    auto warnings = o->getProperty ("warnings");
                    juce::Array<juce::var> all;
                    for (const auto& w : job.warnings)
                        all.add (w);
                    if (auto* a = warnings.getArray())
                        all.addArray (*a);
                    o->setProperty ("warnings", all);
                }
                job.phase = Phase::ready;
            }
            else
            {
                job.phase = Phase::failed;
                job.code = "failed";
                job.error = job.workerError;
            }
        }
        return;
    }
    if (job.phase != Phase::waiting && job.phase != Phase::capturing)
        return;

    auto& listen = engine.getMeters().listen;
    if (engine.getSong().projectId != job.projectId)
    {
        listen.cancel();
        return finishFailed (job, "changed", "Another project was opened during the capture; nothing was kept");
    }
    const auto p = listen.progress();
    switch (p.state)
    {
        case LiveListen::State::waiting: job.phase = Phase::waiting; break;
        case LiveListen::State::capturing: job.phase = Phase::capturing; break;
        case LiveListen::State::complete: return startWriter (job);
        case LiveListen::State::failed:
        {
            const auto [code, why] = failureText (p.failure);
            return finishFailed (job, code, why);
        }
        default: return finishFailed (job, "failed", "The capture ended unexpectedly");
    }
    job.capture.passesDone = p.passesDone;
    job.capture.framesKept = p.framesKept;
    if (nowMs() > job.deadlineMs)
    {
        listen.cancel();
        finishFailed (job, "failed",
                      job.phase == Phase::waiting ? "Timed out waiting for the audio to start (is the audio device running?)"
                                                  : "Timed out: the audio stopped arriving (is the audio device running?)");
    }
}

void ListenService::timerCallback()
{
    for (auto& [id, job] : jobs)
        advance (*job);
    forget();
    if (active() == nullptr)
        stopTimer();
}

juce::var ListenService::describe (const Job& job) const
{
    juce::var out;
    if (job.phase == Phase::ready && job.metadata.getDynamicObject() != nullptr)
        out = job.metadata.clone(); // (a deep copy: the stored facts stay as they are)
    else
        out = object ({});
    auto* o = out.getDynamicObject();
    o->setProperty ("jobId", job.id);
    o->setProperty ("state", phaseName ((int) job.phase));
    o->setProperty ("mode", job.kind == Kind::loops ? "loops" : job.kind == Kind::seconds ? "seconds" : "last_seconds");
    if (job.requestId.isNotEmpty())
        o->setProperty ("requestId", job.requestId);
    if (job.kind == Kind::loops)
    {
        o->setProperty ("loops", job.loops);
        o->setProperty ("passesDone", job.capture.passesDone);
    }
    else
        o->setProperty ("requestedSeconds", job.seconds);
    if (job.phase == Phase::waiting || job.phase == Phase::capturing)
        o->setProperty ("framesCaptured", (juce::int64) job.capture.framesKept);
    o->setProperty ("elapsedSeconds", std::round ((nowMs() - job.createdMs) / 10.0) / 100.0);
    if (job.phase == Phase::failed || job.phase == Phase::cancelled)
    {
        o->setProperty ("error", job.error);
        o->setProperty ("code", job.code);
    }
    if (job.phase != Phase::ready && ! job.warnings.isEmpty())
    {
        juce::Array<juce::var> w;
        for (const auto& s : job.warnings)
            w.add (s);
        o->setProperty ("warnings", w);
    }
    return out;
}

juce::var ListenService::status (const juce::var& args)
{
    if (auto* p = args.getDynamicObject())
        for (const auto& property : p->getProperties())
            if (property.name.toString() != "jobId")
                invalid ("Unknown field: " + property.name.toString());
    auto& job = jobOf (args);
    advance (job);
    return describe (job);
}

juce::var ListenService::cancel (const juce::var& args)
{
    if (auto* p = args.getDynamicObject())
        for (const auto& property : p->getProperties())
            if (property.name.toString() != "jobId")
                invalid ("Unknown field: " + property.name.toString());
    auto& job = jobOf (args);
    advance (job);
    if (job.phase == Phase::waiting || job.phase == Phase::capturing)
    {
        engine.getMeters().listen.release();
        job.usesCapture = false;
        job.phase = Phase::cancelled;
        job.code = "cancelled";
        job.error = "Cancelled; nothing was kept";
        job.finishedMs = nowMs();
    }
    return describe (job);
}
} // namespace lynx
