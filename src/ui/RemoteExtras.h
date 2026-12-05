#pragma once

// calvinw/LYNX-SHARE remote-api-ui: the Remote Control operations this fork adds, registered through
// RemoteControl::addOperations so the core dispatcher stays as upstream wrote it.
//   transport.pause      stop and stay where playback was
//   ui.select            current pattern / selected channel / open the piano roll (view state)
//   browser.selection    the file highlighted in the Browser (read only)
//   project.new          LYNX's default new project (refused with unsaved changes)
//   project.save         File › Save without dialogs, to the current document or a path
//   channel.load_file    a channel's sound from a sample / SoundFont / FL synth preset / .lynxpreset (guarded)
//   channel.save_preset  a channel's hosted plugin saved as a .lynxpreset (guarded)
//   playlist.tracks      Playlist tracks' on/off switch and name, also while playing (guarded)
// The core keeps three in-place changes (engine/RemoteControl.cpp, "fork remote-api-ui"): transport.play's mode /
// pattern / fromTicks, and channel.set / mixer.set and pattern.replace_notes while playing.

#include <functional>

namespace lynx
{
class AudioEngine;
class MainComponent;

namespace remoteextras
{
// Call once at startup, on the message thread. `window` gives the main window's content, or nullptr while there is none.
void install (AudioEngine& engine, std::function<MainComponent*()> window);
} // namespace remoteextras
} // namespace lynx
