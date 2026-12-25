// Snap to chords (calvinw fork, core/ChordSnap.h): drawn and moved notes land on the Chord lane's chord at their place.

#include "core/ChordSnap.h"
#include "core/EditorPolish.h"

namespace chordsnaptests
{
constexpr std::int64_t bar = 4 * (std::int64_t) lynx::ppq;

inline lynx::SongChord chord (int root, int quality, int atBar, int bass = -1)
{
    lynx::SongChord c;
    c.start = atBar * bar;
    c.length = bar;
    c.root = root;
    c.quality = quality;
    c.bass = bass;
    return c;
}
// Am F C G, a bar each
inline std::vector<lynx::SongChord> loop() { return { chord (9, 1, 0), chord (5, 0, 1), chord (0, 0, 2), chord (7, 0, 3) }; }

inline lynx::Note note (int key, std::int64_t start, int channel = 0)
{
    lynx::Note n;
    n.key = key;
    n.start = start;
    n.length = lynx::ppq;
    n.channel = channel;
    return n;
}
} // namespace chordsnaptests

TEST (chordsnap_off_or_without_chords_nothing_moves)
{
    using namespace lynx;
    const auto list = chordsnaptests::loop();
    const std::vector<SongChord> none;
    CHECK (chordsnap::snapKey ({}, 74, 0) == 74);
    CHECK (chordsnap::snapKey ({ &list, 0, false }, 74, 0) == 74);
    CHECK (chordsnap::snapKey ({ &none, 0, true }, 74, 0) == 74);
    CHECK (chordsnap::snapKey ({ &list, 0, true }, 74, 4 * chordsnaptests::bar) == 74); // after the last chord
    CHECK (chordsnap::snapKey ({ &list, 0, true }, 74, -1) == 74);
    CHECK (chordsnap::stepKey ({}, 60, 0, 1) == 61 && chordsnap::stepKey ({}, 60, 0, -1) == 59);
}

TEST (chordsnap_a_key_lands_on_the_chord_at_its_place_in_every_octave)
{
    using namespace lynx;
    using chordsnaptests::bar;
    const auto list = chordsnaptests::loop();
    const chordsnap::Map m { &list, 0, true };
    // C E D G over each bar, as the lane plays them for a channel that follows it
    const int drawn[] = { 72, 76, 74, 67 };
    const int want[4][4] = { { 72, 76, 72, 69 }, { 72, 77, 72, 65 }, { 72, 76, 72, 67 }, { 71, 74, 74, 67 } };
    for (int b = 0; b < 4; ++b)
        for (int i = 0; i < 4; ++i)
            CHECK (chordsnap::snapKey (m, drawn[i], b * bar + i * (std::int64_t) ppq) == want[b][i]);
    // a chord starts exactly at its bar line
    CHECK (chordsnap::snapKey (m, 77, bar - 1) == 76 && chordsnap::snapKey (m, 77, bar) == 77);
    // every key goes at most three semitones, onto a chord note, and stays there when snapped again
    for (int b = 0; b < 4; ++b)
        for (int key = 0; key < 128; ++key)
        {
            const auto k = chordsnap::snapKey (m, key, b * bar);
            CHECK (std::abs (k - key) <= 3 && chordsnap::inChord (list[(std::size_t) b], k));
            CHECK (chordsnap::snapKey (m, k, b * bar) == k);
        }
}

TEST (chordsnap_reads_the_lane_where_the_pattern_plays)
{
    using namespace lynx;
    using chordsnaptests::bar;
    const auto list = chordsnaptests::loop();
    const chordsnap::Map third { &list, 2 * bar, true }; // the pattern's first clip at bar 3: its bar 1 is over C
    CHECK (chordsnap::snapKey (third, 74, 0) == 72);
    CHECK (chordsnap::snapKey (third, 72, bar) == 71); // G
    CHECK (chordsnap::snapKey (third, 74, 2 * bar) == 74);
    const auto shown = chordsnap::spans (third, 0, 8 * bar);
    CHECK (shown.size() == 2 && shown[0].from == 0 && shown[0].to == bar && shown[0].chord->root == 0 && shown[1].chord->root == 7);
    // a trimmed clip: the pattern's tick 0 lies before the chord
    const chordsnap::Map early { &list, -bar / 2, true };
    CHECK (chordsnap::chordAt (early, 0) == nullptr);
    CHECK (chordsnap::spans (early, 0, bar).front().from == bar / 2);
}

TEST (chordsnap_steps_through_the_chord)
{
    using namespace lynx;
    const auto list = chordsnaptests::loop();
    const chordsnap::Map m { &list, 0, true };
    CHECK (chordsnap::stepKey (m, 69, 0, 1) == 72 && chordsnap::stepKey (m, 72, 0, 1) == 76 && chordsnap::stepKey (m, 69, 0, -1) == 64);
    CHECK (chordsnap::stepKey (m, 74, 0, 1) == 76 && chordsnap::stepKey (m, 74, 0, -1) == 72); // from off the chord
    CHECK (chordsnap::stepKey (m, 124, 0, 1) == 124 && chordsnap::stepKey (m, 0, 0, -1) == 0);
}

TEST (chordsnap_notes_that_start_together_keep_apart)
{
    using namespace lynx;
    using chordsnaptests::bar;
    using chordsnaptests::note;
    const auto list = chordsnaptests::loop();
    const chordsnap::Map m { &list, 0, true };
    Pattern p;
    // C D E F held together over Am; the same D later, and on another channel; a D after the chords
    p.notes = { note (77, 0), note (72, 0), note (74, 0), note (76, 0), note (74, ppq), note (74, 0, 1), note (74, 4 * bar) };
    CHECK (chordsnap::placeNotes (p, { 0, 1, 2, 3, 4, 5, 6, 99, -1 }, m) == 5);
    CHECK (p.notes[1].key == 72 && p.notes[2].key == 76 && p.notes[3].key == 81 && p.notes[0].key == 84);
    CHECK (p.notes[4].key == 72 && p.notes[5].key == 72 && p.notes[6].key == 74);
    CHECK (chordsnap::placeNotes (p, { 0, 1, 2, 3, 4, 5, 6 }, m) == 0); // a second time changes nothing
    // only the notes asked for; the time, length and velocity stay
    Pattern q;
    q.notes = { note (74, 0), note (74, ppq) };
    CHECK (chordsnap::placeNotes (q, { 1 }, m) == 1);
    CHECK (q.notes[0].key == 74 && q.notes[1].key == 72 && q.notes[1].start == ppq && q.notes[1].length == ppq);
}

TEST (chordsnap_slash_bass_and_sevenths_count)
{
    using namespace lynx;
    std::vector<SongChord> list { chordsnaptests::chord (0, 0, 0, 2), chordsnaptests::chord (9, 1, 1) };
    list[1].extensions = { 10 };
    const chordsnap::Map m { &list, 0, true };
    CHECK (chordsnap::snapKey (m, 74, 0) == 74);                   // C/D: the D is allowed
    CHECK (chordsnap::snapKey (m, 67, chordsnaptests::bar) == 67); // Am7: the G
}
