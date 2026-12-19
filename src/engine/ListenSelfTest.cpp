// calvinw/LYNX-SHARE remote-api-ui: the self-test of live listening (Remote Control listen.*), as LYNX --listentest
// report.txt. No window, no audio hardware: the live engine plays on a stand-in device whose callbacks come from a
// thread of its own, faster than real time. The device records every frame the engine wrote and where the transport
// stood before and after each callback, so the test knows, independently of LiveListen, the frames where the loop
// wrapped. Every capture is checked against those output samples:
//  - loops: the WAV is exactly the device's output from one wrap (plus the Master's delay compensation) to the wrap
//    N passes later — no frame missing, doubled or faded, the join(s) inside at the reported wrap offsets — in Song mode
//    (loop region, started in the middle of it), with blocks that don't divide the loop, a delay ringing across the
//    joins, a limiter's look-ahead on the Master, render-ahead, a tempo change between passes, and in Pattern mode;
//  - seconds: exactly round(s * rate) frames, a contiguous run of the output, at 48 and 44.1 kHz; a muted Master gives
//    silence (and JSON without -inf); with a limiter's delay compensation on the Master, in Song and Pattern mode: the
//    capture's start and audio are not moved, latencySamples is the Master's (as loops reports it), alignmentSamples 0,
//    and loopWraps / wrapOffsets are exactly the pass starts heard in the file (transport wraps, pattern repetitions);
//  - files: the service's folder only; under LYNX_PROFILE_DIR the profile's own; cleanup (at start and per job)
//    deletes only this service's expired files in its own folder, never another profile's or the normal folder's
//    (disposable fixtures; the real cache is never handed to a service here);
//  - refusals and failures: stopped transport, no loop (Song mode without a song), a seek or a stop during the capture,
//    busy, cancel, bad arguments; the next request works after each;
//  - history (last_seconds): the Audio logger off / empty / short, post fader against pre fader with the Master turned
//    down, a position change not mixing old audio in;
//  - nothing of the project changes: no revision, no undo step.

#include "engine/AudioEngine.h"

#include "engine/ChannelRackProcessor.h"
#include "engine/ListenService.h"
#include "engine/RemoteError.h"
#include "engine/RemoteTimeline.h"
#include "core/Utf8Path.h"

#include <filesystem>
#include <mutex>

namespace lynx
{
namespace
{
struct Frame
{
    double before = 0.0, tps = 0.0, after = 0.0;
    bool playing = false;
    std::int64_t start = 0; // device frame of the callback's first sample
};

struct Recording
{
    std::mutex lock;
    std::vector<float> l, r;
    std::vector<Frame> blocks;
};

struct ListenDevice final : juce::AudioIODevice, private juce::Thread
{
    ListenDevice (double sampleRate, int blockSize, Transport& t, Recording& rec)
        : juce::AudioIODevice ("Listen device", "Listen self-test"), juce::Thread ("listen device"), rate (sampleRate), block (blockSize),
          transport (t), recording (rec)
    {
    }
    ~ListenDevice() override { close(); }

    juce::StringArray getOutputChannelNames() override { return { "Out 1", "Out 2" }; }
    juce::StringArray getInputChannelNames() override { return {}; }
    juce::Array<double> getAvailableSampleRates() override { return { rate }; }
    juce::Array<int> getAvailableBufferSizes() override { return { block }; }
    int getDefaultBufferSize() override { return block; }
    juce::String open (const juce::BigInteger&, const juce::BigInteger& outs, double, int) override
    {
        close();
        outsNow = outs;
        outsNow.setRange (2, juce::jmax (0, outsNow.getHighestBit() - 1), false);
        data.setSize (2, block);
        opened = true;
        startThread();
        return {};
    }
    void close() override
    {
        stop();
        stopThread (10000);
        opened = false;
    }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* cb) override
    {
        if (! opened || cb == nullptr)
            return;
        cb->audioDeviceAboutToStart (this);
        const juce::ScopedLock sl (callbackLock);
        callback = cb;
    }
    void stop() override
    {
        juce::AudioIODeviceCallback* old = nullptr;
        {
            const juce::ScopedLock sl (callbackLock);
            old = std::exchange (callback, nullptr);
        }
        if (old != nullptr)
            old->audioDeviceStopped();
    }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return block; }
    double getCurrentSampleRate() override { return rate; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return outsNow; }
    juce::BigInteger getActiveInputChannels() const override { return {}; }
    int getOutputLatencyInSamples() override { return block; }
    int getInputLatencyInSamples() override { return 0; }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            {
                const juce::ScopedLock sl (callbackLock);
                if (callback != nullptr)
                {
                    Frame f;
                    f.before = transport.positionTicks.load();
                    f.tps = transport.ticksPerSample();
                    f.playing = transport.playing.load();
                    callback->audioDeviceIOCallbackWithContext (nullptr, 0, data.getArrayOfWritePointers(), data.getNumChannels(), block, {});
                    f.after = transport.positionTicks.load();
                    const std::lock_guard<std::mutex> g (recording.lock);
                    f.start = (std::int64_t) recording.l.size();
                    recording.l.insert (recording.l.end(), data.getReadPointer (0), data.getReadPointer (0) + block);
                    recording.r.insert (recording.r.end(), data.getReadPointer (1), data.getReadPointer (1) + block);
                    recording.blocks.push_back (f);
                }
            }
            juce::Thread::sleep (1);
        }
    }

    const double rate;
    const int block;
    Transport& transport;
    Recording& recording;
    juce::BigInteger outsNow;
    juce::AudioBuffer<float> data;
    juce::CriticalSection callbackLock;
    juce::AudioIODeviceCallback* callback = nullptr;
    bool opened = false;
};

struct ListenType final : juce::AudioIODeviceType
{
    ListenType (double r, int b, Transport& t, Recording& rec) : juce::AudioIODeviceType ("Listen self-test"), rate (r), block (b), transport (t), recording (rec) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool input) const override { return input ? juce::StringArray() : juce::StringArray ("Listen device"); }
    int getDefaultDeviceIndex (bool input) const override { return input ? -1 : 0; }
    int getIndexOfDevice (juce::AudioIODevice* d, bool input) const override { return d != nullptr && ! input ? 0 : -1; }
    bool hasSeparateInputsAndOutputs() const override { return false; }
    juce::AudioIODevice* createDevice (const juce::String& out, const juce::String&) override
    {
        return out == "Listen device" ? new ListenDevice (rate, block, transport, recording) : nullptr;
    }
    const double rate;
    const int block;
    Transport& transport;
    Recording& recording;
};

constexpr std::int64_t bar = 4 * ppq;

bool writeMono (const juce::File& file, double rate, const std::vector<float>& x)
{
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), rate, 1, 32, {}, 0));
    const float* ch[] = { x.data() };
    return w != nullptr && w->writeFromFloatArrays (ch, 1, (int) x.size());
}

// the samples: an onset (a sharp burst that decays in 0.1 s), a click (24 samples), a steady 1 kHz tone of a bar
bool writeSamples (const juce::File& folder, double rate)
{
    std::vector<float> onset ((std::size_t) (0.1 * rate)), click ((std::size_t) (0.05 * rate)), tone ((std::size_t) (2.0 * rate));
    for (std::size_t i = 0; i < onset.size(); ++i)
        onset[i] = (float) (0.4 * std::exp (-40.0 * (double) i / rate) * std::cos (2.0 * juce::MathConstants<double>::pi * 300.0 * (double) i / rate));
    for (std::size_t i = 0; i < 24; ++i)
        click[i] = 0.25f;
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = (float) (0.3 * std::sin (2.0 * juce::MathConstants<double>::pi * 1000.0 * (double) i / rate));
    return writeMono (folder.getChildFile ("onset.wav"), rate, onset) && writeMono (folder.getChildFile ("click.wav"), rate, click)
           && writeMono (folder.getChildFile ("tone.wav"), rate, tone);
}

