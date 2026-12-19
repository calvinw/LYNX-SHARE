#include "engine/RemoteTimeline.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>

#include "core/PlaylistTimeline.h"
#include "core/Song.h"
#include "engine/AudioEngine.h"
#include "engine/RemoteError.h"

namespace lynx::remotetimeline
{
namespace
{
[[noreturn]] void invalid (const juce::String& why) { throw RemoteError ("invalid", why.toStdString()); }
[[noreturn]] void refuse (const char* code, const juce::String& why) { throw RemoteError (code, why.toStdString()); }

juce::var object (std::initializer_list<std::pair<const char*, juce::var>> values)
{
    auto* o = new juce::DynamicObject();
    for (const auto& [key, value] : values)
        o->setProperty (key, value);
    return juce::var (o);
}

juce::String text (const std::string& value) { return juce::String::fromUTF8 (value.c_str()); }

// Unknown fields are refused (a typo is never ignored); the guard fields are allowed everywhere.
void fields (const juce::var& args, std::initializer_list<const char*> allowed)
{
    if (args.isVoid()) return;
    auto* properties = args.getDynamicObject();
    if (properties == nullptr) invalid ("args must be an object");
    for (const auto& property : properties->getProperties())
    {
        const auto name = property.name.toString();
        if (name == "expectedProjectId" || name == "expectedRevision" || name == "expectedEpoch" || name == "expectedArrangement") continue;
        if (std::none_of (allowed.begin(), allowed.end(), [&] (const char* a) { return name == a; }))
            invalid ("Unknown field: " + name);
    }
}

bool has (const juce::var& args, const char* field) { return args.isObject() && args.hasProperty (field); }

juce::int64 integer (const juce::var& args, const char* field, juce::int64 low, juce::int64 high)
{
    const auto& value = args[field];
    if (! (value.isInt() || value.isInt64() || value.isDouble()) || value.isBool())
        invalid (juce::String (field) + " must be a number");
    const auto n = (double) value;
    if (! std::isfinite (n))
        invalid (juce::String (field) + " must be a finite number");
    if (std::floor (n) != n)
        invalid (juce::String (field) + " must be a whole number");
    if (n < (double) low || n > (double) high)
        invalid (juce::String (field) + " must be from " + juce::String (low) + " to " + juce::String (high));
    return (juce::int64) n;
}

bool boolean (const juce::var& args, const char* field, bool fallback)
{
    if (! has (args, field)) return fallback;
    if (! args[field].isBool()) invalid (juce::String (field) + " must be true or false");
    return (bool) args[field];
}

std::string string (const juce::var& args, const char* field)
{
    if (! args[field].isString()) invalid (juce::String (field) + " must be a string");
    return args[field].toString().toStdString();
}

// the request's view of the arrangement must still be the current one
void checkArrangement (const Song& song, const juce::var& args)
{
    if (has (args, "expectedArrangement") && integer (args, "expectedArrangement", 0, 100000) != song.currentArrangement)
        refuse ("changed", "Another arrangement is current now; read the timeline again");
}

juce::var positionValue (const Song& song, std::int64_t tick)
{
    const auto p = timeline::positionOf (song, tick);
    return object ({ { "tick", (juce::int64) tick }, { "bar", p.bar }, { "beat", p.beat }, { "remainderTicks", (juce::int64) p.remainder } });
}

juce::var markerValue (const Song& song, int index)
{
    const auto& m = song.markers()[(std::size_t) index];
    const auto p = timeline::positionOf (song, m.tick);
    return object ({ { "index", index }, { "tick", (juce::int64) m.tick }, { "name", text (m.name) }, { "kind", text (timeline::kindName (m)) },
                     { "editable", timeline::isPlain (m) }, { "bar", p.bar }, { "beat", p.beat } });
}

// the last bar a half-open range [start, end) touches (inclusive)
int lastBar (const Song& song, std::int64_t end) { return timeline::positionOf (song, std::max<std::int64_t> (0, end - 1)).bar; }

juce::var rangeValue (const Song& song, std::int64_t start, std::int64_t end)
{
    const auto firstBarStart = timeline::barStart (song, timeline::positionOf (song, start).bar);
    const auto nextBarStart = timeline::barStart (song, lastBar (song, end) + 1);
    const auto aligned = timeline::barsReliable (song) && firstBarStart && *firstBarStart == start && nextBarStart && *nextBarStart == end;
    return object ({ { "startTicks", (juce::int64) start }, { "endTicks", (juce::int64) end }, { "lengthTicks", (juce::int64) (end - start) },
                     { "startBar", timeline::positionOf (song, start).bar }, { "endBar", lastBar (song, end) }, { "wholeBars", aligned } });
}

juce::var sectionValue (const Song& song, const timeline::Section& s)
{
    auto v = rangeValue (song, s.start, std::max (s.end, s.start + 1));
    auto* o = v.getDynamicObject();
    o->setProperty ("name", text (s.name));
    o->setProperty ("markerIndex", s.markerIndex);
    o->setProperty ("endTicks", (juce::int64) s.end);
    o->setProperty ("lengthTicks", (juce::int64) (s.end - s.start));
    o->setProperty ("empty", s.empty());
    if (s.empty())
        o->setProperty ("endBar", timeline::positionOf (song, s.start).bar);
    return v;
}

// what playback really follows, from the engine's own transport values (not only the stored range)
juce::var playbackValue (AudioEngine& engine)
{
    const auto& song = engine.getSong();
    auto& t = engine.getTransport();
    const auto songMode = t.songMode.load();
    const auto ls = (std::int64_t) t.loopStart.load(), le = (std::int64_t) t.loopEnd.load();
    const auto end = (std::int64_t) t.songEnd.load();
    juce::var range;
    juce::String kind;
    if (! songMode)
        kind = "pattern";
    else if (engine.getSectionAudition().active)
    {
        kind = "sectionOnce";
        range = rangeValue (song, engine.getSectionAudition().start, engine.getSectionAudition().end);
    }
    else if (le > ls)
    {
        kind = "loopRegion";
        range = rangeValue (song, ls, le);
    }
    else if (end > 0)
    {
        kind = "wholeSong";
        const auto from = std::clamp<std::int64_t> (t.markerWrapTo.load(), 0, std::max<std::int64_t> (0, end - 1));
        range = rangeValue (song, from, end);
    }
    else
        kind = "runsOn"; // (nothing arranged: the position never wraps)
    const auto at = (std::int64_t) std::llround (t.positionTicks.load());
    return object ({ { "mode", songMode ? "song" : "pattern" }, { "playing", t.playing.load() }, { "recording", engine.isRecording() },
                     { "position", positionValue (song, at) }, { "positionTicks", (juce::int64) at }, { "kind", kind }, { "range", range } });
}

juce::var auditionValue (AudioEngine& engine)
{
    const auto& a = engine.getSectionAudition();
    auto v = object ({ { "active", a.active }, { "id", (juce::int64) a.id } });
    if (a.id != 0)
    {
        v.getDynamicObject()->setProperty ("startTicks", (juce::int64) a.start);
        v.getDynamicObject()->setProperty ("endTicks", (juce::int64) a.end);
    }
    if (! a.active && a.endedBecause.isNotEmpty())
        v.getDynamicObject()->setProperty ("ended", a.endedBecause);
    return v;
}

juce::var loopValue (const Song& song)
{
    if (! song.hasLoop())
        return object ({ { "stored", false }, { "enabled", ! song.loopOff }, { "plays", false } });
    auto v = rangeValue (song, song.loopStart, song.loopEnd);
    auto* o = v.getDynamicObject();
    o->setProperty ("stored", true);
    o->setProperty ("enabled", ! song.loopOff);
    o->setProperty ("plays", song.loopPlays() && song.mode == PlayMode::song);
    return v;
}

juce::var timelineValue (AudioEngine& engine)
{
    const auto& song = engine.getSong();
    const auto end = timeline::songEnd (song);
    juce::Array<juce::var> markers, sections, duplicates;
    for (int i = 0; i < (int) song.markers().size(); ++i)
        markers.add (markerValue (song, i));
    std::vector<int> dup;
    for (const auto& s : timeline::sections (song, end, &dup))
        sections.add (sectionValue (song, s));
    for (auto i : dup)
        duplicates.add (i);
    const auto& arrangement = song.arrangements[(std::size_t) std::clamp (song.currentArrangement, 0, (int) song.arrangements.size() - 1)];
    return object ({ { "arrangement", object ({ { "index", song.currentArrangement }, { "name", text (arrangement.name) },
                                                { "count", (int) song.arrangements.size() } }) },
                     { "ppq", ppq }, { "bpm", song.bpm },
                     { "meter", object ({ { "beatsPerBar", song.beatsPerBar }, { "beatUnit", song.beatUnit }, { "barTicks", (juce::int64) song.barTicks() } }) },
                     { "barsReliable", timeline::barsReliable (song) },
                     { "songEnd", object ({ { "tick", (juce::int64) end }, { "lastBar", lastBar (song, end) } }) },
                     { "markers", markers }, { "sections", sections }, { "duplicateSectionMarkers", duplicates },
                     { "loop", loopValue (song) }, { "playback", playbackValue (engine) }, { "audition", auditionValue (engine) },
                     { "performanceMode", song.performanceMode } });
}

juce::String candidatesText (const Song& song, const std::vector<int>& candidates)
{
    juce::StringArray parts;
    for (auto i : candidates)
    {
        const auto& m = song.markers()[(std::size_t) i];
        parts.add ("\"" + text (m.name) + "\" (index " + juce::String (i) + ", tick " + juce::String ((juce::int64) m.tick) + ", bar "
                   + juce::String (timeline::positionOf (song, m.tick).bar) + ")");
    }
    return parts.joinIntoString ("; ");
}

// A marker reference: a name (exact, then a unique case-insensitive match), or {index, tick, name} as read from
// playlist.timeline (checked against the marker now at that index).
int resolve (const Song& song, const juce::var& ref, bool plainOnly, const char* field = "marker")
{
    const auto& list = song.markers();
    int index = -1;
    if (ref.isString())
    {
        const auto name = ref.toString().toStdString();
        if (timeline::trimmed (name).empty()) invalid (juce::String (field) + " must name a marker");
        const auto found = timeline::find (song, name, false);
        if (! found.candidates.empty())
            refuse ("ambiguous", juce::String ("More than one marker is called that: ") + candidatesText (song, found.candidates)
                                     + ". Pass {index, tick, name} from playlist.timeline instead");
        index = found.index;
        if (index < 0)
            refuse ("notFound", "No marker named \"" + ref.toString() + "\" in this arrangement");
    }
    else if (ref.isObject())
    {
        const auto i = (int) integer (ref, "index", 0, std::max<juce::int64> (0, (juce::int64) list.size() - 1));
        if (i >= (int) list.size()) refuse ("notFound", "The arrangement has no markers");
        const auto& m = list[(std::size_t) i];
        if (! has (ref, "tick") || integer (ref, "tick", 0, timeline::maxTick) != m.tick || ! has (ref, "name") || string (ref, "name") != m.name)
            refuse ("changed", "The marker at that index is not the one read (its tick or name differ); read the timeline again");
        index = i;
    }
    else
        invalid (juce::String (field) + " must be a marker name or {index, tick, name}");
    if (plainOnly && ! timeline::isPlain (list[(std::size_t) index]))
        refuse ("protected", "\"" + text (list[(std::size_t) index].name) + "\" is a " + text (timeline::kindName (list[(std::size_t) index]))
                                 + " marker: only plain markers can be changed here");
    return index;
}

std::int64_t barTick (const Song& song, int bar, const char* what)
{
    if (! timeline::barsReliable (song))
        refuse ("unsupported", "This arrangement has bar override markers, so bar numbers are ambiguous here; give ticks instead");
    const auto t = timeline::barStart (song, bar);
    if (! t) invalid (juce::String (what) + " is out of range");
    return *t;
}

// A position: {tick} or {bar[, beat]} (1-based), never both
std::int64_t positionArg (const Song& song, const juce::var& args)
{
    const auto byTick = has (args, "tick"), byBar = has (args, "bar");
    if (byTick == byBar) invalid ("Give either tick or bar (with an optional beat)");
    if (byTick)
    {
        if (has (args, "beat")) invalid ("beat goes with bar, not with tick");
        return integer (args, "tick", 0, timeline::maxTick);
    }
    const auto bar = (int) integer (args, "bar", 1, timeline::maxBar);
    const auto beat = has (args, "beat") ? (int) integer (args, "beat", 1, 64) : 1;
    if (! timeline::barsReliable (song))
        refuse ("unsupported", "This arrangement has bar override markers, so bar numbers are ambiguous here; give tick instead");
    const auto t = timeline::beatStart (song, bar, beat);
    if (! t) invalid ("That bar or beat does not exist (a beat past the bar's time signature?)");
    return *t;
}

// The furthest a loop may reach: the song's end, or the end of the bar it ends in
std::int64_t loopLimit (const Song& song, std::int64_t end)
{
    if (const auto next = timeline::barStart (song, lastBar (song, end) + 1))
        return std::max (end, *next);
    return end;
}

struct Range
{
    std::int64_t start = 0, end = 0;
    juce::String section; // when it came from a marker
};

// A range: {startTicks, endTicks} (half-open), {startBar, endBar} (inclusive bars), or {marker[, endMarker]}
Range rangeArg (const Song& song, const juce::var& args)
{
    const auto ticks = has (args, "startTicks") || has (args, "endTicks");
    const auto bars = has (args, "startBar") || has (args, "endBar");
    const auto marker = has (args, "marker") || has (args, "endMarker");
    if ((int) ticks + (int) bars + (int) marker != 1)
        invalid ("Give one kind of range: startTicks/endTicks, startBar/endBar, or marker (with an optional endMarker)");
    const auto end = timeline::songEnd (song);
    Range r;
    if (ticks)
    {
        if (! has (args, "startTicks") || ! has (args, "endTicks")) invalid ("Give both startTicks and endTicks");
        r.start = integer (args, "startTicks", 0, timeline::maxTick);
        r.end = integer (args, "endTicks", 0, timeline::maxTick);
    }
    else if (bars)
    {
        if (! has (args, "startBar") || ! has (args, "endBar")) invalid ("Give both startBar and endBar");
        const auto from = (int) integer (args, "startBar", 1, timeline::maxBar);
        const auto to = (int) integer (args, "endBar", 1, timeline::maxBar);
        if (to < from) invalid ("endBar comes before startBar (bars are inclusive: 5 to 8 loops bars 5, 6, 7 and 8)");
        r.start = barTick (song, from, "startBar");
        r.end = barTick (song, to + 1, "endBar");
    }
    else
    {
        if (! has (args, "marker")) invalid ("endMarker needs marker");
        const auto index = resolve (song, args["marker"], false);
        const auto section = timeline::sectionAt (song, index, end);
        if (! section)
            refuse ("invalid", "\"" + text (song.markers()[(std::size_t) index].name)
                                   + "\" does not start a section (sections start at plain named markers)");
        r.start = section->start;
        r.section = text (section->name);
        if (has (args, "endMarker"))
        {
            const auto last = resolve (song, args["endMarker"], false, "endMarker");
            r.end = song.markers()[(std::size_t) last].tick;
            if (r.end <= r.start) invalid ("endMarker must come after marker");
        }
        else
        {
            r.end = section->end;
            if (section->empty())
                refuse ("invalid", "The section \"" + r.section + "\" is empty (its marker is at or after the song's end)");
        }
    }
    if (r.end <= r.start) invalid ("The range is empty or reversed");
    if (r.start >= end) invalid ("The range starts at or after the song's end (tick " + juce::String ((juce::int64) end) + ")");
    if (r.end > loopLimit (song, end))
        invalid ("The range ends after the song (it ends at tick " + juce::String ((juce::int64) end) + ", bar " + juce::String (lastBar (song, end)) + ")");
    return r;
}

void refuseUnsupportedState (AudioEngine& engine)
{
    if (engine.getSong().performanceMode)
        refuse ("unsupported", "Performance mode is on (its song starts at the Start marker); turn it off to loop or seek sections");
    if (engine.isRecording() || engine.isRecordingAudioTakes())
        refuse ("busy", "Stop recording first");
}

juce::var readTimeline (AudioEngine& engine, const juce::var& args)
{
    fields (args, {});
    return timelineValue (engine);
}

juce::var marker (AudioEngine& engine, const juce::var& args)
{
    const auto& song = engine.getSong();
    checkArrangement (song, args);
    const auto action = has (args, "action") ? string (args, "action") : std::string();
    auto nameOf = [] (const juce::var& a, const char* field) {
        const auto name = string (a, field);
        if (const auto problem = timeline::nameProblem (name); ! problem.empty())
            invalid (juce::String (field) + ": " + text (problem));
        return name;
    };
    // a plain marker of that name already (case-insensitive), other than `except`
    auto clash = [&song] (const std::string& name, int except) {
        const auto found = timeline::find (song, name, false);
        for (auto i : found.candidates)
            if (i != except) return i;
        return found.index != except ? found.index : -1;
    };
    if (action == "add")
    {
        fields (args, { "action", "name", "tick", "bar", "beat" });
        const auto name = nameOf (args, "name");
        const auto tick = positionArg (song, args);
        if (const auto other = clash (name, -1); other >= 0)
            refuse ("conflict", "A marker is already called that: " + candidatesText (song, { other }));
        for (int i = 0; i < (int) song.markers().size(); ++i)
            if (song.markers()[(std::size_t) i].tick == tick && timeline::isPlain (song.markers()[(std::size_t) i]))
                refuse ("conflict", "A plain marker is already at that position: " + candidatesText (song, { i }) + "; rename it instead");
        engine.editSong ([tick, name] (Song& s) { s.addMarker ({ tick, name, 0, 4 }); });
        const auto& now = engine.getSong();
        int index = -1;
        for (int i = 0; i < (int) now.markers().size(); ++i)
            if (now.markers()[(std::size_t) i].tick == tick && now.markers()[(std::size_t) i].name == name) index = i;
        return object ({ { "action", "add" }, { "changed", true }, { "marker", markerValue (now, index) } });
    }
    if (action == "rename")
    {
        fields (args, { "action", "marker", "newName" });
        const auto index = resolve (song, args["marker"], true);
        const auto name = nameOf (args, "newName");
        const auto old = song.markers()[(std::size_t) index];
        if (old.name == name)
            return object ({ { "action", "rename" }, { "changed", false }, { "marker", markerValue (song, index) } });
        if (const auto other = clash (name, index); other >= 0)
            refuse ("conflict", "A marker is already called that: " + candidatesText (song, { other }));
        engine.editSong ([index, old, name] (Song& s) {
            auto& list = s.markers();
            if (index < (int) list.size() && list[(std::size_t) index] == old)
                list[(std::size_t) index].name = name;
        });
        return object ({ { "action", "rename" }, { "changed", true }, { "previousName", text (old.name) }, { "marker", markerValue (engine.getSong(), index) } });
    }
    if (action == "delete")
    {
        fields (args, { "action", "marker" });
        const auto index = resolve (song, args["marker"], true);
        const auto old = song.markers()[(std::size_t) index];
        const auto gone = markerValue (song, index);
        engine.editSong ([index, old] (Song& s) {
            auto& list = s.markers();
            if (index < (int) list.size() && list[(std::size_t) index] == old)
                list.erase (list.begin() + index);
        });
        return object ({ { "action", "delete" }, { "changed", true }, { "marker", gone } });
    }
    invalid ("action must be add, rename or delete");
}

juce::var loop (AudioEngine& engine, const juce::var& args)
{
    const auto& song = engine.getSong();
    checkArrangement (song, args);
    const auto action = has (args, "action") ? string (args, "action") : std::string();
    auto& t = engine.getTransport();
    if (action == "clear")
    {
        fields (args, { "action" });
        const auto had = song.hasLoop();
        if (had) // (the ruler's clear: no undo step; the mode, the position and the loop switch stay)
            engine.editSong ([] (Song& s) { s.loopStart = s.loopEnd = 0; }, false);
        return object ({ { "action", "clear" }, { "changed", had }, { "loop", loopValue (engine.getSong()) }, { "playback", playbackValue (engine) } });
    }
    if (action != "set" && action != "section")
        invalid ("action must be set, section or clear");
    if (action == "set")
        fields (args, { "action", "startTicks", "endTicks", "startBar", "endBar", "startPlayback" });
    else
        fields (args, { "action", "marker", "endMarker", "startPlayback" });
    if (action == "section" && ! has (args, "marker")) invalid ("section needs marker");
    if (action == "set" && (has (args, "marker") || has (args, "endMarker"))) invalid ("set takes ticks or bars; use action section for markers");
    refuseUnsupportedState (engine);
    const auto r = rangeArg (song, args);
    const auto start = boolean (args, "startPlayback", false);

    const auto wasSongMode = song.mode == PlayMode::song;
    const auto wasOff = song.loopOff;
    const auto same = song.loopStart == r.start && song.loopEnd == r.end && ! song.loopOff && wasSongMode;
    if (! same) // (the ruler's time selection: no undo step)
        engine.editSong ([r] (Song& s) {
            s.loopStart = r.start;
            s.loopEnd = r.end;
            s.loopOff = false;
            s.mode = PlayMode::song;
        }, false);
    const auto playing = t.playing.load();
    const auto at = t.positionTicks.load();
    const auto inside = at >= (double) r.start && at < (double) r.end;
    const auto seekTo = start || ! inside;
    if (seekTo)
        engine.seek ((double) r.start);
    if (start && ! playing)
        engine.startPlayback();
    auto result = object ({ { "action", action == "set" ? "set" : "section" }, { "changed", ! same }, { "loop", loopValue (engine.getSong()) },
                            { "modeChanged", ! wasSongMode }, { "enabledLoop", wasOff && ! same }, { "seeked", seekTo },
                            { "positionTicks", (juce::int64) std::llround (seekTo ? (double) r.start : at) },
                            { "playing", t.playing.load() }, { "startedPlayback", start && ! playing } });
    if (r.section.isNotEmpty())
        result.getDynamicObject()->setProperty ("section", r.section);
    return result;
}

juce::var gotoMarker (AudioEngine& engine, const juce::var& args)
{
    const auto& song = engine.getSong();
    checkArrangement (song, args);
    fields (args, { "marker" });
    refuseUnsupportedState (engine);
    const auto index = resolve (song, args["marker"], false);
    const auto tick = song.markers()[(std::size_t) index].tick;
    if (song.loopPlays() && (tick < song.loopStart || tick >= song.loopEnd))
        refuse ("conflict", "\"" + text (song.markers()[(std::size_t) index].name) + "\" (bar " + juce::String (timeline::positionOf (song, tick).bar)
                                + ") is outside the loop (bars " + juce::String (timeline::positionOf (song, song.loopStart).bar) + " to "
                                + juce::String (lastBar (song, song.loopEnd))
                                + "), so playback would jump straight back. Clear the loop first (playlist.loop action clear) or loop that section");
    const auto wasSongMode = song.mode == PlayMode::song;
    if (! wasSongMode) // (view state, no undo step: as transport.play's mode)
        engine.editSong ([] (Song& s) { s.mode = PlayMode::song; }, false);
    engine.seek ((double) tick);
    return object ({ { "marker", markerValue (engine.getSong(), index) }, { "positionTicks", (juce::int64) tick },
                     { "playing", engine.getTransport().playing.load() }, { "modeChanged", ! wasSongMode } });
}

juce::var playSection (AudioEngine& engine, const juce::var& args)
{
    const auto& song = engine.getSong();
    checkArrangement (song, args);
    fields (args, { "marker", "endMarker", "startTicks", "endTicks", "startBar", "endBar" });
    refuseUnsupportedState (engine);
    const auto r = rangeArg (song, args);
    const auto wasSongMode = song.mode == PlayMode::song;
    if (const auto why = engine.beginSectionAudition (r.start, r.end); why.isNotEmpty())
        refuse ("unsupported", why);
    auto result = object ({ { "audition", auditionValue (engine) }, { "range", rangeValue (engine.getSong(), r.start, r.end) },
                            { "modeChanged", ! wasSongMode }, { "playing", engine.getTransport().playing.load() },
                            { "loopKept", loopValue (engine.getSong()) } });
    if (r.section.isNotEmpty())
        result.getDynamicObject()->setProperty ("section", r.section);
    return result;
}
} // namespace

void addOperations (AudioEngine& engine, std::vector<RemoteControl::Operation>& ops)
{
    auto* e = &engine;
    ops.push_back ({ "playlist.timeline", [e] (const juce::var& args, const std::function<bool()>&) { return readTimeline (*e, args); }, false, true });
    ops.push_back ({ "playlist.marker", [e] (const juce::var& args, const std::function<bool()>&) { return marker (*e, args); }, true });
    ops.push_back ({ "playlist.loop", [e] (const juce::var& args, const std::function<bool()>&) { return loop (*e, args); }, true });
    ops.push_back ({ "transport.gotoMarker", [e] (const juce::var& args, const std::function<bool()>&) { return gotoMarker (*e, args); }, true });
    ops.push_back ({ "transport.playSection", [e] (const juce::var& args, const std::function<bool()>&) { return playSection (*e, args); }, true });
}
} // namespace lynx::remotetimeline
