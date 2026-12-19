# LYNX Remote Control, version 1

LYNX Remote Control is a local API for editors, controllers and producer agents.
It is independent of any particular client. It uses authenticated IPv4 loopback
TCP and newline-delimited UTF-8 JSON. It does not expose scripting or a network
listener on other interfaces.

Enable **Settings › General › Let other apps on this PC control LYNX (Remote API)**. It is off by default, and the
application displays its active status. Disabling it stops the listener and
removes its discovery record. Automated launches can explicitly set
`LYNX_CONTROL_ENABLED=1`; setting a discovery path alone does not enable access.
The ordinary update preference and automatic update check are unchanged.

`LYNX --demo` (a developer mode for scripted recordings, [DEMO_MODE.md](DEMO_MODE.md)) turns Remote Control on for
that run, hides its status strip and adds view operations (`ui.*`, `session.*`) that find and click controls by
component ID.

## Discovery and authentication

The default record is `control/connection.json` inside LYNX's settings folder:

| Platform | Default location |
| --- | --- |
| Windows | `%APPDATA%\LYNX\control\connection.json` |
| macOS | `~/Library/Application Support/LYNX/control/connection.json` |
| Linux | `$XDG_CONFIG_HOME/LYNX/control/connection.json`, normally `~/.config/LYNX/control/connection.json` |

Store-packaged Windows builds use their redirected application-data folder.
`LYNX_CONTROL_DISCOVERY` can select an absolute record path. Test profiles use
`$LYNX_PROFILE_DIR/LYNX/control/connection.json`.

The record contains `protocol: "lynx-control/1"`, `host: "127.0.0.1"`, an ephemeral
`port`, `pid`, `appVersion`, and a random 64-character lower-case hexadecimal
`token`. Treat the token as a credential. Never put it in a command argument,
log, model prompt or request. The record is atomically published, owner-only
(POSIX mode `0600`; a private current-user DACL on Windows), and rotated when the
listener starts. Clients must reject shared, symlink/reparse and incompatible
records. Bind discovery to the expected process when reconnecting.

Each connection performs this handshake before an operation:

1. Client sends `{"type":"hello","protocol":"lynx-control/1","nonce":C}`.
2. Server returns `{"type":"challenge","protocol":"lynx-control/1","nonce":S,"proof":P}`.
3. Client verifies the server proof, then sends `{"type":"auth","proof":Q}`.
4. Server returns `{"type":"ready","protocol":"lynx-control/1"}`.

`C` and `S` are independent random 32-character lower-case hexadecimal nonces.
The key is the token's ASCII text, not its hex-decoded bytes. Proofs are lower-case
HMAC-SHA-256 hex:

```text
P = HMAC(token, "lynx-control/1\nserver\n" + C + "\n" + S)
Q = HMAC(token, "lynx-control/1\nclient\n" + C + "\n" + S)
```

There is no final newline in the signed message. Compare proofs in constant
time. A client must verify `P` before sending `Q` or an operation. Handshake frames
are limited to 1 KiB and depth 8 before JSON parsing. Operation frames are limited
to 1 MiB and depth 64. The listener limits handshake time and validates canonical
UTF-8 and nesting before conversion or recursive parsing. Malformed, overlong,
surrogate and out-of-range encodings are rejected. It does not accept older or
client-specific protocols.

## Requests, results and edit guards

After authentication, send one `{"op":"status","args":{}}` line. The connection
returns one result and closes:

```json
{"ok":true,"result":{"projectId":"…","controlEpoch":"…","revision":42}}
```

Every successful operation includes the current `projectId`, process-lifetime
`controlEpoch` and monotonic `revision`. Keep the complete triple. Persistent
edits and history operations require `expectedProjectId`, `expectedEpoch` and
`expectedRevision` from the observation used to plan them. A newer revision
does not authorize an index copied from an older layout. Read again after a
structural change. Remote changes are refused during recording or a held mouse
gesture; structural, device, document and history operations also require stopped
playback. Each accepted persistent request is one native undo step. A no-op
document transaction creates no step and does not advance the revision.

Errors have this form:

```json
{"ok":false,"error":"…","code":"changed","uncertain":false}
```

Codes include `invalid`, `busy`, `changed`, `limit`, `failed` and `uncertain`.
An uncertain write may have committed. Inspect the project before deciding what
to do; never automatically repeat it. Loss of a write response has the same
ambiguity even when no structured error arrives. Authentication failures disclose
no credential.

## Observe the project

- `api.describe` lists this connection's supported operations, capabilities,
  protocol and frame limits.