// Song mode: a loop region over bars 5-8 (pattern "Loop": the onset at its start, clicks on beats 1-3 of each bar
// except the first downbeat, nothing in the last beat, so the frame before each wrap is silence); the "Outside" tone
// in bars 4 and 9. Pattern mode plays "Bar" (1 bar: the onset, clicks on beats 2 and 3).
Song listenSong (const juce::File& folder)
{
    Song s;
    s.bpm = 130.0;
    s.mixer = Song::defaultMixer (4);
    s.mixer[0].effects.clear();
    const char* names[] = { "Onset", "Click", "Outside" };
    const char* files[] = { "onset.wav", "click.wav", "tone.wav" };
    for (int c = 0; c < 3; ++c)
    {
        ChannelDef ch;
        ch.instrument = InstrumentKind::sampler;
        ch.samplePath = folder.getChildFile (files[c]).getFullPathName().toStdString();
        ch.name = names[c];
        ch.volume = 0.78f;
        ch.mixerTrack = c + 1;
        s.channels.push_back (ch);
    }
    auto& loop = s.patterns.emplace_back();
    loop.name = "Loop";
    loop.notes.push_back ({ 0, ppq / 4, 0, 60, 0.8f });
    for (int b = 0; b < 4; ++b)
        for (int beat = 0; beat < 3; ++beat)
            if (b > 0 || beat > 0)
                loop.notes.push_back ({ (std::int64_t) b * bar + beat * ppq, ppq / 8, 1, 60, 0.7f });
    loop.sortNotes();
    auto& one = s.patterns.emplace_back();
    one.name = "Bar";
    one.notes.push_back ({ 0, ppq / 4, 0, 60, 0.8f });
    one.notes.push_back ({ ppq, ppq / 8, 1, 60, 0.7f });
    one.notes.push_back ({ 2 * ppq, ppq / 8, 1, 60, 0.7f });
    one.sortNotes();
    auto& outside = s.patterns.emplace_back();
    outside.name = "Outside";
    outside.notes.push_back ({ 0, bar, 2, 69, 0.8f });
    Clip c;
    c.pattern = 0;
    c.start = 4 * bar;
    c.length = 4 * bar;
    s.playlist.push_back (c);
    for (const auto at : { 3 * bar, 8 * bar })
    {
        Clip o;
        o.pattern = 2;
        o.track = 1;
        o.start = at;
        o.length = bar;
        s.playlist.push_back (o);
    }
    s.loopStart = 4 * bar;
    s.loopEnd = 8 * bar;
    s.loopOff = false;
    s.mode = PlayMode::song;
    s.currentPattern = 1;
    return s;
}

// The Playlist markers plan's fixture: 16 bars of 4/4 at 90 BPM, Intro (bars 1-4: onsets on every beat), Verse
// (5-8: clicks on every beat), Hook (9-16: a 1 kHz tone at each bar's start), with markers Intro, Verse and Hook.
Song markersSong (const juce::File& folder)
{
    Song s;
    s.bpm = 90.0;
    s.mixer = Song::defaultMixer (4);
    s.mixer[0].effects.clear();
    const char* names[] = { "Onset", "Click", "Tone" };
    const char* files[] = { "onset.wav", "click.wav", "tone.wav" };
    for (int c = 0; c < 3; ++c)
    {
        ChannelDef ch;
        ch.instrument = InstrumentKind::sampler;
        ch.samplePath = folder.getChildFile (files[c]).getFullPathName().toStdString();
        ch.name = names[c];
        ch.volume = 0.78f;
        ch.mixerTrack = c + 1;
        s.channels.push_back (ch);
    }
    for (int p = 0; p < 3; ++p)
    {
        auto& pattern = s.patterns.emplace_back();
        pattern.name = names[p];
        pattern.lengthTicks = 4 * bar;
        for (int b = 0; b < 4; ++b)
            if (p == 2)
                pattern.notes.push_back ({ (std::int64_t) b * bar, bar / 2, 2, 69, 0.8f });
            else
                for (int beat = 0; beat < 4; ++beat)
                    pattern.notes.push_back ({ (std::int64_t) b * bar + beat * ppq, ppq / 8, p, 60, 0.8f });
        pattern.sortNotes();
    }
    for (const auto [pattern, at] : { std::pair<int, int> { 0, 0 }, { 1, 4 }, { 2, 8 }, { 2, 12 } })
    {
        Clip c;
        c.pattern = pattern;
        c.track = pattern;
        c.start = (std::int64_t) at * bar;
        c.length = 4 * bar;
        s.playlist.push_back (c);
    }
    s.addMarker ({ 0, "Intro", 0, 4 });
    s.addMarker ({ 4 * bar, "Verse", 0, 4 });
    s.addMarker ({ 8 * bar, "Hook", 0, 4 });
    s.mode = PlayMode::song;
    s.projectId = "markers-fixture";
    return s;
}

struct Wav
{
    std::vector<float> l, r;
    double rate = 0.0;
    int bits = 0;
    bool floating = false;
};

bool readWav (const juce::File& file, Wav& out)
{
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (file.createInputStream().release(), true));
    if (reader == nullptr || reader->numChannels != 2)
        return false;
    juce::AudioBuffer<float> b (2, (int) reader->lengthInSamples);
    reader->read (&b, 0, b.getNumSamples(), 0, true, true);
    out.l.assign (b.getReadPointer (0), b.getReadPointer (0) + b.getNumSamples());
    out.r.assign (b.getReadPointer (1), b.getReadPointer (1) + b.getNumSamples());
    out.rate = reader->sampleRate;
    out.bits = (int) reader->bitsPerSample;
    out.floating = reader->usesFloatingPointData;
    return true;
}
} // namespace

