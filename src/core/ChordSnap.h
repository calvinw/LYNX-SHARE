#pragma once

// Snap to chords (calvinw fork, a LYNX extra: FL Studio has none): while it is on, the notes drawn, painted or moved in the
// Piano roll land on the notes of the Chord lane's chord at their own place in the song, in whichever octave they are
// drawn, and the grid shows those notes behind it (a "chord map").
//  - The lane belongs to the song and the Piano roll edits a pattern, so the pattern is read where its first unmuted clip
//    plays (polish::patternSongOrigin, as the song-bars ruler does); a pattern that is not in the Playlist starts at bar 1.
//  - A key goes to the nearest note of the chord, a tie goes down: chordlane::follow(), the rule the channels that follow
//    the lane play by, so a note placed here is not moved again when its channel follows the chords.
//  - Notes that start together keep apart: when two would land on one key, the upper one takes the next chord note up.
//  - Where the lane has no chord a key stays as it is. Notes already there are left alone until they are moved.
// Unlike following the lane, this writes the keys: what the Piano roll shows is what plays.
// Header only, no JUCE. Tests: tests/ChordSnapTests.inc.

#include <algorithm>
#include <cstdint>
#include <set>
#include <tuple>
#include <vector>

#include "core/ChordLane.h"
#include "core/Song.h"

namespace lynx::chordsnap
{
struct Map
{
    const std::vector<SongChord>* chords = nullptr; // the lane's list, sorted by start; not owned
    std::int64_t origin = 0;                        // the song tick of the pattern's tick 0
    bool on = false;
    bool active() const noexcept { return on && chords != nullptr && ! chords->empty(); }
};

// The chord at the pattern's tick `tick`, or nullptr (switched off, or no chord there).
inline const SongChord* chordAt (const Map& m, std::int64_t tick) noexcept
{
    if (! m.active())
        return nullptr;
    const auto i = chordlane::indexAt (*m.chords, m.origin + tick);
    return i < 0 ? nullptr : &(*m.chords)[(std::size_t) i];
}

inline bool inChord (const SongChord& c, int key) noexcept
{
    return (chordlane::pitchClasses (c) & (1 << chordlane::wrap12 (key))) != 0;
}

// The key of a note drawn at `key` and starting at `tick`.
inline int snapKey (const Map& m, int key, std::int64_t tick) noexcept
{
    const auto* c = chordAt (m, tick);
    return c == nullptr ? key : chordlane::follow (key, *c, chordlane::followChordTones);
}

// The next chord note above (+1) or below (-1) `key`; `key` itself at the end of the keyboard. A semitone without a chord.
inline int stepKey (const Map& m, int key, std::int64_t tick, int direction) noexcept
{
    const auto* c = chordAt (m, tick);
    const auto step = direction < 0 ? -1 : 1;
    for (auto k = key + step; k >= 0 && k <= 127; k += step)
        if (c == nullptr || inChord (*c, k))
            return k;
    return key;
}

// Moves the notes `indices` onto the chords at their starts. Returns how many changed key.
inline int placeNotes (Pattern& pattern, const std::vector<int>& indices, const Map& m)
{
    if (! m.active())
        return 0;
    std::vector<int> order;
    for (const auto i : indices)
        if (i >= 0 && i < (int) pattern.notes.size())
            order.push_back (i);
    std::sort (order.begin(), order.end(), [&pattern] (int a, int b) {
        const auto& x = pattern.notes[(std::size_t) a];
        const auto& y = pattern.notes[(std::size_t) b];
        return std::tie (x.start, x.channel, x.key, a) < std::tie (y.start, y.channel, y.key, b);
    });

    std::set<std::tuple<std::int64_t, int, int>> taken;
    int changed = 0;
    for (const auto i : order)
    {
        auto& n = pattern.notes[(std::size_t) i];
        if (chordAt (m, n.start) == nullptr)
            continue;
        const auto nearest = snapKey (m, n.key, n.start);
        auto key = nearest;
        while (taken.count ({ n.start, n.channel, key }) != 0)
        {
            const auto next = stepKey (m, key, n.start, 1);
            if (next == key) // (no chord note left above: they share the key)
            {
                key = nearest;
                break;
            }
            key = next;
        }
        taken.insert ({ n.start, n.channel, key });
        changed += key != n.key ? 1 : 0;
        n.key = key;
    }
    return changed;
}

// The chords that reach into the pattern's ticks [from, to), in pattern ticks: what the grid draws.
struct Span
{
    std::int64_t from = 0, to = 0;
    const SongChord* chord = nullptr;
};
inline std::vector<Span> spans (const Map& m, std::int64_t from, std::int64_t to)
{
    std::vector<Span> out;
    if (m.active())
        for (const auto& c : *m.chords)
        {
            const auto a = std::max (from, c.start - m.origin), b = std::min (to, c.end() - m.origin);
            if (a < b)
                out.push_back ({ a, b, &c });
        }
    return out;
}
} // namespace lynx::chordsnap