- `status` returns bounded project identity, revision, tempo, the meter
  (`beatsPerBar`, `beatUnit` and `barTicks`, the length of one bar in ticks),
  transport state, position, current pattern and collection counts without
  copying the project. `session.inspect` reports the same meter fields.
- `changes {fromRevision,limit?}` returns up to 128 observed revision changes and
  `gap`/`hasMore`. It is a bounded polling feed, not a push subscription or an
  exhaustive edit log. Several UI changes between observations may coalesce.
  A gap requires a fresh project read. Do not infer an undo lineage from revisions.
- `session.inspect` returns a bounded overview. Large projects use `project.read`.
- `pattern.notes`, `plugin.inspect`, `instrument.catalog`, `effect.catalog` and
  `playlist.inspect` provide narrower paginated views. Hosted parameter values
  use normalized `0..1` values. Catalog IDs are opaque exact strings.
- `device.state` returns `deviceStateHash` covering current saved state of
  channels, mixer devices and nested devices. It captures live vendor state and
  requires stopped playback/recording. A vendor GUI may change opaque state
  without a native revision; use document/device hashes in addition to revisions.

Every `pattern.notes` object contains `start`, `length`, `channel`, `key`,
`velocity`, `pan`, `muted`, `finePitch`, `slide`, `porta`, `release`, `modX`,
`modY`, `colour`, `group`, `chance`, `velocityRange`, `chanceGroup`,
`chanceOne` and `expression`. `pattern.replace_notes` requires all these fields, including
default values, and rejects unsupported fields. Read the complete notes before
replacing them so an edit retains expression it does not intend to change.
`pattern.replace_notes` also works while the transport plays (status
`capabilities.notesWhilePlaying`, calvinw/LYNX-SHARE remote-api-ui): during playback
it takes the piano roll's edit path, so the running loop hears the new notes at
once; it is still one undo step and still needs the project guard. On builds
whose status reports `capabilities.editsWhilePlaying` every other edit works
while playing too (see "Edits while playing" below); otherwise they require
stopped playback. Every edit requires stopped recording.
`chance` is a probability in `0..1`, `velocityRange` is in `-1..1`,
`chanceGroup` is a nonnegative integer, and `chanceOne` is a boolean. A true
`chanceOne` flag is retained even when its chance group is currently zero.
`expression` holds the note's MPE curves (issue #108) as
`{"pitch": [[tick, cents], ...], "timbre": [[tick, value], ...], "pressure": [[tick, value], ...]}`:
all three lanes are required (an empty array = none), ticks count from the note's
start (960 per quarter note) and must rise, pitch is in cents in `-4800..4800`
(added to `finePitch`), timbre (the MPE slide, CC 74; 0.5 = 64) and pressure are
in `0..1`, at most 4096 points per lane. Values are linear between points.

## Typed pattern operations

The `patterns` capability advertises `pattern.create`, `pattern.clone` and
`pattern.set`. Each requires the normal project/process/revision guards and
stopped playback/recording, and commits one remote-owned native undo step.

- `pattern.create`: optional `index` is an insertion position from zero through
  the pattern count; omit it to append. Optional `name` defaults to the next
  unused `Pattern N`. Optional `lengthTicks` defaults to zero (automatic).
- `pattern.clone`: required `index` names an existing source. The complete copy
  is inserted immediately after it; optional `name` replaces the copy's default
  name. Notes and all expression fields, events, markers, loops and colour are
  retained; the new pattern gets a fresh identity.
- `pattern.set`: required `index` plus `name`, `lengthTicks` or both. Omitted
  metadata is preserved. A no-op does not advance revision or add history.

Names contain 1–256 characters, include non-whitespace text and have no control
characters. `lengthTicks` (PPQ 960) is zero, which follows the notes
automatically, or a whole number of bars of the song's meter from 1 through 999
(`barTicks` from `status` times the bar count), the lengths LYNX's own pattern
length box sets. Restating a pattern's current length is a no-op even when it is
not a whole bar (an imported project). A positive length cannot end before an
existing note. Creation/cloning select
the new pattern. Playlist clips, Pattern Blocks across arrangements and channel
Loop Starter references keep their source targets as indices shift. Length
changes resize untrimmed full-pattern clips as in LYNX's UI; trimmed clips keep
their lengths. Results include `index`, `patternId`, `name`, `lengthTicks`,
`effectiveLengthTicks`, `patternCount` and `changed`, plus the common identity
metadata. Session pattern rows expose explicit/effective length and colour.
Refresh after each committed indexed edit. Pattern deletion is not a typed
operation; a valid document transaction can edit the full native model subject
to its reference and identity rules.

