#include "core/PlaylistTimeline.h"

#include <algorithm>
#include <cctype>

#include "core/MarkerPlan.h"
#include "core/Song.h"

namespace lynx::timeline
{
bool isPlain (const Marker& m) noexcept
{
    return ! m.isSignature() && m.action == Marker::none;
}

std::string kindName (const Marker& m)
{
    if (m.isSignature())
        return "timeSignature";
    switch (m.action)
    {
        case Marker::none: return "marker";
        case Marker::markerLoop: return "markerLoop";
        case Marker::markerSkip: return "markerSkip";
        case Marker::markerPause: return "markerPause";
        case Marker::songLoop: return "songLoop";
        case Marker::start: return "start";
        case Marker::patternLength: return "patternLength";
        case Marker::barOverride: return "barOverride";
        case Marker::timeSignature: return "timeSignature";
        case Marker::punchIn: return "punchIn";
        case Marker::punchOut: return "punchOut";
        case Marker::loopLength: return "loopLength";
        case Marker::keyScale: return "keyScale";
        default: return "action" + std::to_string (m.action);
    }
}

std::int64_t songEnd (const Song& song)
{
    const auto plan = makeMarkerPlan (song, false);
    return plan.songEnd > 0 ? plan.songEnd : song.songLength();
}

std::vector<Section> sections (const Song& song, std::int64_t end, std::vector<int>* duplicates)
{
    std::vector<Section> out;
    const auto& list = song.markers();
    for (int i = 0; i < (int) list.size(); ++i)
    {
        const auto& m = list[(std::size_t) i];
        if (! isPlain (m) || trimmed (m.name).empty())
            continue;
        if (! out.empty() && m.tick <= out.back().start)
        {
            if (duplicates != nullptr)
                duplicates->push_back (i);
            continue;
        }
        out.push_back ({ i, m.name, m.tick, 0 });
    }
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const auto next = k + 1 < out.size() ? out[k + 1].start : end;
        out[k].end = std::max (out[k].start, next);
    }
    return out;
}

std::optional<Section> sectionAt (const Song& song, int index, std::int64_t end)
{
    for (const auto& s : sections (song, end))
        if (s.markerIndex == index)
            return s;
    return std::nullopt;
}

bool barsReliable (const Song& song)
{
    for (const auto& m : song.markers())
        if (! m.isSignature() && m.action == Marker::barOverride)
            return false;
    return true;
}

namespace
{
// the bar numbered `bar` as the ruler lays it out (nullopt: past maxTick)
std::optional<Bar> barNumbered (const Song& song, int bar)
{
    std::int64_t to = std::max<std::int64_t> (1, (std::int64_t) bar * song.barTicks());
    for (;;)
    {
        const auto bars = song.barsBetween (0, std::min (to, maxTick + 1));
        for (const auto& b : bars)
            if (b.number == bar)
                return b;
        if (to > maxTick)
            return std::nullopt;
        to *= 2;
    }
}

// the time signature in force at `tick` (numerator, denominator)
std::pair<int, int> meterAt (const Song& song, std::int64_t tick)
{
    auto n = song.beatsPerBar, d = song.beatUnit;
    for (const auto& m : song.markers())
    {
        if (m.tick > tick)
            break;
        if (m.isSignature())
        {
            n = m.numerator;
            d = m.denominator;
        }
    }
    return { std::max (1, n), std::max (1, d) };
}
} // namespace

std::optional<std::int64_t> barStart (const Song& song, int bar)
{
    if (bar < 1 || bar > maxBar || ! barsReliable (song))
        return std::nullopt;
    if (const auto b = barNumbered (song, bar))
        return b->tick;
    return std::nullopt;
}

std::optional<std::int64_t> beatStart (const Song& song, int bar, int beat)
{
    if (beat < 1 || bar < 1 || bar > maxBar || ! barsReliable (song))
        return std::nullopt;
    const auto b = barNumbered (song, bar);
    if (! b)
        return std::nullopt;
    const auto [n, d] = meterAt (song, b->tick);
    const auto beatTicks = std::max<std::int64_t> (1, (std::int64_t) ppq * 4 / d);
    const auto at = b->tick + (std::int64_t) (beat - 1) * beatTicks;
    if (beat > n || at >= b->tick + b->length)
        return std::nullopt;
    return at;
}

Position positionOf (const Song& song, std::int64_t tick)
{
    tick = std::max<std::int64_t> (0, tick);
    const auto b = song.barAt (tick);
    const auto [n, d] = meterAt (song, b.tick);
    (void) n;
    const auto beatTicks = std::max<std::int64_t> (1, (std::int64_t) ppq * 4 / d);
    const auto into = tick - b.tick;
    return { b.number, (int) (into / beatTicks) + 1, into % beatTicks };
}

std::string trimmed (const std::string& s)
{
    auto from = s.find_first_not_of (" \t\r\n");
    if (from == std::string::npos)
        return {};
    auto to = s.find_last_not_of (" \t\r\n");
    return s.substr (from, to - from + 1);
}

std::string nameProblem (const std::string& name)
{
    if (trimmed (name).empty())
        return "the name is blank";
    if (name.size() > maxNameBytes)
        return "the name is longer than " + std::to_string (maxNameBytes) + " bytes";
    if (trimmed (name) != name)
        return "the name starts or ends with spaces";
    // control characters, and UTF-8 that does not decode
    for (std::size_t i = 0; i < name.size();)
    {
        const auto c = (unsigned char) name[i];
        if (c < 0x20 || c == 0x7f)
            return "the name contains control characters";
        const auto extra = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xe ? 2 : (c >> 3) == 0x1e ? 3 : -1;
        if (extra < 0 || i + (std::size_t) extra >= name.size())
            return "the name is not valid UTF-8";
        for (int k = 1; k <= extra; ++k)
            if (((unsigned char) name[i + (std::size_t) k] >> 6) != 0x2)
                return "the name is not valid UTF-8";
        i += (std::size_t) extra + 1;
    }
    return {};
}

namespace
{
std::string lower (std::string s)
{
    for (auto& c : s)
        c = (char) std::tolower ((unsigned char) c);
    return s;
}
} // namespace

Lookup find (const Song& song, const std::string& name, bool plainOnly)
{
    Lookup out;
    const auto& list = song.markers();
    auto pass = [&] (bool caseless) {
        out.candidates.clear();
        const auto want = caseless ? lower (name) : name;
        for (int i = 0; i < (int) list.size(); ++i)
        {
            const auto& m = list[(std::size_t) i];
            if (plainOnly && ! isPlain (m))
                continue;
            if ((caseless ? lower (m.name) : m.name) == want)
                out.candidates.push_back (i);
        }
    };
    pass (false);
    if (out.candidates.empty())
        pass (true);
    if (out.candidates.size() == 1)
        out.index = out.candidates.front();
    if (out.candidates.size() <= 1)
        out.candidates.clear();
    return out;
}
} // namespace lynx::timeline