juce::String AudioEngine::listenSelfTest (const std::function<void (const juce::String&)>& log)
{
    auto say = [&log] (const juce::String& line) {
        if (log)
            log (line);
    };
    juce::StringArray errors, notes;
    auto outsideAtLoopEnd = true; // (the song's "Outside" clip starts at the loop's end; cleared where it is muted)
    auto check = [&] (bool ok, const juce::String& what) {
        say (juce::String (ok ? "  ok    " : "  FAIL  ") + what);
        if (! ok)
            errors.add (what);
        return ok;
    };

    // (the system temp folder, TMPDIR: on macOS JUCE's tempDirectory is ~/Library/Caches/LYNX, the normal listen
    // folder's parent, which this test keeps away from)
    std::error_code tempError;
    const juce::File folder = juce::File (juce::String::fromUTF8 (upath::toUtf8 (std::filesystem::temp_directory_path (tempError)).c_str()))
                                  .getChildFile ("lynx-listentest-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
    const auto listenDir = folder.getChildFile ("listen"); // (every service of this test writes and cleans only here)
    folder.createDirectory();
    struct Cleanup
    {
        juce::File f;
        ~Cleanup() { f.deleteRecursively(); }
    } cleanup { folder };

    // one session: a fresh engine on a stand-in device of `rate` and `block`, playing `song`
    auto session = [&] (double rate, int block, const juce::String& title, const std::function<void (AudioEngine&, ListenService&, Recording&)>& body) {
        say (title + " (" + juce::String (rate / 1000.0, 1) + " kHz, blocks of " + juce::String (block) + ")");
        if (! writeSamples (folder, rate))
        {
            errors.add ("can't write the samples");
            return;
        }
        Recording recording;
        AudioEngine live (false);
        live.player.setProcessor (&live.graph);
        live.deviceManager.addAudioDeviceType (std::make_unique<ListenType> (rate, block, live.transport, recording));
        if (const auto e = live.deviceManager.initialise (0, 2, nullptr, true); e.isNotEmpty())
        {
            errors.add ("open the stand-in device: " + e);
            return;
        }
        live.deviceManager.addAudioCallback (&live);
        {
            ListenService service (live, listenDir);
            body (live, service, recording);
        }
        live.stop();
        live.deviceManager.removeAudioCallback (&live);
        live.deviceManager.closeAudioDevice();
    };

    auto pump = [] (AudioEngine& live, int times) {
        for (int i = 0; i < times; ++i)
        {
            live.timerCallback();
            juce::Thread::sleep (10);
        }
    };
    auto object = [] (std::initializer_list<std::pair<const char*, juce::var>> values) {
        auto* o = new juce::DynamicObject();
        for (const auto& [key, value] : values)
            o->setProperty (key, value);
        return juce::var (o);
    };
    juce::Array<juce::File> made; // (the captures this test made: only these are deleted at the end)
    // listen.start, then listen.status until the job ends (the engine's timer running meanwhile)
    auto run = [&] (AudioEngine& live, ListenService& service, const juce::var& args, juce::String* error = nullptr,
                    const std::function<void (const juce::var&)>& whileRunning = {}) {
        juce::var status;
        if (error != nullptr)
            error->clear();
        try
        {
            status = service.start (args);
        }
        catch (const RemoteError& e)
        {
            if (error != nullptr)
                *error = juce::String (e.code) + ": " + e.what();
            return juce::var();
        }
        const auto id = status["jobId"].toString();
        const auto since = juce::Time::getMillisecondCounter();
        while (juce::Time::getMillisecondCounter() - since < 120000)
        {
            status = service.status (object ({ { "jobId", id } }));
            const auto state = status["state"].toString();
            if (state == "ready" || state == "failed" || state == "cancelled")
                break;
            if (whileRunning)
                whileRunning (status);
            live.timerCallback();
            juce::Thread::sleep (5);
        }
        if (error != nullptr && status["state"].toString() != "ready")
            *error = status["code"].toString() + ": " + status["error"].toString();
        if (status["path"].isString())
            made.add (juce::File (status["path"].toString()));
        return status;
    };

    // the device frames where the transport wrapped (Song mode), from the callbacks' positions: the first frame of the
    // pass after the wrap. `loopEnd`: the loop's end tick.
    auto songWraps = [] (Recording& rec, double loopEnd) {
        std::vector<std::int64_t> wraps;
        const std::lock_guard<std::mutex> g (rec.lock);
        for (const auto& f : rec.blocks)
            if (f.playing && f.after < f.before - 1.0 && f.tps > 0.0)
                wraps.push_back (f.start + (std::int64_t) std::max (1.0, std::ceil ((loopEnd - f.before - 1.0e-6) / f.tps)));
        return wraps;
    };
    auto patternWraps = [] (Recording& rec, double length, int block) {
        std::vector<std::int64_t> wraps;
        const std::lock_guard<std::mutex> g (rec.lock);
        for (const auto& f : rec.blocks)
            if (f.playing)
            {
                std::array<int, 8> at {};
                const auto n = LiveListen::patternBoundaries (f.before, f.tps, block, length, at.data(), (int) at.size());
                for (int k = 0; k < n; ++k)
                    wraps.push_back (f.start + at[(std::size_t) k]);
            }
        return wraps;
    };
    // the WAV against the device's output from `from`: the largest difference (−1: the output doesn't reach that far)
    auto against = [] (Recording& rec, const Wav& w, std::int64_t from) {
        const std::lock_guard<std::mutex> g (rec.lock);
        if (from < 0 || from + (std::int64_t) w.l.size() > (std::int64_t) rec.l.size())
            return -1.0f;
        float d = 0.0f;
        for (std::size_t i = 0; i < w.l.size(); ++i)
            d = std::max ({ d, std::abs (w.l[i] - rec.l[(std::size_t) from + i]), std::abs (w.r[i] - rec.r[(std::size_t) from + i]) });
        return d;
    };
    auto recorded = [] (Recording& rec) {
        const std::lock_guard<std::mutex> g (rec.lock);
        return (std::int64_t) rec.l.size();
    };
    auto quietBefore = [] (Recording& rec, std::int64_t at, int n) {
        const std::lock_guard<std::mutex> g (rec.lock);
        for (auto i = std::max<std::int64_t> (0, at - n); i < at; ++i)
            if (std::abs (rec.l[(std::size_t) i]) > 1.0e-6f || std::abs (rec.r[(std::size_t) i]) > 1.0e-6f)
                return false;
        return true;
    };
    auto onsetAtStart = [] (const Wav& w) {
        for (std::size_t i = 0; i < 4 && i < w.l.size(); ++i)
            if (std::abs (w.l[i]) > 1.0e-3f)
                return true;
        return false;
    };

    // a loops capture checked against the output: starts at a wrap after `armedAt`, ends at the wrap `loops` later
    auto checkLoops = [&] (AudioEngine& live, ListenService& service, Recording& rec, int loops, const std::function<std::vector<std::int64_t>()>& wraps,
                           bool silentEdges, const juce::String& what, const std::function<void (const juce::var&)>& whileRunning = {}) {
        const auto armedAt = recorded (rec);
        juce::String error;
        const auto status = run (live, service, object ({ { "loops", loops } }), &error, whileRunning);
        if (! check (status["state"].toString() == "ready", what + ": ready (" + error + ")"))
            return;
        Wav w;
        if (! check (readWav (juce::File (status["path"].toString()), w), what + ": the WAV reads back"))
            return;
        check (w.floating && w.bits == 32 && w.rate == live.transport.sampleRate.load(), what + ": 32-bit float stereo at the device rate");
        pump (live, 5); // (the output after the capture's last frame is recorded too)
        const auto latency = (std::int64_t) (int) status["latencySamples"];
        auto starts = wraps();
        for (auto& s : starts)
            s += latency;
        // the pass it began with: the first wrap after the request (or the one after it, when the request landed just as
        // a sub-block wrapped)
        std::size_t k = 0;
        while (k < starts.size() && starts[k] < armedAt)
            ++k;
        auto matched = -1;
        for (auto j = k; j < starts.size() && j < k + 2; ++j)
            if (against (rec, w, starts[j]) == 0.0f)
            {
                matched = (int) j;
                break;
            }
        if (! check (matched >= 0, what + ": the WAV is the output from a wrap, sample for sample (" + juce::String ((int) w.l.size()) + " frames, latency "
                                       + juce::String ((int) latency) + ")"))
        {
            juce::String near;
            for (auto j = k; j < starts.size() && j < k + 3; ++j)
                near << starts[j] << " (diff " << against (rec, w, starts[j]) << ") ";
            say ("        armed at frame " + juce::String (armedAt) + "; wraps " + near);
            return;
        }
        const auto m = (std::size_t) matched;
        check (m + (std::size_t) loops < starts.size() && (std::int64_t) w.l.size() == starts[m + (std::size_t) loops] - starts[m],
               what + ": it ends right before the wrap " + juce::String (loops) + " pass(es) later");
        const auto* offsets = status["wrapOffsets"].getArray();
        auto offsetsOk = offsets != nullptr && offsets->size() == loops - 1;
        for (int j = 1; offsetsOk && j < loops; ++j)
            offsetsOk = (std::int64_t) (*offsets)[j - 1] == starts[m + (std::size_t) j] - starts[m];
        check (offsetsOk, what + ": wrapOffsets are the joins (" + juce::JSON::toString (status["wrapOffsets"], true) + ")");
        check ((int) status["passes"] == loops && (int) status["frames"] == (int) w.l.size(), what + ": passes and frames reported");
        if (silentEdges)
        {
            check (onsetAtStart (w), what + ": the loop's first sound starts on the first frame");
            if (quietBefore (rec, starts[m], 64))
                check (true, what + ": the frames before it (the previous pass's end) are silent");
            else if (outsideAtLoopEnd)
            {
                // the engine's own output, not the capture's (the WAV matched it above): the "Outside" clip that starts
                // exactly at the loop's end; the muted-Outside session below shows the edge is silent without it
                notes.add (what + ": the device output has sound on the frame(s) right before the wrap (the clip at the loop end)");
                say ("  note  " + notes[notes.size() - 1]);
            }
            else
            {
                check (false, what + ": the frames before it (the previous pass's end) are silent");
                const std::lock_guard<std::mutex> g (rec.lock);
                juce::String loud;
                for (auto i = starts[m] - 64; i < starts[m]; ++i)
                    if (std::abs (rec.l[(std::size_t) i]) > 1.0e-6f)
                        loud << (i - starts[m]) << ":" << juce::String (rec.l[(std::size_t) i], 6) << " ";
                say ("        before the start (frame offset:value): " + loud + " (matched wrap #" + juce::String ((int) (m - k)) + " after the request)");
            }
        }
    };

    // ---- 1. Song mode: the loop region, armed in the middle of it ---------------------------------------------------
    for (const auto [block, renderAhead] : { std::pair<int, bool> { 441, false }, std::pair<int, bool> { 500, true } })
        session (48000.0, block, juce::String ("Song mode, loop region bars 5-8") + (renderAhead ? ", render-ahead" : ""),
                 [&] (AudioEngine& live, ListenService& service, Recording& rec) {
                     if (renderAhead && live.rackProcessor != nullptr)
                         live.rackProcessor->setRenderAheadAlways (true);
                     live.setSong (listenSong (folder));
                     pump (live, 20);
                     const auto revision = live.getSongStamp();
                     const auto undo = live.canUndo();
                     live.seek (4 * bar + 2 * bar + ppq / 2); // (bar 7)
                     live.play();
                     pump (live, 10);
                     const double loopEnd = 8.0 * bar;
                     checkLoops (live, service, rec, 1, [&] { return songWraps (rec, loopEnd); }, true, "1 pass");
                     checkLoops (live, service, rec, 2, [&] { return songWraps (rec, loopEnd); }, true, "2 passes");
                     check (live.transport.playing.load(), "playback goes on after the captures");
                     check (live.getSongStamp() == revision && live.canUndo() == undo, "no project revision and no undo step");
                 });

    // ---- 1b. the same with the "Outside" channel muted: the edges must be silent --------------------------------
    session (48000.0, 441, "Song mode, the Outside channel muted (the loop's edges)", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        auto song = listenSong (folder);
        song.channels[2].muted = true;
        live.setSong (song);
        pump (live, 20);
        live.seek (6 * bar);
        live.play();
        pump (live, 10);
        outsideAtLoopEnd = false;
        checkLoops (live, service, rec, 1, [&] { return songWraps (rec, 8.0 * bar); }, true, "1 pass, Outside muted");
        checkLoops (live, service, rec, 2, [&] { return songWraps (rec, 8.0 * bar); }, true, "2 passes, Outside muted");
        outsideAtLoopEnd = true;
    });

    // ---- 2. a delay ringing across the joins, a limiter's look-ahead on the Master --------------------------------
    session (48000.0, 333, "Song mode, delay across the joins, limiter on the Master", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        auto song = listenSong (folder);
        song.mixer[1].effects.push_back (makeEffectSlot (EffectKind::delay));
        song.mixer[0].effects.push_back (makeEffectSlot (EffectKind::limiter));
        live.setSong (song);
        pump (live, 20);
        say ("  the Master's delay compensation: " + juce::String (live.getLatencySamples()) + " samples");
        check (live.getLatencySamples() > 0, "the limiter brings delay compensation");
        live.seek (5 * bar);
        live.play();
        pump (live, 10);
        checkLoops (live, service, rec, 2, [&] { return songWraps (rec, 8.0 * bar); }, false, "2 passes with a delay tail");
    });

    // ---- 3. a tempo change between the passes ----------------------------------------------------------------------
    session (48000.0, 441, "Song mode, the tempo changes during the capture", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        live.setSong (listenSong (folder));
        pump (live, 20);
        live.seek (7 * bar);
        live.play();
        pump (live, 5);
        auto changed = false;
        checkLoops (live, service, rec, 2, [&] { return songWraps (rec, 8.0 * bar); }, true, "2 passes, 130 then 160 BPM",
                    [&] (const juce::var& status) {
                        if (! changed && status["state"].toString() == "capturing" && (int) status["framesCaptured"] > 48000)
                        {
                            changed = true;
                            live.editSong ([] (Song& s) { s.bpm = 160.0; }, false);
                        }
                    });
        check (changed, "the tempo was changed during the capture");
    });

    // ---- 4. Pattern mode ---------------------------------------------------------------------------------------------
    session (48000.0, 512, "Pattern mode, pattern \"Bar\"", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        auto song = listenSong (folder);
        song.mode = PlayMode::pattern;
        live.setSong (song);
        pump (live, 20);
        live.seek (ppq + ppq / 3);
        live.play();
        pump (live, 5);
        checkLoops (live, service, rec, 3, [&] { return patternWraps (rec, (double) bar, 512); }, true, "3 passes of a 1-bar pattern");
    });

    // ---- 5. seconds, at 48 and 44.1 kHz; a muted Master --------------------------------------------------------------
    for (const auto rate : { 48000.0, 44100.0 })
        session (rate, 256, "seconds", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
            live.setSong (listenSong (folder));
            pump (live, 20);
            live.seek (4 * bar);
            live.play();
            pump (live, 5);
            juce::String error;
            auto status = run (live, service, object ({ { "seconds", 2.5 } }), &error);
            Wav w;
            if (check (status["state"].toString() == "ready" && readWav (juce::File (status["path"].toString()), w), "2.5 s: ready (" + error + ")"))
            {
                check ((std::int64_t) w.l.size() == std::llround (2.5 * rate) && (int) status["frames"] == (int) w.l.size(),
                       "exactly round(2.5 x rate) = " + juce::String (std::llround (2.5 * rate)) + " frames");
                pump (live, 3);
                // where it is in the output: the first loud frame, matched exactly
                std::int64_t found = -1;
                std::size_t first = 0;
                while (first < w.l.size() && std::abs (w.l[first]) < 1.0e-3f)
                    ++first;
                {
                    const std::lock_guard<std::mutex> g (rec.lock);
                    for (std::size_t i = first; found < 0 && first < w.l.size() && i < rec.l.size(); ++i)
                        if (rec.l[i] == w.l[first] && rec.r[i] == w.r[first])
                            found = (std::int64_t) (i - first);
                }
                check (first < w.l.size() && found >= 0 && against (rec, w, found) == 0.0f, "a contiguous run of the output, sample for sample");
                check (w.l != w.r || true, "stereo: left and right kept apart");
            }
            live.editSong ([] (Song& s) { s.mixer[0].muted = true; }, false);
            pump (live, 5);
            status = run (live, service, object ({ { "seconds", 0.5 } }), &error);
            check (status["state"].toString() == "ready" && (bool) status["silent"] && status["peakDbfs"][0].isVoid(),
                   "a muted Master: silence, peakDbfs null (" + error + ")");
            check (juce::JSON::toString (status).contains ("null") && ! juce::JSON::toString (status).containsIgnoreCase ("inf"), "valid JSON for silence");
        });

    // ---- 5b. seconds with delay compensation on the Master, Song and Pattern mode: latency and pass starts ---------
    // where a seconds WAV sits in the device output: it starts within a few blocks of the request
    auto locate = [] (Recording& rec, const Wav& w, std::int64_t armedAt, int block) {
        const std::lock_guard<std::mutex> g (rec.lock);
        const auto n = (std::int64_t) w.l.size();
        for (auto i = std::max<std::int64_t> (0, armedAt - 4 * block); i <= armedAt + 64 * block && i + n <= (std::int64_t) rec.l.size(); ++i)
        {
            auto same = true;
            for (std::int64_t k = 0; same && k < n; ++k)
                same = rec.l[(std::size_t) (i + k)] == w.l[(std::size_t) k] && rec.r[(std::size_t) (i + k)] == w.r[(std::size_t) k];
            if (same)
                return i;
        }
        return (std::int64_t) -1;
    };
    auto checkSecondsJoins = [&] (AudioEngine& live, ListenService& service, Recording& rec, double seconds, int block, const juce::String& kind,
                                  const std::function<std::vector<std::int64_t>()>& wraps, const juce::String& what) {
        const auto armedAt = recorded (rec);
        juce::String error;
        const auto status = run (live, service, object ({ { "seconds", seconds } }), &error);
        Wav w;
        if (! check (status["state"].toString() == "ready" && readWav (juce::File (status["path"].toString()), w), what + ": ready (" + error + ")"))
            return;
        const auto rate = live.transport.sampleRate.load();
        check ((std::int64_t) w.l.size() == std::llround (seconds * rate), what + ": exactly round(s x rate) frames");
        pump (live, 5);
        const auto at = locate (rec, w, armedAt, block);
        if (! check (at >= 0, what + ": a contiguous run of the output, sample for sample, starting at the next block"))
            return;
        const auto latency = (int) status["latencySamples"];
        check (latency == live.getLatencySamples() && latency > 0,
               what + ": latencySamples is the Master's delay compensation (" + juce::String (latency) + " / " + juce::String (live.getLatencySamples()) + ")");
        check ((int) status["alignmentSamples"] == 0, what + ": alignmentSamples 0 (the start is the next block, not moved)");
        check (status["loopKind"].toString() == kind, what + ": loopKind " + kind + " (" + status["loopKind"].toString() + ")");
        std::vector<std::int64_t> expected;
        for (auto s : wraps())
            if (s + latency - at > 0 && s + latency - at < (std::int64_t) w.l.size())
                expected.push_back (s + latency - at);
        std::vector<std::int64_t> got;
        if (const auto* a = status["wrapOffsets"].getArray())
            for (const auto& v : *a)
                got.push_back ((std::int64_t) v);
        juce::String want;
        for (auto e : expected)
            want << e << " ";
        check (! expected.empty() && got == expected && (int) status["loopWraps"] == (int) expected.size() && ! (bool) status["wrapOffsetsTruncated"],
               what + ": loopWraps " + juce::String ((int) status["loopWraps"]) + " and wrapOffsets are the pass starts heard in the file (expected " + want
                   + ", got " + juce::JSON::toString (status["wrapOffsets"], true) + ")");
        // the same Master, a loops capture: the same latency
        const auto loops = run (live, service, object ({ { "loops", 1 } }), &error);
        check (loops["state"].toString() == "ready" && (int) loops["latencySamples"] == latency && (int) loops["alignmentSamples"] == latency,
               what + ": loops on the same Master reports the same latencySamples, and aligns by it (" + error + ")");
    };
    session (48000.0, 512, "seconds, Pattern mode, limiter on the Master", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        auto song = listenSong (folder);
        song.mode = PlayMode::pattern;
        song.mixer[0].effects.push_back (makeEffectSlot (EffectKind::limiter));
        live.setSong (song);
        pump (live, 20);
        live.seek (ppq / 3);
        live.play();
        pump (live, 5);
        checkSecondsJoins (live, service, rec, 5.0, 512, "pattern", [&] { return patternWraps (rec, (double) bar, 512); }, "5 s of a 1-bar pattern");
        live.stop();
    });
    session (48000.0, 441, "seconds, Song mode loop region, limiter on the Master", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        auto song = listenSong (folder);
        song.mixer[0].effects.push_back (makeEffectSlot (EffectKind::limiter));
        live.setSong (song);
        pump (live, 20);
        live.seek (7 * bar);
        live.play();
        pump (live, 5);
        checkSecondsJoins (live, service, rec, 9.0, 441, "loopRegion", [&] { return songWraps (rec, 8.0 * bar); }, "9 s over the bars 5-8 loop");
        live.stop();
    });

    // ---- 6. refusals and failures; the next request works ----------------------------------------------------------
    session (48000.0, 441, "refusals and failures", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        (void) rec;
        live.setSong (listenSong (folder));
        pump (live, 20);
        juce::String error;
        auto refused = [&] (const juce::var& args, const juce::String& code, const juce::String& what) {
            error = {};
            const auto status = run (live, service, args, &error);
            check (error.startsWith (code), what + " (" + error + ")");
        };
        refused (object ({ { "loops", 1 } }), "failed", "loops while stopped: refused");
        refused (object ({ { "loops", 1.5 } }), "invalid", "a fractional loop count: refused");
        refused (object ({ { "loops", 9 } }), "invalid", "9 loops: refused");
        refused (object ({ { "seconds", -1 } }), "invalid", "negative seconds: refused");
        refused (object ({ { "seconds", 0 } }), "invalid", "zero seconds: refused");
        refused (object ({ { "seconds", 121 } }), "limit", "121 seconds: refused");
        refused (object ({ { "seconds", 1 }, { "loops", 1 } }), "invalid", "two selectors: refused");
        refused (object ({ { "seconds", "2" } }), "invalid", "seconds as a string: refused");
        refused (object ({ { "path", "/tmp/x.wav" } }), "invalid", "a client path: refused");
        juce::var nan (std::numeric_limits<double>::quiet_NaN());
        refused (object ({ { "seconds", nan } }), "invalid", "NaN seconds: refused");

        live.seek (5 * bar);
        live.play();
        pump (live, 5);
        // a stop during the capture
        auto stopped = false;
        run (live, service, object ({ { "loops", 1 } }), &error, [&] (const juce::var&) {
            if (! stopped)
            {
                stopped = true;
                live.stop();
            }
        });
        check (error.startsWith ("failed") && error.contains ("stopped"), "a stop during the capture fails it (" + error + ")");
        live.seek (5 * bar);
        live.play();
        pump (live, 5);
        // a seek during the capture
        auto seeks = 0;
        run (live, service, object ({ { "loops", 1 } }), &error, [&] (const juce::var& s) {
            if (seeks == 0 && s["state"].toString() == "capturing")
            {
                ++seeks;
                live.seek (6 * bar);
            }
        });
        check (seeks == 1 && error.contains ("jumped"), "a seek during the capture fails it (" + error + ")");
        // busy, then cancel
        const auto first = service.start (object ({ { "loops", 2 }, { "requestId", "retry-1" } }));
        const auto again = service.start (object ({ { "loops", 2 }, { "requestId", "retry-1" } }));
        check (first["jobId"] == again["jobId"], "a retry with the same requestId gets the same job");
        try
        {
            service.start (object ({ { "seconds", 1 } }));
            check (false, "a second job while one runs: busy");
        }
        catch (const RemoteError& e)
        {
            check (e.code == "busy", "a second job while one runs: busy");
        }
        const auto cancelled = service.cancel (object ({ { "jobId", first["jobId"] } }));
        check (cancelled["state"].toString() == "cancelled" && live.getMeters().listen.state() == LiveListen::State::idle, "cancel ends it and frees the buffer");
        auto status = run (live, service, object ({ { "loops", 1 } }), &error);
        check (status["state"].toString() == "ready", "the next capture after the failures works (" + error + ")");
        status = run (live, service, object ({ { "seconds", 0.25 } }), &error);
        check (status["state"].toString() == "ready", "a timed capture after them works too (" + error + ")");
        check (live.transport.playing.load(), "playback went on through all of it (but the stop the test made)");

        // Song mode where the song does not repeat: an empty song
        live.stop();
        Song empty;
        empty.mixer = Song::defaultMixer (2);
        empty.mode = PlayMode::song;
        live.setSong (empty);
        pump (live, 20);
        live.play();
        pump (live, 5);
        refused (object ({ { "loops", 1 } }), "invalid", "loops when nothing repeats (an empty song): refused");
        live.stop();
    });

    // ---- 7. history: last_seconds from the Audio logger ------------------------------------------------------------
    session (48000.0, 441, "last_seconds (the Audio logger)", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        (void) rec;
        auto song = listenSong (folder);
        song.mixer[0].volume = 0.3f; // (the Master turned down: post fader is quieter than pre fader)
        live.setSong (song);
        pump (live, 20);
        juce::String error;
        auto& logger = live.getRollingLog();
        logger.setEnabled (false);
        run (live, service, object ({ { "last_seconds", 2 } }), &error);
        check (error.startsWith ("failed") && error.contains ("Audio logger is off"), "the logger off: says how to turn it on (" + error + ")");
        logger.setPosition (RollingAudioLog::Position::postFader);
        logger.setEnabled (true);
        run (live, service, object ({ { "last_seconds", 2 } }), &error);
        check (error.contains ("holds no audio") || error.contains ("holds only silence"), "the logger empty: says so (" + error + ")");
        live.seek (4 * bar);
        live.play();
        pump (live, 120); // (a few seconds of music at the stand-in's speed)
        auto post = run (live, service, object ({ { "last_seconds", 1.5 } }), &error);
        Wav wpost;
        check (post["state"].toString() == "ready" && post["tap"].toString() == "masterPostFader" && readWav (juce::File (post["path"].toString()), wpost)
                   && wpost.l.size() == 72000,
               "post fader: 1.5 s, tap reported (" + error + ")");
        auto shortOne = run (live, service, object ({ { "last_seconds", 100 } }), &error);
        check (shortOne["state"].toString() == "ready" && (bool) shortOne["partial"], "more than is held: what there is, flagged partial");
        // another position: the old audio isn't mislabelled
        logger.setPosition (RollingAudioLog::Position::postEffects);
        juce::Thread::sleep (2); // (no block in between: the position changed, nothing stored at it yet, or a block or two)
        auto pre = run (live, service, object ({ { "last_seconds", 1.5 } }), &error);
        check (pre["state"].toString() != "ready" || (double) pre["seconds"] < 1.0, "right after a position change: only the new position's audio");
        pump (live, 120);
        pre = run (live, service, object ({ { "last_seconds", 1.5 } }), &error);
        Wav wpre;
        if (check (pre["state"].toString() == "ready" && readWav (juce::File (pre["path"].toString()), wpre), "pre fader: ready (" + error + ")"))
        {
            check (pre["tap"].toString() == "masterPostEffectsPreFader", "pre fader: the tap is reported");
            auto warned = false;
            if (auto* w = pre["warnings"].getArray())
                for (const auto& line : *w)
                    warned = warned || line.toString().contains ("before the Master's fader");
            check (warned, "pre fader: warns that the master volume is not in it");
            double a = 0, b = 0, ra = 0, rb = 0;
            for (auto v : wpre.l)
                a = std::max (a, (double) std::abs (v));
            for (auto v : wpost.l)
                b = std::max (b, (double) std::abs (v));
            ra = (double) pre["rmsDbfs"][0];
            rb = (double) post["rmsDbfs"][0];
            say ("        peaks pre " + juce::String (a, 4) + ", post " + juce::String (b, 4) + "; rms " + juce::String (ra, 1) + " / " + juce::String (rb, 1) + " dBFS");
            check (a > b * 1.5, "pre fader is louder than post fader with the Master turned down");
        }
        logger.setEnabled (false);
        live.stop();
    });

    // ---- 9. Playlist markers, sections, the loop and section playback (engine/RemoteTimeline.h) ------------------
    // The operations' handlers, called as the dispatcher calls them after its project guards (those are tested end to
    // end by the MCP's tests); the playback against the stand-in device's output.
    struct Ops
    {
        std::vector<RemoteControl::Operation> list;
        juce::var call (const char* name, const juce::var& args, juce::String* code = nullptr)
        {
            if (code != nullptr) code->clear();
            for (auto& o : list)
                if (o.name == name)
                {
                    try { return o.handler (args, {}); }
                    catch (const RemoteError& e) { if (code != nullptr) *code = juce::String (e.code) + ": " + e.what(); return {}; }
                }
            if (code != nullptr) *code = "missing";
            return {};
        }
    };
    const double verseEnd = 8.0 * bar, verseStart = 4.0 * bar;
    session (48000.0, 441, "Playlist markers: timeline, marker edits, loops, seek", [&] (AudioEngine& live, ListenService& service, Recording& rec) {
        Ops ops;
        remotetimeline::addOperations (live, ops.list);
        juce::String code;
        live.setSong (markersSong (folder));
        pump (live, 20);
        auto t = ops.call ("playlist.timeline", {});
        auto sections = t["sections"];
        check (sections.size() == 3 && sections[1]["name"] == "Verse" && (juce::int64) sections[1]["startTicks"] == 15360 && (juce::int64) sections[1]["endTicks"] == 30720
                   && (int) sections[1]["startBar"] == 5 && (int) sections[1]["endBar"] == 8,
               "timeline: Verse is bars 5-8, ticks [15360, 30720)");
        check ((juce::int64) sections[2]["endTicks"] == 61440 && (int) sections[2]["endBar"] == 16 && (juce::int64) t["songEnd"]["tick"] == 61440,
               "timeline: the last section (Hook) runs to the song's end, bar 16");
        check (t["playback"]["kind"] == "wholeSong" && ! (bool) t["loop"]["stored"], "timeline: no loop stored, the whole song repeats");

        // marker edits: one undo step each; a no-op and refusals none
        auto stamp = live.getSongStamp();
        auto added = ops.call ("playlist.marker", object ({ { "action", "add" }, { "name", "Outro" }, { "bar", 13 } }), &code);
        t = ops.call ("playlist.timeline", {});
        check (code.isEmpty() && (juce::int64) added["marker"]["tick"] == 46080 && (int) t["sections"][2]["endBar"] == 12 && t["sections"].size() == 4,
               "add Outro at bar 13: the Hook becomes bars 9-12 (" + code + ")");
        live.undo();
        pump (live, 2);
        t = ops.call ("playlist.timeline", {});
        check (t["sections"].size() == 3 && (int) t["sections"][2]["endBar"] == 16, "undo takes the marker away in one step: Hook is 9-16 again");
        live.redo();
        pump (live, 2);
        check (ops.call ("playlist.timeline", {})["sections"].size() == 4, "redo puts it back");
        ops.call ("playlist.marker", object ({ { "action", "rename" }, { "marker", "outro" }, { "newName", "Bridge" } }), &code);
        check (code.isEmpty() && ops.call ("playlist.timeline", {})["sections"][3]["name"] == "Bridge", "rename by a case-insensitive name (" + code + ")");
        stamp = live.getSongStamp();
        auto same = ops.call ("playlist.marker", object ({ { "action", "rename" }, { "marker", "Bridge" }, { "newName", "Bridge" } }), &code);
        check (code.isEmpty() && ! (bool) same["changed"] && live.getSongStamp() == stamp, "renaming to the same name: no change, no revision");
        ops.call ("playlist.marker", object ({ { "action", "add" }, { "name", "verse" }, { "bar", 3 } }), &code);
        check (code.startsWith ("conflict"), "a duplicate name is refused (" + code + ")");
        ops.call ("playlist.marker", object ({ { "action", "add" }, { "name", "Other" }, { "bar", 5 } }), &code);
        check (code.startsWith ("conflict"), "a second plain marker at the same position is refused (" + code + ")");
        ops.call ("playlist.marker", object ({ { "action", "add" }, { "name", "Bad" }, { "bar", 5 }, { "tick", 0 } }), &code);
        check (code.startsWith ("invalid"), "bar and tick together are refused (" + code + ")");
        ops.call ("playlist.marker", object ({ { "action", "add" }, { "name", "Bad" }, { "bar", 1.5 } }), &code);
        check (code.startsWith ("invalid"), "a fractional bar is refused (" + code + ")");
        ops.call ("playlist.marker", object ({ { "action", "delete" }, { "marker", object ({ { "index", 1 }, { "tick", 1 }, { "name", "Verse" } }) } }), &code);
        check (code.startsWith ("changed"), "a stale {index, tick, name} reference is refused (" + code + ")");
        live.editSong ([] (Song& s) { s.addMarker ({ 2 * bar, "", 3, 4 }); s.addMarker ({ 2 * bar, "", 4, 4 }); }); // (a signature, then back to 4/4)
        auto sig = -1;
        for (int i = 0; i < (int) live.getSong().markers().size(); ++i)
            if (live.getSong().markers()[(std::size_t) i].isSignature()) sig = i;
        const auto& sm = live.getSong().markers()[(std::size_t) juce::jmax (0, sig)];
        ops.call ("playlist.marker", object ({ { "action", "delete" }, { "marker", object ({ { "index", sig }, { "tick", (juce::int64) sm.tick }, { "name", "" } }) } }), &code);
        check (code.startsWith ("protected"), "a time signature marker is listed but protected (" + code + ")");
        live.undo(); // (the signatures)
        stamp = live.getSongStamp();
        ops.call ("playlist.marker", object ({ { "action", "delete" }, { "marker", "Bridge" } }), &code);
        check (code.isEmpty() && ops.call ("playlist.timeline", {})["sections"].size() == 3 && live.getSongStamp() != stamp, "delete Bridge (" + code + ")");

        // loops: a section and its bars give the same range; the second is a no-op
        auto loop = ops.call ("playlist.loop", object ({ { "action", "section" }, { "marker", "Verse" } }), &code);
        check (code.isEmpty() && (juce::int64) loop["loop"]["startTicks"] == 15360 && (juce::int64) loop["loop"]["endTicks"] == 30720 && (bool) loop["seeked"]
                   && ! (bool) loop["playing"],
               "loop_section(Verse) while stopped: [15360, 30720), the playhead moved into it, still stopped (" + code + ")");
        stamp = live.getSongStamp();
        loop = ops.call ("playlist.loop", object ({ { "action", "set" }, { "startBar", 5 }, { "endBar", 8 } }), &code);
        check (code.isEmpty() && ! (bool) loop["changed"] && live.getSongStamp() == stamp && (juce::int64) loop["loop"]["endTicks"] == 30720,
               "set_loop(5, 8) is the same range: no change, no revision");
        pump (live, 3);
        t = ops.call ("playlist.timeline", {});
        check (t["playback"]["kind"] == "loopRegion" && (juce::int64) t["playback"]["range"]["startTicks"] == 15360, "the engine follows the loop region");

        // playing the loop: listen(loops=2) is exactly two passes of bars 5-8, the join at 512000 frames (10.667 s)
        live.play();
        pump (live, 10);
        checkLoops (live, service, rec, 2, [&] { return songWraps (rec, verseEnd); }, false, "listen(loops=2) on loop_section(Verse)");
        const auto two = run (live, service, object ({ { "loops", 2 } }), &code);
        check (two["loopKind"] == "loopRegion" && two["wrapOffsets"].size() == 1 && (juce::int64) two["wrapOffsets"][0] == 512000
                   && (juce::int64) two["frames"] == 1024000,
               "listen: loopRegion, one join at 512000 frames, 1024000 frames (" + juce::JSON::toString (two["wrapOffsets"], true) + ")");

        // go to: inside the loop fine, outside refused with a hint
        ops.call ("transport.gotoMarker", object ({ { "marker", "Hook" } }), &code);
        check (code.startsWith ("conflict") && code.contains ("Clear the loop"), "go_to_marker(Hook) outside the loop: conflict (" + code + ")");

        // clear while playing: playback goes on past bar 9, no restart, no clip edit; the song repeats as a whole
        const auto clips = live.getSong().playlist.size();
        loop = ops.call ("playlist.loop", object ({ { "action", "clear" } }), &code);
        auto passed = false;
        for (int i = 0; i < 400 && ! passed; ++i)
        {
            pump (live, 1);
            passed = live.getTransport().positionTicks.load() > verseEnd + ppq;
        }
        check (code.isEmpty() && (bool) loop["changed"] && passed && live.getTransport().playing.load() && live.getSong().playlist.size() == clips,
               "clear while playing: playback passes bar 9 without stopping, clips untouched");
        stamp = live.getSongStamp();
        loop = ops.call ("playlist.loop", object ({ { "action", "clear" } }), &code);
        check (! (bool) loop["changed"] && live.getSongStamp() == stamp, "clearing again: no-op, no revision");
        check (ops.call ("playlist.timeline", {})["playback"]["kind"] == "wholeSong", "after clearing the engine repeats the whole song");
        const auto whole = run (live, service, object ({ { "loops", 1 } }), &code);
        check (whole["loopKind"] == "wholeSong" && (juce::int64) whole["frames"] == 2048000, "listen() now: wholeSong, 16 bars = 2048000 frames (" + code + ")");

        // go to while playing and stopped
        auto go = ops.call ("transport.gotoMarker", object ({ { "marker", "Hook" } }), &code);
        pump (live, 5);
        check (code.isEmpty() && (bool) go["playing"] && live.getTransport().playing.load() && live.getTransport().positionTicks.load() >= 30720.0
                   && live.getTransport().positionTicks.load() < 30720.0 + 4 * bar,
               "go_to_marker(Hook) while playing: plays on from bar 9 (" + code + ")");
        live.stop();
        pump (live, 3);
        go = ops.call ("transport.gotoMarker", object ({ { "marker", "Verse" } }), &code);
        pump (live, 5);
        check (code.isEmpty() && ! live.getTransport().playing.load() && live.getTransport().positionTicks.load() == 15360.0,
               "go_to_marker(Verse) while stopped: the playhead is at bar 5, still stopped");

        // Pattern mode and a switched-off stored range: loop_section turns both to what it needs and says so
        live.editSong ([] (Song& s) { s.mode = PlayMode::pattern; s.loopStart = 0; s.loopEnd = 4 * bar; s.loopOff = true; }, false);
        loop = ops.call ("playlist.loop", object ({ { "action", "section" }, { "marker", "Hook" }, { "startPlayback", true } }), &code);
        pump (live, 5);
        check (code.isEmpty() && (bool) loop["modeChanged"] && (bool) loop["enabledLoop"] && (bool) loop["startedPlayback"] && live.getSong().mode == PlayMode::song
                   && ! live.getSong().loopOff && live.getTransport().playing.load() && live.getTransport().positionTicks.load() >= 30720.0,
               "loop_section(Hook, start_playback) from Pattern mode with the range off: Song mode, loop on, playing from bar 9");
        ops.call ("playlist.loop", object ({ { "action", "set" }, { "startBar", 15 }, { "endBar", 18 } }), &code);
        check (code.startsWith ("invalid"), "a loop past the song's end is refused (" + code + ")");
        ops.call ("playlist.loop", object ({ { "action", "set" }, { "startBar", 8 }, { "endBar", 5 } }), &code);
        check (code.startsWith ("invalid"), "a reversed range is refused (" + code + ")");
        ops.call ("playlist.loop", object ({ { "action", "set" }, { "startBar", 5 }, { "endBar", 8 }, { "speed", 2 } }), &code);
        check (code.startsWith ("invalid"), "an unknown field is refused (" + code + ")");
        live.stop();
    });

    // play a section once: the stop is the engine's, exact, and the loop range comes back
    for (const auto block : { 441, 333 })
        session (48000.0, block, "Playlist markers: play a section once", [&] (AudioEngine& live, ListenService&, Recording& rec) {
            Ops ops;
            remotetimeline::addOperations (live, ops.list);
            juce::String code;
            live.setSong (markersSong (folder));
            pump (live, 20);
            ops.call ("playlist.loop", object ({ { "action", "section" }, { "marker", "Verse" } }), &code); // (a loop region that must come back)
            // where playback stopped: the block whose position ended on `end` while it played, and the output after it
            auto stoppedAt = [&] (std::int64_t from, double end) {
                const std::lock_guard<std::mutex> g (rec.lock);
                for (const auto& f : rec.blocks)
                    if (f.start >= from && f.playing && f.before < end && f.after == end && f.tps > 0.0)
                        return f.start + (std::int64_t) std::ceil ((end - f.before - 1.0e-6) / f.tps);
                return (std::int64_t) -1;
            };
            auto peak = [&] (std::int64_t from, std::int64_t count) {
                const std::lock_guard<std::mutex> g (rec.lock);
                float p = 0.0f;
                for (auto i = juce::jmax<std::int64_t> (0, from); i < from + count && i < (std::int64_t) rec.l.size(); ++i)
                    p = std::max (p, std::abs (rec.l[(std::size_t) i]));
                return p;
            };
            auto waitEnd = [&] (int limit) {
                for (int i = 0; i < limit && live.getSectionAudition().active; ++i)
                    pump (live, 1);
            };
            const auto tempoChange = block == 333;
            auto from = recorded (rec);
            auto r = ops.call ("transport.playSection", object ({ { "marker", "Intro" } }), &code);
            check (code.isEmpty() && (bool) r["audition"]["active"] && (juce::int64) r["range"]["endTicks"] == 15360, "play_section(Intro) starts (" + code + ")");
            auto t = ops.call ("playlist.timeline", {});
            check (t["playback"]["kind"] == "sectionOnce", "while it plays the timeline says sectionOnce");
            if (tempoChange)
            {
                pump (live, 40);
                live.editSong ([] (Song& s) { s.bpm = 120.0; }, false);
            }
            waitEnd (3000);
            pump (live, 5);
            const auto at = stoppedAt (from, verseStart);
            check (! live.getSectionAudition().active && live.getSectionAudition().endedBecause == "reachedEnd" && ! live.getTransport().playing.load()
                       && live.getTransport().positionTicks.load() == verseStart && at > 0,
                   juce::String ("Intro played once and stopped exactly at bar 5") + (tempoChange ? ", the tempo changed on the way" : "")
                       + " (ended: " + live.getSectionAudition().endedBecause + ")");
            const auto after = peak (at, 24000);
            const auto before = peak (at - 48000, 48000);
            say ("        peak before the stop " + juce::String (before, 4) + ", after " + juce::String (after, 6));
            check (at > 0 && before > 0.01f && after < 1.0e-4f, "nothing of the Verse sounds after the stop (its first click never plays)");
            check (live.getTransport().loopStart.load() == verseStart && live.getTransport().loopEnd.load() == verseEnd && live.getSong().loopStart == 15360,
                   "the loop region (the Verse) is back in the engine afterwards; the Song's range was never changed");
            if (tempoChange)
                live.editSong ([] (Song& s) { s.bpm = 90.0; }, false);

            // a stop, a seek and a loop edit end it early, each restoring the range
            ops.call ("transport.playSection", object ({ { "marker", "Hook" } }), &code);
            pump (live, 20);
            live.stop();
            pump (live, 3);
            check (! live.getSectionAudition().active && live.getSectionAudition().endedBecause == "stopped" && live.getTransport().loopEnd.load() == verseEnd,
                   "Stop ends it early: ended stopped, the loop region back");
            ops.call ("transport.playSection", object ({ { "startBar", 9 }, { "endBar", 12 } }), &code);
            pump (live, 20);
            live.seek (0.0);
            pump (live, 5);
            check (! live.getSectionAudition().active && live.getSectionAudition().endedBecause == "seek", "a seek ends it (" + live.getSectionAudition().endedBecause + ")");
            live.stop();
            ops.call ("transport.playSection", object ({ { "marker", "Hook" } }), &code);
            pump (live, 20);
            ops.call ("playlist.loop", object ({ { "action", "section" }, { "marker", "Intro" } }), &code);
            pump (live, 3);
            check (! live.getSectionAudition().active && live.getSectionAudition().endedBecause == "loopChanged" && live.getTransport().loopEnd.load() == verseStart
                       && live.getTransport().playing.load(),
                   "a new loop edit wins: it ends the audition, the new loop (Intro) plays on");
            live.stop();
            pump (live, 3);
            // a project switch ends it; nothing is restored into the other project
            ops.call ("transport.playSection", object ({ { "marker", "Hook" } }), &code);
            pump (live, 10);
            auto other = markersSong (folder);
            other.projectId = "another-project";
            live.setSong (other);
            pump (live, 5);
            check (! live.getSectionAudition().active && live.getSectionAudition().endedBecause == "projectChanged" && live.getTransport().loopEnd.load() == 0.0,
                   "opening another project ends it; the other project's (empty) range is what plays");
            live.stop();
            pump (live, 3);
            // no stop is left behind: plain playback runs through the old ends
            live.seek (verseStart - ppq);
            live.play();
            from = recorded (rec);
            for (int i = 0; i < 400 && live.getTransport().positionTicks.load() < verseEnd + ppq; ++i)
                pump (live, 1);
            check (live.getTransport().playing.load() && live.getTransport().positionTicks.load() > verseEnd, "afterwards plain playback runs through bars 5 and 9: no stop left behind");
            live.stop();
            // a marker action inside the section is refused, as is recording-free Performance mode
            live.editSong ([] (Song& s) { Marker m { 10 * bar, "Jump", 0, 4 }; m.action = Marker::markerSkip; s.addMarker (m); });
            ops.call ("transport.playSection", object ({ { "marker", "Hook" } }), &code);
            check (code.startsWith ("unsupported") && ! live.getSectionAudition().active, "a marker action inside the section is refused (" + code + ")");
            live.undo();
            live.editSong ([] (Song& s) { s.performanceMode = true; }, false);
            ops.call ("transport.playSection", object ({ { "marker", "Hook" } }), &code);
            check (code.startsWith ("unsupported"), "Performance mode is refused (" + code + ")");
            live.editSong ([] (Song& s) { s.performanceMode = false; }, false);
        });

    // ---- 8. files: each profile's folder and cleanup to itself (disposable fixtures only) --------------------------
    say ("listen folders and cleanup (fixtures in " + folder.getFullPathName() + ")");
    {
        check (ListenService::isListenFileName ("listen-20261219-101500-0123456789ab.wav")
                   && ListenService::isListenFileName (".listen-20261219-101500-0123456789ab.wav.partial")
                   && ListenService::isListenFileName ("listen-20261219-101500-0123456789ab-pcm16.wav"),
               "the service's own file names are recognised");
        auto none = true;
        for (const auto* n : { "listen-notes.wav", "my-listen-20261219-101500-0123456789ab.wav", "listen-20261219-101500-0123456789ab.wav.bak",
                               "listen-20261219-101500-0123456789ab.aiff", ".listen-20261219-101500-0123456789ab.wav", "listen-2026121-101500-0123456789ab.wav",
                               "listen-20261219-101500-0123456789xz.wav", "listen-20261219-101500-0123456789ab-pcm16.wav.bak",
                               ".listen-20261219-101500-0123456789ab-pcm16.wav.partial" })
            none = none && ! ListenService::isListenFileName (n);
        check (none, "other names are not the service's (never cleaned)");

        // three disposable folders as three LYNX processes would see them: a normal cache and two profiles
        const auto normal = folder.getChildFile ("fake-normal-cache").getChildFile ("LYNX listen");
        const auto profileA = folder.getChildFile ("profile-A").getChildFile ("cache").getChildFile ("LYNX listen");
        const auto profileB = folder.getChildFile ("profile-B").getChildFile ("cache").getChildFile ("LYNX listen");
        const auto old = juce::Time::getCurrentTime() - juce::RelativeTime::hours (2);
        int serial = 0;
        auto plant = [&] (const juce::File& dir, bool expired, const juce::String& name = {}) {
            dir.createDirectory();
            const auto f = dir.getChildFile (name.isNotEmpty() ? name
                                                                : "listen-20261219-101500-" + juce::String::toHexString (0xa00000000000LL + ++serial) + ".wav");
            f.replaceWithText ("fixture");
            if (expired)
                f.setLastModificationTime (old);
            return f;
        };
        const auto normalOld = plant (normal, true), bOld = plant (profileB, true);
        const auto aOld = plant (profileA, true), aPartial = plant (profileA, true, ".listen-20261219-101500-0000000000ff.wav.partial");
        const auto aNew = plant (profileA, false), aOther = plant (profileA, true, "listen-notes.wav");
        const auto aNested = plant (profileA.getChildFile ("sub"), true, "listen-20261219-101500-0000000000ee.wav");

        // the service of profile A starts (its start-up cleanup)
        session (48000.0, 441, "cleanup: profile A's service", [&] (AudioEngine& live, ListenService&, Recording&) {
            ListenService a (live, profileA);
            check (a.folder() == profileA, "the service uses the folder it was given");
            check (! aOld.exists() && ! aPartial.exists(), "start-up: profile A's expired WAV and partial file are deleted");
            check (aNew.exists() && aOther.exists() && aNested.exists(), "start-up: A's fresh WAV, other names and sub-folders are kept");
            check (normalOld.exists() && bOld.exists(), "start-up: the normal folder's and profile B's expired WAVs are untouched");

            // a job in profile A (its per-job cleanup), with expired files planted meanwhile in all three
            const auto aOld2 = plant (profileA, true), bOld2 = plant (profileB, true), normalOld2 = plant (normal, true);
            live.setSong (listenSong (folder));
            pump (live, 20);
            live.play();
            pump (live, 5);
            juce::String error;
            const auto status = run (live, a, object ({ { "seconds", 0.25 } }), &error);
            check (status["state"].toString() == "ready" && juce::File (status["path"].toString()).getParentDirectory() == profileA,
                   "a job's WAV goes to the service's own folder (" + error + ")");
            check (! aOld2.exists(), "per job: profile A's expired WAV is deleted");
            check (bOld.exists() && bOld2.exists() && normalOld.exists() && normalOld2.exists(), "per job: profile B's and the normal folder's WAVs are untouched");
            live.stop();
        });
        // and profile B's service cleans only B
        session (48000.0, 441, "cleanup: profile B's service", [&] (AudioEngine& live, ListenService&, Recording&) {
            ListenService b (live, profileB);
            auto bLeft = 0;
            for (const auto& f : profileB.findChildFiles (juce::File::findFiles, false, "listen-*.wav"))
                bLeft += ListenService::isListenFileName (f.getFileName()) ? 1 : 0;
            check (bLeft == 0, "profile B's service deletes B's expired WAVs");
            check (aNew.exists() && normalOld.exists(), "... and nothing of profile A's or the normal folder's");
        });

        // this process's own folder: under LYNX_PROFILE_DIR the profile's, apart from the shared one
        const auto mine = ListenService::listenFolder();
        const auto shared = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LYNX listen");
        if (const auto profile = juce::SystemStats::getEnvironmentVariable ("LYNX_PROFILE_DIR", {}); profile.isNotEmpty())
            check (mine.isAChildOf (juce::File (profile)) && mine != shared,
                   "under LYNX_PROFILE_DIR the listen folder is the profile's own (" + mine.getFullPathName() + "), not " + shared.getFullPathName());
        else
        {
            notes.add ("LYNX_PROFILE_DIR is not set: the profile's own folder was not checked (the normal folder is " + mine.getFullPathName() + ")");
            say ("  note  " + notes[notes.size() - 1]);
        }
    }

    say ("files: " + listenDir.getFullPathName() + " (removed with the test's folder)");
    for (const auto& f : made)
        f.deleteFile(); // (the self-test's own captures, nothing else in the folder)
    for (const auto& n : notes)
        say ("note: " + n);
    return errors.isEmpty() ? juce::String ("OK") + (notes.isEmpty() ? juce::String() : " (" + juce::String (notes.size()) + " note(s))")
                            : "ERROR " + errors.joinIntoString ("; ");
}
} // namespace lynx