## Read a complete project document

`project.read` exposes every field of LYNX's native versioned project format,
including channels, native synthesis data, hosted and nested device state,
patterns/notes/expression, routing, automation and all arrangements. It uses the
same native JSON field schema as `.lynx` projects, with full model numeric
precision instead of the compact numbers used for ordinary saved files.
Hosted binary state and some native engine state remain opaque encoded data;
readable hosted parameter information comes from `plugin.inspect`.

First request:

```json
{"op":"project.read","args":{"limit":32768}}
```

Result fields are `snapshotId`, `documentHash` (SHA-256), `encoding: "base64"`,
`data`, `offset`, `totalBytes`, optional `nextOffset`, and the identity/revision
triple. Decode each `data` chunk to bytes, concatenate them, verify the total size
and hash, then decode UTF-8 JSON. A byte chunk may end within a UTF-8 character.
Do not parse individual chunks or treat a page as the complete project.

Continuation:

```json
{"op":"project.read","args":{"snapshotId":"…","expectedDocumentHash":"…","offset":32768,"limit":32768}}
```

Pages come from an immutable snapshot, never a mixture of reads. Limits are
1–65,536 bytes per page (default 32,768), 64 MiB per complete document, four
retained snapshots and 64 MiB total retained document bytes. New reads can evict
old snapshots. A changed project/revision or an expired/wrong snapshot is refused;
restart the read. Full snapshots require stopped playback and recording and do
not enter history or update project working time.

## Atomically edit project data

`project.edit` accepts a snapshot ID/hash and 1–128 JSON Patch operations. Supported
RFC 6902 operations are `test`, `add`, `replace` and `remove`; paths use RFC 6901
JSON Pointer escaping (`~0` for `~`, `~1` for `/`). It stages every operation on a
copy, validates the complete result, then commits once:

```json
{
  "op":"project.edit",
  "args":{
    "expectedProjectId":"…","expectedEpoch":"…","expectedRevision":42,
    "snapshotId":"…","expectedDocumentHash":"…",
    "patch":[
      {"op":"test","path":"/bpm","value":130},
      {"op":"replace","path":"/bpm","value":142},
      {"op":"replace","path":"/patterns/0/name","value":"Verse"}
    ]
  }
}
```

The hash is checked against a fresh exact snapshot, including live vendor state,
before any undo step is created. The result includes `changed`, `operationCount`,
the resulting `documentHash` and identity/revision. Failed validation leaves the
project and history unchanged. Changed transactions invalidate old snapshots.

The document is a low-level native-format interface. Arrays and references are
literal: when inserting/removing/reordering a collection, update its dependent
indices in the same transaction. The server rejects dangling references and
cyclic mixer routing; it cannot infer the musical intent of valid index changes.
Prefer typed operations for common structural actions because those perform their
native reference remapping.

Unknown fields, invalid types, unsupported values, silently clamped/discarded
content and duplicate identities are refused by a native-format round trip.
Optional properties use their canonical native representation; remove an
optional property to restore a default the writer omits. New entities omit their
`uid` and receive a fresh native ID. Existing IDs must stay unique. Project format,
project lineage/counter and collaboration identity are read-only. Explicitly
unlock a content-locked Playlist row before changing its clips. Transactions are
limited to depth 64, four million JSON nodes, one million items per array, 100,000
channels/patterns/automations, 501 mixer tracks and 500 Playlist rows.

Typed operations include tempo and channel/mixer level changes, catalog-based
instrument insertion/replacement, pattern creation/cloning/name/length changes,
note replacement, device parameter batches,
effect loading/removal and Playlist editing. `api.describe` is authoritative for
the running build; additional typed operations can be added without replacing
the document API. Separate typed requests are separate undo steps. Document
transactions change project data, not settings, filesystem contents, plugin
scans, saving or rendering.

Document fields are explicitly allowlisted, including nested objects and
collections. Replacing a parent object, collection or the root does not bypass
the field policy. Project title, author, genre and comments are editable;
`info.url`, `info.showOnOpen`, creation time and accumulated work time are
read-only. Every changed object must contain only reviewed fields, including
members that were left unchanged; wholly unchanged subtrees are preserved.
New native save-format fields therefore require an API policy review before
their containing object can be edited.

