<p align="center">
  <img src="docs/img/logo.png" alt="LYNX SHARE logo" width="96" height="96">
</p>

<h1 align="center">LYNX SHARE, remote-api-ui fork</h1>

<p align="center"><strong>LYNX SHARE with more Remote Control operations, so an AI agent can make music with you in the
DAW: edits while the song plays, saving, sounds and samples, mixer routing, listening, and Playlist markers and loops.</strong></p>

<p align="center">
  <a href="https://github.com/calvinw/LYNX-SHARE/releases/latest"><strong>Download (Apple Silicon Mac)</strong></a> ·
  <a href="https://github.com/calvinw/LynxShareMCP"><strong>LynxShareMCP</strong></a> (the MCP server) ·
  <a href="#what-this-fork-adds">What it adds</a> ·
  <a href="#building">Build</a> ·
  <a href="https://github.com/Ka1-S/LYNX-SHARE"><strong>Upstream LYNX SHARE</strong></a>
</p>

---

This is a fork of **[Ka1-S/LYNX-SHARE](https://github.com/Ka1-S/LYNX-SHARE)**, the free and open-source DAW with
FL Studio-style patterns, Ableton Live-style clip launching and a simple one-window mode. **Everything about the DAW
itself is upstream's work.** For LYNX SHARE's features, user guide, official downloads (Windows, macOS, Linux), Discord
and website, go to the [upstream repository](https://github.com/Ka1-S/LYNX-SHARE) and
[lynx-share.com](https://lynx-share.com).

This fork adds operations to LYNX SHARE's official Remote Control API (`lynx-control/1`). The
**[LynxShareMCP](https://github.com/calvinw/LynxShareMCP)** server (also on
[PyPI](https://pypi.org/project/lynx-share-mcp/) as `lynx-share-mcp`) uses them so Claude Code, Codex or Antigravity
CLI can build and edit a song while you watch and keep working in the window. Every agent edit is one undo step in
the app.

The fork tracks upstream (currently LYNX SHARE 0.1.34-beta) and only adds to it. The DAW works as it always does.
Remote Control is off until you turn it on.

## Download

**Mac with Apple Silicon:** the [latest release](https://github.com/calvinw/LYNX-SHARE/releases/latest) has
`LYNX-remote-api-ui-<date>-macos-arm64.zip`.

1. Unzip it, which gives `LYNX.app`. Put it in `~/lynx-share` (LynxShareMCP's `install.sh` looks there) or in
   Applications.
2. The app is ad-hoc signed, not notarized. The first time, Control-click it and choose **Open**. On macOS 15 or
   newer, try once, then go to System Settings > Privacy & Security > **Open Anyway**. Or in Terminal:
   ```sh
   xattr -dr com.apple.quarantine ~/lynx-share/LYNX.app
   ```
3. Optional: check the download with `shasum -a 256 -c SHA256SUMS.txt` (the file is attached to the release).

**Intel Mac, Linux or Windows:** [build it](#building), or use an
[official upstream release](https://github.com/Ka1-S/LYNX-SHARE/releases). The MCP works with those too, with fewer
tools.

## Use it with an AI agent

The easiest setup is to paste this into Claude Code or Codex. It installs this app and the MCP server in
`~/lynx-share`:

> Follow https://github.com/calvinw/LynxShareMCP/blob/main/docs/AGENT_SETUP.md to set up LYNX SHARE and the
> lynx-share MCP server.

Or by hand:

```sh
mkdir -p ~/lynx-share && cd ~/lynx-share
git clone https://github.com/calvinw/LynxShareMCP.git
cd LynxShareMCP && ./install.sh     # registers lynx-share with Claude Code, Codex and agy
```

Restart the client, then ask for something like *"Launch LYNX SHARE, make a 4-bar lo-fi beat at 85 BPM and play it"*.
The agent's `lynx_launch` starts the app with Remote Control on. If you start the app yourself, turn on
**Settings > General > Remote control**.

To check that you are running this fork, ask *"check LYNX status"*. `status.capabilities` lists the additions below,
and a stock build has none of them.

## What this fork adds

Each addition is an operation in `api.describe` and a capability flag in `status`. They are documented in
[`docs/REMOTE_CONTROL.md`](docs/REMOTE_CONTROL.md).

| Area | Operations / capabilities | What an agent can do |
|---|---|---|
| Files and view | `project.save`, `project.new`, `transport.pause`, `ui.select`; `mode`, `pattern`, `fromTicks` on `transport.play` | save, start a new project, pause, play from a position, select a pattern or channel and open the piano roll |
| Edits while playing | `editsWhilePlaying` (also `notesWhilePlaying`, `tracksWhilePlaying`, `levelsWhilePlaying`) | every edit (notes, patterns, clips, channels, effects, plugin knobs, undo) without stopping the song |
| Sounds | `channel.load_file`, `channel.save_preset`, `browser.selection` | load samples, FL synth presets, SoundFonts and plugin presets (Serum 2 factory presets too); save a plugin's state; use what you highlighted in the Browser |
| Playlist | `playlist.tracks`, `playlist.add_audio` (`playlistAudio`), `channel.delete`, `pattern.delete` | track on/off, solo and names; drop samples as audio clips; delete channels and patterns in any project |
| Mixer | `mixer.inspect`, `mixer.track`, `mixer.route` (`mixerRouting`) | read the mixer, rename tracks, add sends, buses and sidechain links |
| Listening | `listen.start`, `listen.status`, `listen.cancel` (`listen`) | capture what the Master plays to a WAV while it keeps playing: whole loop passes, the next N seconds, or the Audio logger's history |
| Markers and loops | `playlist.timeline`, `playlist.marker`, `playlist.loop`, `transport.gotoMarker` (`playlistMarkers`); `transport.playSection` (`sectionPlayback`) | read and edit Playlist markers as song sections, loop bars or a section, clear the loop, jump to a marker, play a section once and stop exactly at its end |

Edits go through the same guards as upstream's API. Each is checked against the project revision the agent read, so
an edit planned on a stale view is refused instead of landing in the wrong place.

## Branches and releases

- **`remote-api-ui`** (the default branch) is upstream plus the operations above. It only gains merges from upstream
  and new commits, never rebases.
- Releases are tagged **`remote-api-ui-YYYY.MM.DD`**. These tags never start with `v`, so upstream's release
  workflow does not run on them. Each release says which LynxShareMCP version it pairs with, and since
  `remote-api-ui-2026.12.19` includes a prebuilt Apple Silicon app.
- Problems with the fork's operations or the MCP: open an issue [here](https://github.com/calvinw/LYNX-SHARE/issues)
  or on [LynxShareMCP](https://github.com/calvinw/LynxShareMCP/issues). Problems with the DAW itself: report them
  [upstream](https://github.com/Ka1-S/LYNX-SHARE/issues), after checking they also happen in an official release.

## Building

The same as upstream. [`docs/SETUP_DEV.md`](docs/SETUP_DEV.md) has the full development setup, including Windows.

**macOS** needs the Xcode command line tools (`xcode-select --install`), CMake and Ninja (`brew install cmake ninja`):

```sh
git clone https://github.com/calvinw/LYNX-SHARE.git && cd LYNX-SHARE
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target LYNX
# -> build/LYNX_artefacts/Release/LYNX.app
```

**Linux** (Ubuntu 24.04 packages):

```sh
sudo apt install build-essential cmake ninja-build pkg-config libasound2-dev libjack-jackd2-dev libx11-dev \
  libxrandr-dev libxinerama-dev libxcursor-dev libxext-dev libxcomposite-dev libfreetype-dev libfontconfig1-dev libgl-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target LYNX
# -> build/LYNX_artefacts/Release/LYNX
```

The first build takes a while. `-DLYNX_BUILD_TESTS=OFF -DLYNX_BUILD_TOOLS=OFF` builds only the app.

**Tests:**

```sh
cmake --build build --target lynx_tests && ./build/lynx_tests --no-times       # core tests
(cd build && ctest -R lynx_remote --output-on-failure)                         # Remote Control suites
build/LYNX_artefacts/Release/LYNX.app/Contents/MacOS/LYNX --listentest report.txt   # listening and markers self-test (macOS)
```

LynxShareMCP's end-to-end suite runs against a build too: `LYNX_BIN=<path to LYNX> .venv/bin/pytest` in its checkout.
It opens LYNX in a throwaway settings profile and never touches your own projects.

The fork's code lives mainly in `src/ui/RemoteExtras.cpp` (registration and capabilities), `src/engine/Remote*.cpp`,
`src/engine/ListenService.cpp`, `src/core/LiveListen.cpp` and `src/core/PlaylistTimeline.cpp`.

## Credits and notice

**LYNX SHARE is by [Ka1-S](https://github.com/Ka1-S) and its contributors**: see the
[upstream repository](https://github.com/Ka1-S/LYNX-SHARE). This fork only adds the Remote Control operations above.

LYNX SHARE is an independent implementation. FL Studio, FL Studio Mobile and Ableton Live were studied only to
understand their behavior and file formats; no Image-Line or Ableton code was copied. FL Studio and FL Studio Mobile
are trademarks of Image-Line Software; Ableton and Live are trademarks of Ableton AG. LYNX SHARE and this fork are not
affiliated with, endorsed or sponsored by any of them. VST is a registered trademark of Steinberg Media Technologies
GmbH. Logo by **w3teal**.

Built with [JUCE](https://juce.com), [CLAP](https://github.com/free-audio/clap), the [WavPack](https://www.wavpack.com)
decoder, [ysfx](https://github.com/JoepVanlier/ysfx) with WDL's EEL2 and the Steinberg ASIO SDK; their licenses are
in [`THIRD_PARTY.md`](THIRD_PARTY.md). Privacy: see [`PRIVACY.md`](PRIVACY.md). This fork's prebuilt macOS app is
built on a personal machine and ad-hoc signed; it is not one of upstream's signed release binaries.

## License

Like upstream, this fork is free software under the [GNU Affero General Public License v3.0](LICENSE). You may use,
study, modify and redistribute it. Anyone who distributes a modified version (including as a network service) must
publish its source code under the same license. The source of every fork release is its tag in this repository.
