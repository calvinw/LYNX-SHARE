// calvinw/LYNX-SHARE remote-api-ui: Playlist markers as sections, bar / beat positions and marker lookup
// (core/PlaylistTimeline.h), on the markers plan's fixture: 16 bars of 4/4 at 960 PPQ, Intro at bar 1, Verse at 5,
// Hook at 9.

#include "core/PlaylistTimeline.h"

namespace timelinetests
{
lynx::Song fixture()
{
    lynx::Song s;
    s.bpm = 90.0;
    s.beatsPerBar = 4;
    s.beatUnit = 4;
    s.mode = lynx::PlayMode::song;
    s.patterns.emplace_back().name = "Bars";
    lynx::Clip c;
    c.pattern = 0;
    c.start = 0;
    c.length = 16 * 4 * lynx::ppq; // 61440: the song ends after bar 16
    s.playlist.push_back (c);
    s.addMarker ({ 0, "Intro", 0, 4 });
    s.addMarker ({ 4 * 4 * lynx::ppq, "Verse", 0, 4 });
    s.addMarker ({ 8 * 4 * lynx::ppq, "Hook", 0, 4 });
    return s;
}
} // namespace timelinetests

TEST (playlist_timeline_sections_from_plain_markers)
{
    using namespace lynx;
    auto s = timelinetests::fixture();
    CHECK (timeline::songEnd (s) == 61440);
    auto sec = timeline::sections (s, timeline::songEnd (s));
    CHECK (sec.size() == 3);
    CHECK (sec[0].name == "Intro" && sec[0].start == 0 && sec[0].end == 15360);
    CHECK (sec[1].name == "Verse" && sec[1].start == 15360 && sec[1].end == 30720); // (set_loop(5, 8))
    CHECK (sec[2].name == "Hook" && sec[2].start == 30720 && sec[2].end == 61440);  // (the last one: to the song's end)

    // a marker at bar 13 splits the Hook (bars 9-12); a time signature, a key marker and an action are not boundaries
    s.addMarker ({ 12 * 4 * ppq, "Outro", 0, 4 });
    Marker key { 10 * 4 * ppq, "Key", 0, 4 };
    key.action = Marker::keyScale;
    s.addMarker (key);
    Marker skip { 11 * 4 * ppq, "Skip", 0, 4 };
    skip.action = Marker::markerSkip;
    s.addMarker (skip);
    sec = timeline::sections (s, timeline::songEnd (s));
    CHECK (sec.size() == 4 && sec[2].name == "Hook" && sec[2].end == 46080 && sec[3].name == "Outro" && sec[3].end == 61440);
    CHECK (timeline::sectionAt (s, 0, 61440)->name == "Intro");
    for (int i = 0; i < (int) s.markers().size(); ++i)
        if (s.markers()[(std::size_t) i].name == "Key")
            CHECK (! timeline::sectionAt (s, i, 61440).has_value() && ! timeline::isPlain (s.markers()[(std::size_t) i]));

    // two plain named markers at one tick: the second starts no section and is reported
    s.addMarker ({ 4 * 4 * ppq, "Verse 2", 0, 4 });
    std::vector<int> dup;
    sec = timeline::sections (s, timeline::songEnd (s), &dup);
    CHECK (dup.size() == 1 && s.markers()[(std::size_t) dup[0]].name == "Verse 2");

    // a marker at the song's end: an empty last section
    auto t = timelinetests::fixture();
    t.addMarker ({ 61440, "End", 0, 4 });
    sec = timeline::sections (t, timeline::songEnd (t));
    CHECK (sec.back().name == "End" && sec.back().empty() && sec[2].end == 61440);
    // unnamed plain markers start no section
    auto u = timelinetests::fixture();
    u.addMarker ({ 2 * 4 * ppq, "", 0, 4 });
    CHECK (timeline::sections (u, 61440).size() == 3);
}

TEST (playlist_timeline_bars_beats_and_meter_changes)
{
    using namespace lynx;
    auto s = timelinetests::fixture();
    CHECK (timeline::barStart (s, 1) == 0 && timeline::barStart (s, 5) == 15360 && timeline::barStart (s, 9) == 30720);
    CHECK (timeline::beatStart (s, 5, 1) == 15360 && timeline::beatStart (s, 5, 3) == 15360 + 2 * ppq);
    CHECK (! timeline::beatStart (s, 5, 5).has_value() && ! timeline::barStart (s, 0).has_value());
    auto p = timeline::positionOf (s, 15360 + ppq + 10);
    CHECK (p.bar == 5 && p.beat == 2 && p.remainder == 10);

    // 3/4 from bar 3: bars 3.. are 2880 ticks
    s.addMarker ({ 2 * 4 * ppq, "", 3, 4 });
    CHECK (timeline::barStart (s, 3) == 7680 && timeline::barStart (s, 4) == 7680 + 2880 && timeline::barStart (s, 5) == 7680 + 2 * 2880);
    CHECK (timeline::beatStart (s, 4, 3).has_value() && ! timeline::beatStart (s, 4, 4).has_value());
    CHECK (timeline::positionOf (s, 7680 + 2880).bar == 4);
    CHECK (timeline::sections (s, timeline::songEnd (s)).size() == 3); // (a signature is no section boundary)

    // a bar override renumbers bars in a way not modelled: bar positions are refused
    auto o = timelinetests::fixture();
    Marker over { 4 * 4 * ppq, "", 0, 4 };
    over.action = Marker::barOverride;
    o.addMarker (over);
    CHECK (! timeline::barsReliable (o) && ! timeline::barStart (o, 5).has_value() && ! timeline::beatStart (o, 5, 1).has_value());
}

TEST (playlist_timeline_lookup_and_names)
{
    using namespace lynx;
    auto s = timelinetests::fixture();
    auto f = timeline::find (s, "Verse", true);
    CHECK (f.index == 1 && f.candidates.empty());
    f = timeline::find (s, "verse", true); // (a unique case-insensitive match)
    CHECK (f.index == 1);
    CHECK (timeline::find (s, "Bridge", false).index == -1);
    s.addMarker ({ 12 * 4 * ppq, "VERSE", 0, 4 });
    f = timeline::find (s, "verse", true); // (two case-insensitive matches: never guessed)
    CHECK (f.index == -1 && f.candidates.size() == 2);
    f = timeline::find (s, "VERSE", true); // (an exact name first)
    CHECK (f.index >= 0 && s.markers()[(std::size_t) f.index].name == "VERSE");
    s.addMarker ({ 2 * 4 * ppq, "Dup", 0, 4 });
    s.addMarker ({ 3 * 4 * ppq, "Dup", 0, 4 });
    CHECK (timeline::find (s, "Dup", false).candidates.size() == 2);

    CHECK (timeline::nameProblem ("Verse").empty() && timeline::nameProblem ("Pré-refrão").empty());
    CHECK (! timeline::nameProblem ("").empty() && ! timeline::nameProblem ("   ").empty() && ! timeline::nameProblem (" Verse").empty());
    CHECK (! timeline::nameProblem ("a\tb").empty() && ! timeline::nameProblem (std::string ("a\x7f")).empty());
    CHECK (! timeline::nameProblem (std::string ("\xc3")).empty() && ! timeline::nameProblem (std::string (200, 'x')).empty());

    Marker sig { 0, "", 3, 4 };
    Marker punch { 0, "In", 0, 4 };
    punch.action = Marker::punchIn;
    CHECK (timeline::kindName (sig) == "timeSignature" && timeline::kindName (punch) == "punchIn" && timeline::kindName (s.markers()[0]) == "marker");
}