Document edits can reuse only asset references already declared in the project,
with the exact existing spelling. They cannot introduce new sample/zone paths,
native engine data/DLL paths, effect sources, stand-in files, plugin loader IDs
or foreign-plugin locators. This check also covers nested Patcher nodes, bus-head
effects and parallel effect branches, and applies to new entities as well as
existing ones. New UNC, device and relative-path aliases are not normalized into
an allowlisted resource. Import new assets in LYNX first; use the catalog-based
typed operations to load new instruments or effects. The project data/output
folder and each mixer's recording output destination remain unchanged through
document transactions. Asset import and output-path configuration need separate
explicit operations.

Known native encoded state is inspected too: Video Player video paths, Visualizer
image paths, HTML NoteBook page/launch addresses, and decoded native sample/wave
resource references must retain a resource already declared in that same role.
A sample reference cannot become a new page-launch address. VFX Script payloads
may only preserve/reuse an exact pre-existing payload; document edits cannot add
or change script code, including inside Patcher. Hosted `plugin.state` and
`substituteFor.state` are read-only at the existing device identity, including
inside parallel branches, nested Patcher nodes and bus heads. Document edits
cannot supply new nonempty blobs or copy them into another device slot. Channel
UIDs preserve state when channels are reordered; nested devices and effects
without UIDs retain their container-slot identity. Use typed parameter operations
or the plugin editor to change a hosted device, and explicit catalog replacement
when a fresh device instance is intended.

The known native formats above are checked before a commit. Opaque hosted device
state is not a portable parameter schema and remains read-only in `project.edit`.
Restoring existing state through native history or the plugin editor calls the
corresponding device inside LYNX; that device may perform its own filesystem or network I/O. Remote
Control is not a sandbox for plugins or state blobs. Use only trusted clients and
trusted device state even when explicit path fields are restricted.

`transport.play` uses the current Song/Pattern mode. Authenticated
`transport.stop` stops playback/recording even after the project triple has gone
stale. `history.undo` and `history.redo` require current guards; optional
`expectedDeviceStateHash` refuses a restore after unrelated opaque device-state
changes. These are native history operations, not selective per-client undo.
Clients must establish ownership of the intended top step before issuing them.
Device-state refusal checks apply only to these API history calls. Local
undo/redo and History-window jumps retain normal native behavior after device
changes, including while Remote Control is off.

## Edits while playing (calvinw/LYNX-SHARE remote-api-ui)

When status reports `capabilities.editsWhilePlaying`, guarded edits no longer
wait for playback to stop: `project.read` / `project.edit`, `pattern.*`,
`playlist.edit`, `channel.create`, `instrument.replace`, `effect.load` /
`effect.remove`, `tempo.set`, `channel.load_file` and the rest take the
window's own edit path while the transport runs, as a click in the Playlist
or the Channel rack does: one undo step each, published to the running engine,
with the same project guard. Differences from a stopped edit:

- Running hosted plugins' states are not captured while playing (they drift as
  they play), so snapshots and `project.read` show their last saved state and
  the device-state fence is not applied.
- `plugin.parameters_set` on a hosted plugin turns its knobs on the running
  instance, like turning them in its own window: heard at once, kept by the
  next save, **not** an undo step (the result says `undoable: false`). Native
  effects' parameters remain normal undo steps.
- An edit that would rewrite a running hosted plugin's saved state in place
  (a `.lynxpreset` loaded onto a channel that already runs that plugin) is
  refused with `busy` until playback stops.
- `history.undo` / `history.redo` act as the window's Cmd+Z / Cmd+Shift+Z.

Recording still refuses every edit.

## View, transport and file operations

These operations act on what the producer sees and on files, not on project
data. `api.describe` lists them when the running build has them.

- `transport.pause {}` stops playback and leaves the playhead where it was, so
  the next `transport.play` resumes there. Like `transport.stop`, it needs no
  project guard. The result has `playing: false` and `positionTicks`.
- `transport.play` takes optional `mode` (`"song"` or `"pattern"`), `pattern`
  (a pattern index, made current first) and `fromTicks` (where to start). It
  still requires the normal project guard. Changing the mode or the current
  pattern is view state: it creates no undo step, but it does advance the
  revision, so read `status` again before the next guarded edit.
- `playlist.tracks {tracks: [{index, muted?, name?}, ...]}` sets Playlist
  tracks' mute switch (the header LED: a muted track's clips are silent) and
  name, 1 to 128 tracks per call, one undo step, with the project guard.
  `playlist.inspect` reads them back. It works while the transport plays
  (status `capabilities.tracksWhilePlaying`) through the UI's edit path. Solo
  is FL's "mute every other track": a client sends those switches.
