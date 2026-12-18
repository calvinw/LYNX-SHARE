#include "ui/RemoteExtras.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/SessionIds.h"
#include "engine/AudioEngine.h"
#include "engine/RemoteControl.h"
#include "engine/RemoteError.h"
#include "engine/RemotePlaylistEdits.h"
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
} // namespace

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
    // notesWhilePlaying / levelsWhilePlaying / editsWhilePlaying: the core's in-place changes (engine/RemoteControl.cpp,
    // AudioEngine::editSongRemoteTransaction, RemoteProjectControl, RemotePluginControl); the rest are here.
    RemoteControl::addOperations (std::move (ops), { "notesWhilePlaying", "tracksWhilePlaying", "levelsWhilePlaying", "browserSelection", "editsWhilePlaying",
                                                     "playlistAudio" });
}
} // namespace lynx::remoteextras
