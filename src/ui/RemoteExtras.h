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
//   channel.delete       the Channel rack's Delete: a channel with its notes and audio clips (guarded)
//   pattern.delete       the Pattern menu's Delete: a pattern with its clips in every arrangement (guarded)
//   playlist.tracks      Playlist tracks' on/off switch and name, also while playing (guarded)
//   playlist.add_audio   files dropped on the Playlist as a Browser drag: samples become audio clips (guarded)
//   listen.start / listen.status / listen.cancel   capture what the Master plays (after its fader) to a WAV while
//                        playback goes on: the next whole loop passes, the next seconds, or the Audio logger's newest
//                        seconds (engine/ListenService.h, core/LiveListen.h). Capability "listen".
// The core keeps in-place changes ("fork remote-api-ui"): transport.play's mode / pattern / fromTicks, channel.set /
// mixer.set and pattern.replace_notes while playing (engine/RemoteControl.cpp), and every other edit while playing
// (editsWhilePlaying: AudioEngine::editSongRemoteTransaction / snapshotForRemoteControl, RemoteProjectControl,
// RemotePluginControl's live knob turns, history.undo / redo as the window's Cmd+Z).

#include <functional>

namespace lynx
{
class AudioEngine;
class MainComponent;

namespace remoteextras
{
// Call once at startup, on the message thread. `window` gives the main window's content, or nullptr while there is none.
void install (AudioEngine& engine, std::function<MainComponent*()> window);
// At quit, before the engine goes (message thread): ends a listen job and its worker.
void uninstall();
} // namespace remoteextras
} // namespace lynx