- Mixer routing (status `capabilities.mixerRouting`), each one undo step with
  the project guard, also while playing:
  - `mixer.inspect {all?}` (read-only): every mixer track in use (or all) with
    `name`, `volume`, `pan`, `muted`, `solo`, `toMaster`, `masterLevel`,
    `sends: [{to, level, pre, sidechainOnly}]`, `effects` (count) and the
    `channels` that feed it.
  - `mixer.track {index, name}` renames a mixer track (`""` restores the
    default "Insert N" label).
  - `mixer.route {from, to, enabled?, level?, pre?, only?, sidechain?}`: the
    route from insert `from` into `to` (0 = Master). `enabled: false` removes
    it; `level` is the route knob, 0..1.9031 (1 = a new route's level; an
    existing route keeps its level unless given); `pre` makes a pre-fader send
    (not to the Master); `only` drops `from`'s other routes (FL's "Route to this
    track only"); `sidechain: true` is FL's "Sidechain to this track" (a
    level-0 send, and the compressors/limiters/vocoders on `to` without a side
    input listen to `from`; the result's `effectsListening` counts them). A
    route that would make a loop is refused.
- `channel.set` and `mixer.set` (volume, pan, mute, solo) also work while
  playing (status `capabilities.levelsWhilePlaying`), like moving a fader in
  the window.
