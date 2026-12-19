#pragma once

// calvinw/LYNX-SHARE remote-api-ui: Remote Control's Playlist markers, sections, loop and section playback.
//
//   playlist.timeline     read-only: the current arrangement's markers, sections, song end, playhead, the stored loop
//                         range and the range playback really follows
//   playlist.marker       guarded: add / rename / delete one plain marker (one undo step each)
//   playlist.loop         guarded: set the loop range (ticks or inclusive bars), loop a section, or clear it (as the
//                         ruler: no undo step)
//   transport.gotoMarker  guarded: seek to a marker, playing or stopped (no undo step)
//   transport.playSection guarded: play a section once and stop at its end (AudioEngine::beginSectionAudition)
//
// Capabilities "playlistMarkers" (the first four) and "sectionPlayback". The rules for markers, sections and
// positions are core/PlaylistTimeline.h's; the wire contract is in docs/REMOTE_CONTROL.md.

#include <vector>

#include "engine/RemoteControl.h"

namespace lynx
{
class AudioEngine;

namespace remotetimeline
{
void addOperations (AudioEngine& engine, std::vector<RemoteControl::Operation>& ops);
} // namespace remotetimeline
} // namespace lynx
