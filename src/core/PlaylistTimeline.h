#pragma once

// calvinw/LYNX-SHARE remote-api-ui: the Playlist's time markers as sections, and musical positions, for Remote
// Control's playlist.timeline / playlist.marker / playlist.loop / transport.gotoMarker (engine/RemoteTimeline.cpp).
// Std-only (lynx_core), so the rules are unit-tested without the app.
//
// Rules:
//  - Only the current arrangement's Playlist markers (Song::markers()); piano-roll markers, pattern loops, sample loops,
//    punch ranges and recording options are not touched.
//  - A "plain" marker is an ordinary named time marker: not a time signature, no action (Marker::none). Only plain
//    markers are created, renamed or deleted here; the others (signatures, loop / skip / pause / start / punch / key
//    markers...) are listed with their kind and refused for edits.
//  - Sections come from plain markers with a name, at strictly increasing ticks: a section runs from its marker to the
//    next such marker, the last one to the song's end (songEnd). Time signature, key, tempo, punch, skip and the other
//    action markers are not section boundaries. (The native ruler's "Place loop (from this marker to the next)" and
//    its marker-span double click end at the next marker of any kind; see docs/REMOTE_CONTROL.md.)
//  - Ticks are integers; ranges are half-open [start, end). Bars and beats are 1-based, counted as the ruler counts
//    them (Song::barsBetween: time signature markers start new bars). A song with "bar override" markers renumbers its
//    bars in ways this does not model: bar positions are refused there (use ticks).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lynx
{
struct Marker;
struct Song;

namespace timeline
{
constexpr std::int64_t maxTick = 1000000000; // as Remote Control's notes and clips (engine/RemoteNotes.h)
constexpr int maxBar = 100000;
constexpr std::size_t maxNameBytes = 128;

bool isPlain (const Marker& m) noexcept;
// "marker" (plain), "timeSignature", "markerLoop", "markerSkip", "markerPause", "songLoop", "start", "patternLength",
// "barOverride", "punchIn", "punchOut", "loopLength", "keyScale", or "action<N>"
std::string kindName (const Marker& m);

// Where the song ends for its sections and loops: the song's own end marker when it has one (MarkerPlan::songEnd),
// else Song::songLength() (where Song mode wraps).
std::int64_t songEnd (const Song& song);

struct Section
{
    int markerIndex = -1; // into Song::markers()
    std::string name;
    std::int64_t start = 0, end = 0; // [start, end); end == start: empty (a marker at or past the song's end)
    bool empty() const noexcept { return end <= start; }
};
// The sections of the current arrangement, in order. `duplicates` (optional) receives the indices of plain named
// markers skipped because another one is at the same tick.
std::vector<Section> sections (const Song& song, std::int64_t end, std::vector<int>* duplicates = nullptr);
// The section that starts at marker `index` (nullopt: that marker starts none)
std::optional<Section> sectionAt (const Song& song, int index, std::int64_t end);

// Bar numbers are the ruler's (no "bar override" markers in the arrangement)
bool barsReliable (const Song& song);
// The tick where bar `bar` (1-based) starts; nullopt when out of range or bars are not reliable
std::optional<std::int64_t> barStart (const Song& song, int bar);
// The tick of beat `beat` (1-based) of bar `bar`; nullopt when out of range (beat past the bar's beats)
std::optional<std::int64_t> beatStart (const Song& song, int bar, int beat);
// A tick as ruler bar / beat (1-based) and the ticks past that beat
struct Position
{
    int bar = 1, beat = 1;
    std::int64_t remainder = 0;
};
Position positionOf (const Song& song, std::int64_t tick);

// A marker name check: "" when fine, else why not (blank, too long, control characters, not UTF-8)
std::string nameProblem (const std::string& name);
std::string trimmed (const std::string& s);

// Name lookup: an exact name first, then a unique case-insensitive (ASCII) match. `plainOnly`: only plain markers.
struct Lookup
{
    int index = -1;               // the marker found (-1: none or ambiguous)
    std::vector<int> candidates;  // more than one: ambiguous (their indices)
};
Lookup find (const Song& song, const std::string& name, bool plainOnly);
} // namespace timeline
} // namespace lynx