- `playlist.add_audio {path? | paths?, track, startTicks?, reuse?}` drops
  files on the Playlist exactly as a drag from the Browser onto the clip area
  at that track and time does: a sample becomes an **audio clip** (an
  audio-clip channel plays it; the clip is the sample's own length at the
  project tempo, with the drop's auto-warp when that option is on), a MIDI
  file becomes pattern clips, a video a video clip; several files go on
  consecutive tracks. `reuse: true` plays a sample that already has an
  audio-clip channel through it instead of a new channel per drop. One undo
  step, with the project guard; it works while playing. The result lists the
  new clips (`kind`, `track`, `startTicks`, `lengthTicks`, and `channel` /
  `channelName` for audio). Status `capabilities.playlistAudio`.
- `channel.delete {index}` is the Channel rack's Delete: the channel goes with
  its notes, rack loop points and audio clips (in every arrangement), and every
  later channel reference is renumbered (notes, clips, automation targets,
  instrument tracks). The last channel cannot be deleted. One undo step, with
  the project guard; it works while playing.
- `pattern.delete {index}` is the Pattern menu's Delete: the pattern goes with
  its clips in every arrangement, and later pattern references are renumbered
  (clips, pattern blocks, Loop Starter channels, the current pattern). Deleting
  the last pattern leaves an empty "Pattern 1". One undo step, with the project
  guard; it works while playing.
- `browser.selection {}` reports the file selected in the main Browser:
  `selected`, `path`, `name` and `kind` (`sample`, `soundfont`, `preset`,
  `plugin`, `folder`, `other`, or `none` when nothing is selected). It is view
  state: no project guard, no undo step. Pass `path` to `channel.load_file` to
  load what the producer picked by ear. Status
  `capabilities.browserSelection` says whether the running window offers it.
- `ui.select {pattern?, channel?, pianoRoll?}` makes a pattern current, selects
  a channel in the Channel rack (both by index), and with `pianoRoll: true` opens
  the Piano roll on them. It needs no project guard and creates no undo step. A
  pattern change advances the revision as above. The result has `currentPattern`.
- `project.save {path?}` saves like File › Save: to the project's own file, or
  to `path`, which must be absolute (`.lynx` is added when missing). A project
  that has never been saved (or only exists as an autosave) needs a `path`. The
  result has the saved `path`; a failure has code `failed` and the reason.
- `project.new {path?}` starts LYNX's default new project, like File › New
  without its dialog, and saves it to `path` when given (absolute, `.lynx`
  added, and no file may exist there yet). It is refused with code `busy` while
  the open project has unsaved changes, so it never discards work. The result
  has `path` (empty when none was given) and the new `projectId`; the project
  identity changes, so a client must read `status` again.
- `channel.load_file {path, channel?, name?, bank?, program?}` gives channel
  `channel` (an index; omitted: a new channel) the sound in the file at `path`
  (absolute), the way the Browser opens it: audio (a Sampler), a SoundFont
  preset (`bank` + `program`, else its lowest), an FL synth preset (`.fst`,
  converted to LYNX's Synth) or a hosted plugin's `.lynxpreset`. A preset of
  the plugin the channel already has only changes its state (restored into the
  running instance); otherwise the channel becomes that plugin. A replaced
  channel keeps its index, mixer track, volume, pan and identity. It needs the
  project guard and is one undo step. The result has `channel`, `channelId`,
  `kind` (`sampler`, `soundfont`, `synth` or `plugin`) and `name`.
- `channel.save_preset {channel, name?, path?}` saves channel `channel`'s hosted
  plugin with its whole current state as a `.lynxpreset`: to `path` (absolute,
  `.lynxpreset`) or, with `name`, to `Presets/Plugins/<plugin>/<name>.lynxpreset`
  in LYNX's settings folder, where the plugin window's Presets menu and the
  Browser's "Plugin presets" list it. It takes the project guard like other
  operations but only writes a file: no undo step, the revision stays. The
  result has `path` and `channel`.

These operations write files or change the view, so a client should run them
only when its user asks.

In the source, these operations live in `src/ui/RemoteExtras.cpp` and are added
to the dispatcher with `RemoteControl::addOperations` (`src/engine/RemoteControl.h`):
each one says whether it is an edit (it then passes the same project guard as
the built-in edits), read-only, or slow. Only the `transport.play` options and
the while-playing paths of `pattern.replace_notes`, `channel.set` and
`mixer.set` are changes inside the core dispatcher.

## Live listening (calvinw/LYNX-SHARE remote-api-ui)

Status `capabilities.listen`. Three operations capture what the Master plays,
**after its fader** (its effects, EQ, volume, pan and mute, every unsaved
instrument and mixer change: the signal the Audio logger's file tap and the
real-time bounce take) to a WAV file, while playback goes on. They are view /
file operations: no project guard, no revision, no undo step, nothing in the
project changes, and playback is never started, stopped, moved, soloed or reset.

- `listen.start {loops? | seconds? | last_seconds?, requestId?}` starts a job
  and answers at once with `jobId` and `state`. At most one selector:
  - `loops` (a whole number, 1..8; the default is one): the next complete
    passes of the loop that plays. The pass under way when the request arrives
    is skipped; the file starts on the first frame of the next pass and ends
    right before the first frame of the pass after the last one, so
    `loops: 2` holds two passes with their join intact (effects ring on across
    it). The loop is what the transport really does: the Playlist's loop region
    (`loopKind: "loopRegion"`), the whole song when no region loops and the song
    repeats (`"wholeSong"`, from its start or its Loop marker; a loop range
    whose switch is off gives a warning), or the current pattern in Pattern mode
    (`"pattern"`). Playback must be running (`failed` otherwise). The passes are
    found from the engine's own wraps, to the sample, including tempo changes
    and the Master's delay compensation (the audio of a pass starts
    `latencySamples` after the transport's wrap, as the real-time bounce trims).
  - `seconds` (0 < s <= 120): exactly `round(seconds × rate)` frames of the
    Master from the next audio block, across loop wraps. It also works while
    stopped (live notes, tails or silence; a warning says so).
  - `last_seconds` (0 < s <= 120): the newest audio the Audio logger (Tools ›
    Audio logger) holds at its current recording position, also while stopped.
    It does not turn the logger on or change its settings: when it is off the
    job fails with how to turn it on. Settings › Recording position has a new
    **Post fader** choice (off by default; the old choices and saved settings
    are kept); with "Pre effects" or "Post effects, pre fader" the result warns
    that the master volume is not in it. Only audio logged since the position
    last changed is returned (`tap` names the position). The logger stops
    storing after 8 s of silence, so this is retained audio time, not elapsed
    time; fewer frames than asked give `partial: true` and a warning.
  - `requestId` (a string of at most 64 characters): a retried start with the
    same id returns the same job instead of starting another.
- `listen.status {jobId}` (read-only): `state` is `waiting` (for the next pass,
  or the first block), `capturing`, `writing`, `ready`, `cancelled` or
  `failed` (with `code` and `error`). Progress: `passesDone`,
  `framesCaptured`, `elapsedSeconds`. When `ready`, the result also has `path`
  (absolute), `format` (`"wav float32"`), `sampleRate`, `channels` (2, left
  then right), `frames`, `seconds`, `peakDbfs` / `rmsDbfs` per side (`null`
  for silence), `silent`, `tap` (`masterPostFader` for live captures),
  `latencySamples` and `alignmentSamples` (live captures, below), `warnings`,
  and for loops `loopKind`, `loopStartTicks`, `loopEndTicks`, `passes`,
  `wrapOffsets` (the frames where passes 2.. begin) and `framesWaited`; for
  seconds `loopKind` (`"none"` when playback doesn't repeat or is stopped),
  `loopStartTicks` / `loopEndTicks` (when a loop plays), `loopWraps`,
  `wrapOffsets`, `wrapOffsetsTruncated`, `transportStoppedAtStart`,
  `transportStoppedDuring`, `positionJumped`; for history `availableFrames`,
  `partial`, `lostFrames`.

What the timing fields measure (live captures):

- `latencySamples`: the Master's delay compensation while the capture ran, in
  samples — how far the Master's output lags the transport (a limiter's
  look-ahead, a plugin's reported latency). It is a property of the Master, so
  `loops` and `seconds` on the same Master report the same number.
- `alignmentSamples`: how far the capture's boundaries were moved because of
  it. `loops` starts and ends its passes where they are heard, `latencySamples`
  after the transport's wraps, so it equals `latencySamples`. `seconds` is not
  aligned to anything: it keeps exactly the next `round(seconds × rate)` frames
  the Master produces from the next audio block, so it is 0.
- A **pass start** is where the playing loop begins again, as heard (transport
  position + `latencySamples`). In Song mode (`loopRegion`, `wholeSong`) that
  is a **transport wrap**: the playhead jumps back to the loop's start. In
  Pattern mode the transport **never wraps** — the playhead keeps counting up
  and the pattern plays the position modulo its length — so a pass start is a
  **pattern repetition**: where the position crosses a multiple of the
  pattern's length (placed as the scheduler places a note on the pattern's
  first tick). Playback starting, or a seek landing, on the pattern's start is
  not counted as a repetition.
- `wrapOffsets` (both modes) lists the pass starts inside the file as frame
  offsets from its first frame (0 < offset < `frames`): for `loops` the joins
  between its passes, for `seconds` every pass start that falls inside it, of
  either kind. `loopWraps` (seconds) is how many there were; `wrapOffsets`
  holds the first 1024 (`wrapOffsetsTruncated` says when there were more). A
  warning says when the Master's delay is longer than an audio block (a pass
  start in the first `latencySamples` frames may then be missing), when the
  delay changed, or when the loop changed during the capture.
- `listen.cancel {jobId}` stops a waiting or capturing job (nothing is kept).

One job runs at a time; a second `listen.start` is `busy`. A loops capture
fails, keeping nothing and leaving playback alone, when the transport stops, a
seek / marker jump / skip moves the playhead, the loop range, mode, current
pattern or its length changes, the Master's delay compensation changes, the
audio device restarts, an export holds the engine, another project is opened,
no pass starts within 120 s, or the passes are longer than 120 s (checked up
front at the current tempo too: `limit`). Playback that does not repeat (a
linear recording, a punch, Pattern mode with Loop record off, an empty song) is
`invalid`: use `seconds`. Mixer and instrument changes during a capture are
simply heard. Every job ends by itself: a capture completes or fails, and a
deadline (the wait plus the capture plus 15 s) cancels one whose audio stopped
arriving, so a client that disappears leaves nothing running.

What is not in the file: anything after the Master's fader tap — FL's Current
track effect on the Master, the main volume knob, the Finish dock's
loudness-matched "Hear without", the tempo tapper's mute, hardware output
routing, the output clipper and the latency ping — and no microphone or system
audio.

Files: 32-bit float stereo WAV at the device rate, named
`listen-<date>-<time>-<jobId>.wav` in LYNX's own folder `LYNX listen` under
JUCE's temporary folder for the app (`~/Library/Caches/LYNX/LYNX listen` on
macOS, `/tmp/LYNX listen` on Linux, `%TEMP%\LYNX listen` on Windows; the full
path is in `path`), made private to the user (0700). A LYNX started with a
disposable profile (`LYNX_PROFILE_DIR`) uses `<profile>/cache/LYNX listen`
instead, so its files and its cleanup stay inside the profile and never reach
the normal folder or another profile's. A file is written under a hidden
temporary name and renamed when complete, so a listed file is always whole. No
client path is accepted. Files are kept for 30 minutes, then deleted when the
next job starts or LYNX starts — only in that LYNX's own folder, not in
sub-folders or through links, and only files named exactly as the service
writes them (`listen-YYYYMMDD-HHMMSS-<12 hex digits>.wav`, its hidden
`.partial`, and the MCP's 16-bit copy `…-pcm16.wav` beside it); the Audio logger's own files are never touched. Memory: a loops capture sets aside
124 s of stereo float at the device rate (about 45 MiB at 48 kHz), a seconds
capture what it needs, freed when the file is written.

Self-test: `LYNX --listentest report.txt` plays the live engine on a stand-in
audio device and checks every capture against the device's output, sample for
sample (engine/ListenSelfTest.cpp).

## Playlist markers, sections and the loop (calvinw/LYNX-SHARE remote-api-ui)

Builds with the `playlistMarkers` capability read and edit the Playlist's time markers and loop range;
`sectionPlayback` adds playing one section once. All work playing or stopped, for the current arrangement only.

**Bars and ticks.** Bars and beats are 1-based and whole, as the ruler shows them (time signature markers included).
A bar range is inclusive (`startBar: 5, endBar: 8` is four bars); a tick range is half-open `[startTicks, endTicks)`.
An arrangement with bar override markers refuses bar positions (`unsupported`): give ticks there.

**Sections.** A section runs from a plain named marker (no action, no time signature) to the next one, the last
to the song's end. Time signatures, key changes, punch points and marker actions are listed but are not boundaries. A
second plain named marker at the same tick starts no section and is reported in `duplicateSectionMarkers`.

**Marker references.** A name (exact first, then a unique case-insensitive match; two matches are `ambiguous`, with
the candidates in the message), or `{index, tick, name}` copied from `playlist.timeline` (`changed` when the marker
now at that index differs). Writes take an optional `expectedArrangement`.

| Operation | Guarded | What |
|---|---|---|
| `playlist.timeline` | no (read) | arrangement, ppq, bpm, meter, `barsReliable`, markers (`index`, `tick`, `bar`, `beat`, `name`, `kind`, `editable`), sections, `songEnd`, the stored `loop` (`stored`, `enabled` = the loop switch, `plays`), `playback` (`kind`: `pattern`, `loopRegion`, `wholeSong`, `sectionOnce`, `runsOn`, its `range`, `playing`, `position`), `audition`, `performanceMode` |
| `playlist.marker` | yes | `action: "add"` with `name` and `tick` or `bar` (+ `beat`); `"rename"` with `marker`, `newName`; `"delete"` with `marker`. Plain markers only (`protected` otherwise). One undo step each; a rename to the same name changes nothing. A duplicate name, or a second plain marker at the same tick, is a `conflict` |
| `playlist.loop` | yes | `action: "set"` with `startTicks`/`endTicks` or `startBar`/`endBar`; `"section"` with `marker` (+ `endMarker`); `"clear"`. Set/section store the range, switch the loop on and to Song mode (reported as `modeChanged`, `enabledLoop`); `startPlayback: true` starts from the range's start, otherwise playing or stopped stays as it is (the playhead moves to the start only when outside). Clear only empties the range. Not undo steps (as the ruler); the same range again is a no-op without a new revision |
| `transport.gotoMarker` | yes | `marker`: seek to it in Song mode, keeping playing or stopped. A marker outside an active loop is a `conflict` |
| `transport.playSection` | yes | a range as `playlist.loop` takes it (no `action`): plays it once from its start and stops exactly at its end (the engine's own pause marker; tempo changes included). The stored loop is not changed; the engine's loop region is suspended only for the audition and comes back after. A stop, a seek, a loop or mode edit, another arrangement or project ends it early (`audition.ended`: `reachedEnd`, `stopped`, `seek`, `loopChanged`, `modeChanged`, `arrangementChanged`, `projectChanged`, `didNotStart`). Refused while recording, in Performance mode, with "Wait for input", or with a marker action inside the range |

Ranges must start before the song's end and may end at the end of the song's last bar at most. Performance mode
refuses loops, seeks and sections (`unsupported`).

`listen` captures the next whole pass of whatever loops (`loopKind: loopRegion` after a loop); it never chooses a
section by itself.

## Independent example client

[`examples/remote_control.py`](../examples/remote_control.py) uses only Python's
standard library. It validates private discovery, verifies the server first and
never retries writes. With remote control enabled:

```sh
python3 examples/remote_control.py status
python3 examples/remote_control.py describe
python3 examples/remote_control.py read --output project.json --metadata snapshot.json
# Write a JSON Patch array to patch.json using the complete observed project.
python3 examples/remote_control.py edit --snapshot snapshot.json --patch patch.json
```

The default command is read-only status. `read` refuses to overwrite output files.
Its metadata file contains the exact edit fence, not authentication material.
`edit` sends that explicitly planned write once; stale or expired fences require
another complete read and a new plan. Use `--discovery /absolute/path` for custom
or Store-packaged locations. Enabling remote control gives authenticated clients
the same project-editing authority as the local producer; keep discovery private.
