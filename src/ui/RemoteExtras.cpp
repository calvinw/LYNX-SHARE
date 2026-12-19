#include "ui/RemoteExtras.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/MixerOps.h"
#include "core/SessionIds.h"
#include "engine/AudioEngine.h"
#include "engine/ListenService.h"
#include "engine/RemoteControl.h"
#include "engine/RemoteError.h"
#include "engine/RemotePlaylistEdits.h"
#include "engine/RemoteTimeline.h"
#include "ui/MainComponent.h"
#include "ui/RemoteSounds.h"

namespace lynx::remoteextras
{
namespace
{
[[noreturn]] void invalid (const juce::String& why) { throw std::runtime_error (why.toStdString()); }

juce::var object (std::initializer_list<std::pair<const char*, juce::var>> values)
{
    auto* o = new juce::DynamicObject();
    for (const auto& [key, value] : values)
        o->setProperty (key, value);
    return juce::var (o);
}

juce::String text (const std::string& value) { return juce::String::fromUTF8 (value.c_str()); }

// Refuses fields an operation does not know (a typo must not be ignored silently). The guard fields are allowed.
void fields (const juce::var& args, std::initializer_list<const char*> allowed)
{
    if (args.isVoid()) return;
    auto* properties = args.getDynamicObject();
    if (properties == nullptr) invalid ("args must be an object");
    for (const auto& property : properties->getProperties())
    {
        const auto name = property.name.toString();
        if (name == "expectedProjectId" || name == "expectedRevision" || name == "expectedEpoch") continue;
        if (std::none_of (allowed.begin(), allowed.end(), [&] (const char* a) { return name == a; }))
            invalid ("Unknown field: " + name);
    }
}

juce::int64 integer (const juce::var& args, const char* field, juce::int64 low, juce::int64 high)
{
    const auto& value = args[field];
    if (! (value.isInt() || value.isInt64() || value.isDouble()))
        invalid (juce::String (field) + " must be a number");
    const auto n = (double) value;
    if (! std::isfinite (n) || n < (double) low || n > (double) high)
        invalid (juce::String (field) + " is outside its allowed range");
    if (std::floor (n) != n)
        invalid (juce::String (field) + " must be an integer");
    return (juce::int64) n;
}

bool boolean (const juce::var& args, const char* field)
{
    if (! args[field].isBool()) invalid (juce::String (field) + " must be true or false");
    return (bool) args[field];
}

juce::String string (const juce::var& args, const char* field)
{
    if (! args[field].isString()) invalid (juce::String (field) + " must be a string");
    return args[field].toString();
}

juce::File absoluteFile (const juce::var& args, const char* field)
{
    if (! args.hasProperty (field)) return {};
    const auto path = string (args, field);
    if (! juce::File::isAbsolutePath (path)) invalid (juce::String (field) + " must be absolute");
    return juce::File (path);
}

// The calls into the window throw std::runtime_error with the reason: a coded "failed" for the client.
template <typename F>
auto failing (F&& f)
{
    try
    {
        return f();
    }
    catch (const RemoteError&)
    {
        throw;
    }
    catch (const std::runtime_error& e)
    {
        throw RemoteError ("failed", e.what());
    }
}

MainComponent& windowOf (const std::function<MainComponent*()>& window, const char* what)
{
    auto* w = window ? window() : nullptr;
    if (w == nullptr) invalid (juce::String (what) + " is unavailable: LYNX has no main window");
    return *w;
}

juce::var browserSelection (const std::function<MainComponent*()>& window, const juce::var& args)
{
    fields (args, {});
    const auto file = windowOf (window, "The Browser selection").getBrowserForSnapshot().getSelectedFile();
    const auto selected = file != juce::File() && file.exists();
    const auto ext = file.getFileExtension().toLowerCase();
    const juce::String kind = ! selected ? "none" : file.isDirectory() ? "folder"
        : juce::StringArray { ".wav", ".flac", ".ogg", ".mp3", ".aif", ".aiff", ".wv" }.contains (ext) ? "sample"
        : (ext == ".sf2" || ext == ".sf3") ? "soundfont"
        : (ext == ".fst" || ext == ".gmsynth") ? "preset"
        : ext == ".lynxpreset" ? "plugin" : "other";
    return object ({ { "selected", selected }, { "path", selected ? file.getFullPathName() : juce::String() },
                     { "name", selected ? file.getFileNameWithoutExtension() : juce::String() }, { "kind", kind } });
}

juce::var select (AudioEngine& engine, const std::function<MainComponent*()>& window, const juce::var& args)
{
    fields (args, { "pattern", "channel", "pianoRoll" });
    const auto& s = engine.getSong();
    if (args.hasProperty ("pattern"))
    {
        const auto pattern = (int) integer (args, "pattern", 0, (juce::int64) s.patterns.size() - 1);
        if (auto* w = window ? window() : nullptr) w->selectPatternForRemote (pattern);
        else engine.editSong ([pattern] (Song& song) { song.currentPattern = pattern; }, false);
    }
    if (args.hasProperty ("channel"))
        engine.setSelectedChannel ((int) integer (args, "channel", 0, (juce::int64) engine.getSong().channels.size() - 1));
    if (args.hasProperty ("pianoRoll") && boolean (args, "pianoRoll"))
        windowOf (window, "The piano roll").showPianoRollForRemote();
    return object ({ { "currentPattern", engine.getSong().currentPattern } });
}

juce::var newProject (AudioEngine& engine, const std::function<MainComponent*()>& window, const juce::var& args)
{
    fields (args, { "path" });
    auto& w = windowOf (window, "Starting a new project");
    if (engine.isModified()) throw RemoteError ("busy", "The open project has unsaved changes; save it first");
    auto file = absoluteFile (args, "path");
    if (file != juce::File())
    {
        if (! file.hasFileExtension (".lynx")) file = file.withFileExtension (".lynx");
        if (file.exists()) invalid ("A file already exists at that path");
    }
    w.newProjectForRemote (file);
    return object ({ { "path", file.getFullPathName() }, { "projectId", text (engine.getSong().projectId) } });
}

juce::var saveProject (const std::function<MainComponent*()>& window, const juce::var& args)
{
    fields (args, { "path" });
    auto& w = windowOf (window, "Saving");
    const auto file = absoluteFile (args, "path");
    return object ({ { "path", failing ([&] { return w.saveForRemote (file); }).getFullPathName() } });
}

juce::var loadFile (AudioEngine& engine, const juce::var& args)
{
    fields (args, { "path", "channel", "name", "bank", "program" });
    const auto file = absoluteFile (args, "path");
    if (file == juce::File()) invalid ("path is required");
    const auto& s = engine.getSong();
    const auto channel = args.hasProperty ("channel") ? (int) integer (args, "channel", 0, (juce::int64) s.channels.size() - 1) : -1;
    const auto name = args.hasProperty ("name") ? string (args, "name") : juce::String();
    const auto bank = args.hasProperty ("bank") ? (int) integer (args, "bank", 0, 128) : -1;
    const auto program = args.hasProperty ("program") ? (int) integer (args, "program", 0, 127) : -1;
    if ((bank < 0) != (program < 0)) invalid ("bank and program go together");
    const auto loaded = failing ([&] { return loadSoundForRemote (engine, file, channel, name, bank, program); });
    const auto& now = engine.getSong();
    return object ({ { "channel", loaded.channel }, { "kind", loaded.kind }, { "name", loaded.name },
                     { "channelId", text (uids::toHex (now.channels[(std::size_t) loaded.channel].uid)) } });
}

juce::var savePreset (AudioEngine& engine, const juce::var& args)
{
    fields (args, { "channel", "path", "name" });
    const auto channel = (int) integer (args, "channel", 0, (juce::int64) engine.getSong().channels.size() - 1);
    const auto file = absoluteFile (args, "path");
    const auto name = args.hasProperty ("name") ? string (args, "name") : juce::String();
    if (file == juce::File() && name.trim().isEmpty()) invalid ("give a name or a path");
    const auto saved = failing ([&] { return savePresetForRemote (engine, channel, file, name); });
    return object ({ { "path", saved.getFullPathName() }, { "channel", channel } });
}

// Files dropped on the Playlist as a Browser drag drops them: a sample becomes an audio clip (an audio-clip channel
// plays it; the clip is the sample's own length at the project tempo), a MIDI file pattern clips, a video a video clip.
// Works while playing (the window's editSong path, one undo step).
juce::var addAudio (AudioEngine& engine, const std::function<MainComponent*()>& window, const juce::var& args)
{
    fields (args, { "path", "paths", "track", "startTicks", "reuse" });
    juce::StringArray files;
    if (args.hasProperty ("path")) files.add (absoluteFile (args, "path").getFullPathName());
    if (const auto* list = args["paths"].getArray())
    {
        if (list->size() > 64) invalid ("paths may hold at most 64 files");
        for (const auto& p : *list)
        {
            if (! p.isString() || ! juce::File::isAbsolutePath (p.toString())) invalid ("paths must be absolute");
            files.add (p.toString());
        }
    }
    else if (args.hasProperty ("paths")) invalid ("paths must be an array of absolute paths");
    if (files.isEmpty()) invalid ("give path or paths");
    for (const auto& f : files)
        if (! juce::File (f).existsAsFile()) invalid ("No such file: " + f);
    const auto track = (int) integer (args, "track", 0, remote_playlist::maxTrack);
    const auto start = args.hasProperty ("startTicks") ? (std::int64_t) integer (args, "startTicks", 0, (juce::int64) 1 << 40) : 0;
    const auto reuse = args.hasProperty ("reuse") && boolean (args, "reuse");
    auto& w = windowOf (window, "Dropping on the Playlist");
    const auto before = engine.getSong().playlist.size();
    w.getPlaylistForSnapshot().placeFilesForRemote (files, track, start, reuse);
    const auto& song = engine.getSong();
    juce::Array<juce::var> clips;
    for (auto i = before; i < song.playlist.size(); ++i)
    {
        const auto& c = song.playlist[i];
        const juce::String kind = c.kind == ClipKind::audio ? "audio" : c.kind == ClipKind::pattern ? "pattern" : "other";
        auto clip = object ({ { "index", (int) i }, { "kind", kind }, { "track", c.track }, { "startTicks", (juce::int64) c.start },
                              { "lengthTicks", (juce::int64) c.length } });
        if (c.kind == ClipKind::audio && c.channel >= 0 && c.channel < (int) song.channels.size())
        {
            clip.getDynamicObject()->setProperty ("channel", c.channel);
            clip.getDynamicObject()->setProperty ("channelName", text (song.channels[(std::size_t) c.channel].name));
        }
        if (c.kind == ClipKind::pattern && c.pattern >= 0 && c.pattern < (int) song.patterns.size())
            clip.getDynamicObject()->setProperty ("pattern", text (song.patterns[(std::size_t) c.pattern].name));
        clips.add (clip);
    }
    if (clips.isEmpty()) invalid ("Nothing was placed: LYNX does not take these files on the Playlist");
    return object ({ { "clips", clips }, { "whilePlaying", engine.getTransport().playing.load() } });
}

// The Channel rack's Delete: Song::removeChannel drops the channel with its notes, rack loops and audio clips in
// every arrangement, and renumbers every later channel reference (notes, clips, automation targets, instrument
// tracks). The last channel stays, as in the rack. One undo step; also while playing (editsWhilePlaying).
juce::var deleteChannel (AudioEngine& engine, const juce::var& args, const std::function<bool()>& cancelled)
{
    fields (args, { "index" });
    const auto count = (juce::int64) engine.getSong().channels.size();
    if (count <= 1) invalid ("The last channel cannot be deleted");
    const auto index = (int) integer (args, "index", 0, count - 1);
    const auto name = text (engine.getSong().channels[(std::size_t) index].name);
    engine.editSongRemoteTransaction ([index] (Song& song) { song.removeChannel (index); }, cancelled);
    return object ({ { "deleted", index }, { "name", name }, { "channels", (int) engine.getSong().channels.size() } });
}

// The Pattern menu's Delete: Song::removePattern drops the pattern with its clips in every arrangement and
// renumbers later pattern references (clips, pattern blocks, Loop Starter channels, the current pattern). The last
// pattern leaves an empty "Pattern 1", as in FL. One undo step; also while playing (editsWhilePlaying).
juce::var deletePattern (AudioEngine& engine, const juce::var& args, const std::function<bool()>& cancelled)
{
    fields (args, { "index" });
    const auto count = (juce::int64) engine.getSong().patterns.size();
    const auto index = (int) integer (args, "index", 0, count - 1);
    const auto name = text (engine.getSong().patterns[(std::size_t) index].name);
    engine.editSongRemoteTransaction ([index] (Song& song) { song.removePattern (index); }, cancelled);
    return object ({ { "deleted", index }, { "name", name }, { "patterns", (int) engine.getSong().patterns.size() } });
}

// The track header's on/off switch and name. Track switches carry no device state, so during playback this takes the
// UI's editSong path (one undo step); stopped, the guarded transaction.
juce::var editTracks (AudioEngine& engine, const juce::var& args, const std::function<bool()>& cancelled)
{
    fields (args, { "tracks" });
    const auto* input = args["tracks"].getArray();
    if (input == nullptr || input->isEmpty() || input->size() > 128) invalid ("tracks must contain between 1 and 128 entries");
    struct TrackEdit { int index; bool setMuted; bool muted; bool setName; std::string name; };
    std::vector<TrackEdit> edits;
    for (const auto& value : *input)
    {
        fields (value, { "index", "muted", "name" });
        TrackEdit e { (int) integer (value, "index", 0, remote_playlist::maxTrack), value.hasProperty ("muted"), false,
                      value.hasProperty ("name"), {} };
        if (e.setMuted) e.muted = boolean (value, "muted");
        if (e.setName)
        {
            const auto n = string (value, "name");
            if (n.length() > 256) invalid ("name must be at most 256 characters");
            e.name = n.toStdString();
        }
        if (! e.setMuted && ! e.setName) invalid ("Each track entry needs muted and/or name");
        edits.push_back (std::move (e));
    }
    const auto change = [edits] (Song& song) {
        for (const auto& e : edits)
        {
            if ((int) song.playlistTracks.size() <= e.index) song.playlistTracks.resize ((std::size_t) e.index + 1);
            auto& t = song.playlistTracks[(std::size_t) e.index];
            if (e.setMuted) t.muted = e.muted;
            if (e.setName) t.name = e.name;
        }
    };
    const auto playing = engine.getTransport().playing.load();
    if (playing)
    {
        if (cancelled && cancelled()) throw RemoteError ("failed", "Remote operation cancelled before committing changes");
        engine.editSong (change);
    }
    else
        engine.editSongRemoteTransaction (change, cancelled);
    juce::Array<juce::var> out;
    const auto& song = engine.getSong();
    for (const auto& e : edits)
    {
        const auto has = e.index < (int) song.playlistTracks.size();
        out.add (object ({ { "index", e.index }, { "muted", has && song.playlistTracks[(std::size_t) e.index].muted },
                           { "name", has ? text (song.playlistTracks[(std::size_t) e.index].name) : juce::String() } }));
    }
    return object ({ { "tracks", out }, { "whilePlaying", playing } });
}

double number (const juce::var& args, const char* field, double low, double high)
{
    const auto& value = args[field];
    if (! (value.isInt() || value.isInt64() || value.isDouble()))
        invalid (juce::String (field) + " must be a number");
    const auto n = (double) value;
    if (! std::isfinite (n) || n < low || n > high)
        invalid (juce::String (field) + " is outside its allowed range");
    return n;
}

// Mixer edits carry no device state: while playing they take the UI's editSong path (one undo step, as a click in
// the Mixer); stopped, the guarded transaction.
void editMixer (AudioEngine& engine, const std::function<void (Song&)>& change, const std::function<bool()>& cancelled)
{
    if (engine.getTransport().playing.load())
    {
        if (cancelled && cancelled()) throw RemoteError ("failed", "Remote operation cancelled before committing changes");
        engine.editSong (change);
    }
    else
        engine.editSongRemoteTransaction (change, cancelled);
}

juce::var mixerTrackInfo (const Song& song, int index)
{
    const auto& t = song.mixer[(std::size_t) index];
    juce::Array<juce::var> sends;
    for (const auto& s : t.sends)
        sends.add (object ({ { "to", s.target }, { "level", (double) s.level }, { "pre", s.pre },
                             { "sidechainOnly", s.level == 0.0f } }));
    juce::Array<juce::var> channels;
    for (std::size_t c = 0; c < song.channels.size(); ++c)
        if (song.channels[c].mixerTrack == index)
            channels.add ((int) c);
    return object ({ { "index", index }, { "name", text (t.name) }, { "volume", (double) t.volume }, { "pan", (double) t.pan },
                     { "muted", t.muted }, { "solo", t.solo }, { "toMaster", index > 0 && t.toMaster },
                     { "masterLevel", (double) t.masterLevel }, { "sends", sends }, { "effects", (int) t.effects.size() },
                     { "channels", channels } });
}

// Every mixer track with its name, levels, routing (to the Master and its sends) and the channels that feed it.
// all=false: only the Master and tracks in use: a name of their own (not "Insert N"), channels, effects, routes in or out.
juce::var inspectMixer (AudioEngine& engine, const juce::var& args)
{
    fields (args, { "all" });
    const auto all = args.hasProperty ("all") && boolean (args, "all");
    const auto& song = engine.getSong();
    const auto n = (int) song.mixer.size();
    std::vector<bool> used ((std::size_t) n, all);
    used[0] = true;
    for (int i = 1; i < n; ++i)
    {
        const auto& t = song.mixer[(std::size_t) i];
        const auto named = ! t.name.empty() && t.name != "Insert " + std::to_string (i);
        if (named || ! t.effects.empty() || ! t.sends.empty() || ! t.toMaster) used[(std::size_t) i] = true;
        for (const auto& s : t.sends)
            if (s.target > 0 && s.target < n) used[(std::size_t) s.target] = true;
    }
    for (const auto& c : song.channels)
        if (c.mixerTrack > 0 && c.mixerTrack < n) used[(std::size_t) c.mixerTrack] = true;
    juce::Array<juce::var> out;
    for (int i = 0; i < n; ++i)
        if (used[(std::size_t) i]) out.add (mixerTrackInfo (song, i));
    return object ({ { "tracks", out }, { "count", n } });
}

// Rename a mixer track (an empty name gives back the default label, "Insert N" or "Master").
juce::var editMixerTrack (AudioEngine& engine, const juce::var& args, const std::function<bool()>& cancelled)
{
    fields (args, { "index", "name" });
    const auto index = (int) integer (args, "index", 0, (juce::int64) engine.getSong().mixer.size() - 1);
    if (! args.hasProperty ("name")) invalid ("Supply name");
    const auto n = string (args, "name");
    if (n.length() > 256) invalid ("name must be at most 256 characters");
    auto name = n.trim().toStdString();
    if (name.empty()) name = index == 0 ? std::string ("Master") : "Insert " + std::to_string (index); // a new project's labels
    editMixer (engine, [index, name] (Song& song) { song.mixer[(std::size_t) index].name = name; }, cancelled);
    return mixerTrackInfo (engine.getSong(), index);
}

// One route out of mixer track `from` (an insert) into `to` (0 = the Master): the Mixer's route switch and knob.
//   enabled (default true): add or remove it. Removing the last output leaves the track silent, as in FL.
//   level: the route's knob, 0..maxFaderGain (1 = full, as a new route; FL's curve: 0 dB at 0.8 of the fader).
//   pre: LYNX's pre-fader send (not for the Master).
//   only: `from` stops sending anywhere else (FL's "Route to this track only").
//   sidechain: a sidechain link instead (FL's "Sidechain to this track"): a level-0 send, and every compressor /
//   limiter / vocoder on `to` without a side input listens to `from`.
// A route that would make a loop is refused.
juce::var routeMixer (AudioEngine& engine, const juce::var& args, const std::function<bool()>& cancelled)
{
    fields (args, { "from", "to", "enabled", "level", "pre", "only", "sidechain" });
    const auto& song = engine.getSong();
    const auto count = (juce::int64) song.mixer.size();
    const auto from = (int) integer (args, "from", 1, count - 1);
    const auto to = (int) integer (args, "to", 0, count - 1);
    if (from == to) invalid ("A mixer track cannot route to itself");
    const auto enabled = args.hasProperty ("enabled") ? boolean (args, "enabled") : true;
    const auto hasLevel = args.hasProperty ("level");
    const auto level = hasLevel ? (float) number (args, "level", 0.0, (double) maxFaderGain) : 1.0f;
    const auto hasPre = args.hasProperty ("pre");
    const auto pre = hasPre && boolean (args, "pre");
    const auto only = args.hasProperty ("only") && boolean (args, "only");
    const auto sidechain = args.hasProperty ("sidechain") && boolean (args, "sidechain");
    if (hasPre && to == 0) invalid ("The route to the Master is always post-fader");
    if (sidechain && (to == 0 || ! enabled || hasLevel || hasPre || only))
        invalid ("sidechain links an insert to another insert; give only from and to");
    if (enabled && to > 0 && ! song.routes (from, to) && ! song.canRoute (from, to))
        invalid ("That route would make a loop: track " + juce::String (to) + " already feeds track " + juce::String (from));

    int listening = 0;
    if (sidechain)
        editMixer (engine, [from, to, &listening] (Song& s) { listening = mixerops::sidechainTo (s, from, to); }, cancelled);
    else
        editMixer (engine, [=] (Song& s) {
            auto& t = s.mixer[(std::size_t) from];
            if (! enabled)
            {
                s.setRoute (from, to, false);
                return;
            }
            if (only)
            {
                t.sends.erase (std::remove_if (t.sends.begin(), t.sends.end(), [to] (const MixerSend& m) { return m.target != to; }),
                               t.sends.end());
                t.toMaster = to == 0;
            }
            // a route that is already there keeps its level unless one is given
            const auto existed = s.routes (from, to);
            if (! existed) s.setRoute (from, to, true, level);
            if (hasLevel || ! existed) s.setRouteLevel (from, to, level);
            if (hasPre) s.setSendPre (from, to, pre);
        }, cancelled);

    auto result = mixerTrackInfo (engine.getSong(), from);
    if (sidechain) result.getDynamicObject()->setProperty ("effectsListening", listening);
    return result;
}
std::unique_ptr<ListenService>& listenService()
{
    static std::unique_ptr<ListenService> service;
    return service;
}
} // namespace

void uninstall()
{
    listenService().reset();
}

void install (AudioEngine& engine, std::function<MainComponent*()> window)
{
    using Op = RemoteControl::Operation;
    auto* e = &engine;
    std::vector<Op> ops;
    ops.push_back ({ "transport.pause", [e] (const juce::var& args, const std::function<bool()>&) {
                        fields (args, {});
                        const auto at = e->getTransport().positionTicks.load();
                        e->stop();
                        e->seek (at);
                        return object ({ { "playing", false }, { "positionTicks", at } });
                    } });
    ops.push_back ({ "browser.selection", [window] (const juce::var& args, const std::function<bool()>&) {
                        return browserSelection (window, args);
                    }, false, true });
    ops.push_back ({ "ui.select", [e, window] (const juce::var& args, const std::function<bool()>&) {
                        return select (*e, window, args);
                    } });
    ops.push_back ({ "project.new", [e, window] (const juce::var& args, const std::function<bool()>&) {
                        return newProject (*e, window, args);
                    }, false, false, true });
    ops.push_back ({ "project.save", [window] (const juce::var& args, const std::function<bool()>&) {
                        return saveProject (window, args);
                    }, false, false, true });
    ops.push_back ({ "channel.load_file", [e] (const juce::var& args, const std::function<bool()>&) {
                        return loadFile (*e, args);
                    }, true, false, true });
    ops.push_back ({ "channel.save_preset", [e] (const juce::var& args, const std::function<bool()>&) {
                        return savePreset (*e, args);
                    }, true, false, true });
    ops.push_back ({ "playlist.add_audio", [e, window] (const juce::var& args, const std::function<bool()>&) {
                        return addAudio (*e, window, args);
                    }, true, false, true });
    ops.push_back ({ "channel.delete", [e] (const juce::var& args, const std::function<bool()>& cancelled) {
                        return deleteChannel (*e, args, cancelled);
                    }, true });
    ops.push_back ({ "pattern.delete", [e] (const juce::var& args, const std::function<bool()>& cancelled) {
                        return deletePattern (*e, args, cancelled);
                    }, true });
    ops.push_back ({ "playlist.tracks", [e] (const juce::var& args, const std::function<bool()>& cancelled) {
                        return editTracks (*e, args, cancelled);
                    }, true });
    ops.push_back ({ "mixer.inspect", [e] (const juce::var& args, const std::function<bool()>&) {
                        return inspectMixer (*e, args);
                    }, false, true });
    ops.push_back ({ "mixer.track", [e] (const juce::var& args, const std::function<bool()>& cancelled) {
                        return editMixerTrack (*e, args, cancelled);
                    }, true });
    ops.push_back ({ "mixer.route", [e] (const juce::var& args, const std::function<bool()>& cancelled) {
                        return routeMixer (*e, args, cancelled);
                    }, true });
    // live listening (engine/ListenService.h): the Master after its fader, captured while playback goes on, to a WAV of
    // LYNX's own. View/file operations: no project guards, nothing in the project or its history changes.
    listenService() = std::make_unique<ListenService> (engine);
    auto* listen = listenService().get();
    ops.push_back ({ "listen.start", [listen] (const juce::var& args, const std::function<bool()>&) {
                        return listen->start (args);
                    } });
    ops.push_back ({ "listen.status", [listen] (const juce::var& args, const std::function<bool()>&) {
                        return listen->status (args);
                    }, false, true });
    ops.push_back ({ "listen.cancel", [listen] (const juce::var& args, const std::function<bool()>&) {
                        return listen->cancel (args);
                    } });
    // Playlist markers, sections, the loop range and section playback (engine/RemoteTimeline.h)
    remotetimeline::addOperations (engine, ops);
    // notesWhilePlaying / levelsWhilePlaying / editsWhilePlaying: the core's in-place changes (engine/RemoteControl.cpp,
    // AudioEngine::editSongRemoteTransaction, RemoteProjectControl, RemotePluginControl); the rest are here.
    RemoteControl::addOperations (std::move (ops), { "notesWhilePlaying", "tracksWhilePlaying", "levelsWhilePlaying", "browserSelection", "editsWhilePlaying",
                                                     "playlistAudio", "mixerRouting", "listen", "playlistMarkers", "sectionPlayback" });
}
} // namespace lynx::remoteextras
