#pragma once

// Remote Control's `channel.load_file` (calvinw/LYNX-SHARE remote-api-ui): give a channel a sound from a file, the
// way the Browser opens one, without dialogs. Message thread only; each call is one undo step.
//   audio (.wav .flac .ogg .mp3 .aif .aiff .wv)  -> a Sampler channel playing it
//   SoundFont (.sf2 .sf3) + bank:program        -> a LYNX Soundfont channel on that preset (default: the lowest one)
//   FL synth preset (.fst .gmsynth)              -> LYNX's built-in Synth converted from it (3x Osc, Sytrus, Harmor,
//                                                   GMS, Harmless, MiniSynth, DX10, Fruit Kick, Ogun, Sakura)
//   plugin preset (.lynxpreset)                  -> that plugin (e.g. Serum 2) with the preset's whole state: on the
//                                                   channel's own plugin when it is the same one, else the channel
//                                                   (or a new one) becomes that plugin
// `channel.save_preset`: a channel's hosted plugin saved as a .lynxpreset (savePresetForRemote).

#include <juce_core/juce_core.h>

#include "engine/AudioEngine.h"

namespace lynx
{
struct LoadedSound
{
    int channel = -1;      // the channel's index in the Channel rack
    juce::String kind;     // "sampler", "soundfont" or "synth"
    juce::String name;     // the channel's name afterwards
};

// channel < 0: a new channel (named `name`, else after the file or preset). channel >= 0: that channel takes the
// sound in place - same index (so its notes stay), name (unless `name` is given), mixer track, volume, pan, mute,
// colour and identity. bank/program < 0: the font's lowest preset. Throws std::runtime_error with the reason.
LoadedSound loadSoundForRemote (AudioEngine& engine, const juce::File& file, int channel, const juce::String& name,
                                int bank, int program);

// Saves channel `channel`'s hosted plugin (its whole current state) as a .lynxpreset: to `file` when given (absolute,
// .lynxpreset), else <settings>/Presets/Plugins/<plugin>/<name>.lynxpreset - the folder of the plugin window's
// Presets menu and the Browser's "Plugin presets". Returns the file; throws std::runtime_error with the reason.
juce::File savePresetForRemote (AudioEngine& engine, int channel, const juce::File& file, const juce::String& name);
} // namespace lynx
