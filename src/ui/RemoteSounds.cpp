#include "ui/RemoteSounds.h"

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/FlpImport.h"
#include "core/NativeEngines.h"
#include "core/PlaylistOps.h"
#include "core/SoundFont.h"
#include "core/SoundFontIndex.h"
#include "engine/PluginHost.h"
#include "ui/PluginPresetMenu.h"
#include "ui/SoundFontEditor.h"

namespace lynx
{
namespace
{
std::string std8 (const juce::String& s) { return s.toStdString(); }

// `fresh` takes the place of channel `index`, keeping what makes it the same rack channel.
void replaceInPlace (Song& song, int index, ChannelDef fresh, const std::string& name)
{
    auto& old = song.channels[(std::size_t) index];
    fresh.name = name.empty() ? old.name : name;
    fresh.mixerTrack = old.mixerTrack;
    fresh.volume = old.volume;
    fresh.pan = old.pan;
    fresh.muted = old.muted;
    fresh.colour = old.colour;
    fresh.uid = old.uid;
    old = std::move (fresh);
}

int pushChannel (AudioEngine& engine, ChannelDef c)
{
    int index = -1;
    engine.editSong ([&] (Song& s) {
        c.mixerTrack = s.claimFreeInsert();
        s.channels.push_back (c);
        index = (int) s.channels.size() - 1;
    });
    return index;
}
} // namespace

LoadedSound loadSoundForRemote (AudioEngine& engine, const juce::File& file, int channel, const juce::String& name,
                                int bank, int program)
{
    if (! file.existsAsFile())
        throw std::runtime_error ("No such file: " + std8 (file.getFullPathName()));
    const auto path = std8 (file.getFullPathName());
    const auto wanted = std8 (name.trim());
    const auto channels = (int) engine.getSong().channels.size();
    if (channel >= channels)
        throw std::runtime_error ("No channel " + std::to_string (channel));
    LoadedSound out;

    if (file.hasFileExtension ("wav;flac;ogg;mp3;aif;aiff;wv"))
    {
        const auto fileName = std8 (file.getFileNameWithoutExtension());
        if (channel >= 0)
            engine.editSong ([&] (Song& s) {
                auto& c = s.channels[(std::size_t) channel];
                const auto keep = c.name;
                audioclips::loadSampleInto (c, path, fileName);
                c.name = wanted.empty() ? keep : wanted;
            });
        else
        {
            ChannelDef c;
            c.name = wanted.empty() ? fileName : wanted;
            c.instrument = InstrumentKind::sampler;
            c.samplePath = path;
            channel = pushChannel (engine, c);
        }
        out.kind = "sampler";
    }
    else if (file.hasFileExtension ("sf2;sf3"))
    {
        int firstBank = 0, firstProgram = 0;
        if (! firstSoundFontPreset (path, firstBank, firstProgram))
            throw std::runtime_error ("Not a SoundFont LYNX can read: " + path);
        if (bank < 0 || program < 0)
            bank = firstBank, program = firstProgram;
        bool found = false;
        std::string presetName;
        for (const auto& p : sf::scanFontFile (path).presets)
            if (p.bank == bank && p.program == program)
                found = true, presetName = p.name;
        if (! found)
            throw std::runtime_error ("The font has no preset " + std::to_string (bank) + ":" + std::to_string (program));
        if (channel >= 0)
        {
            auto fresh = sf::makeChannel (path, bank, program);
            engine.editSong ([&] (Song& s) { replaceInPlace (s, channel, fresh, wanted); });
            sf::PresetIndex::shared().addFont (path);
        }
        else
        {
            channel = addSoundFontChannel (engine, path, bank, program);
            if (! wanted.empty())
                engine.editSong ([&] (Song& s) { s.channels[(std::size_t) channel].name = wanted; });
        }
        out.kind = "soundfont";
    }
    else if (file.hasFileExtension ("tbio;mrp"))
    {
        // Toxic Biohazard's .tbio and Morphine's .mrp: the generator LYNX plays natively, with the preset loaded,
        // as the Browser opens them (natives::channelFromAnyPreset)
        auto native = natives::channelFromAnyPreset (path, std8 (file.getFileNameWithoutExtension()), flStudioAccess());
        if (! native)
            throw std::runtime_error ("LYNX could not read this preset: " + path);
        if (! wanted.empty())
            native->name = wanted;
        if (channel >= 0)
            engine.editSong ([&] (Song& s) { replaceInPlace (s, channel, std::move (*native), wanted); });
        else
            channel = pushChannel (engine, std::move (*native));
        out.kind = "native";
    }
    else if (file.hasFileExtension ("fst;gmsynth"))
    {
        juce::MemoryBlock data;
        if (! file.loadFileAsData (data))
            throw std::runtime_error ("Could not read " + path);
        const auto* bytes = static_cast<const std::uint8_t*> (data.getData());
        const auto synth = synthFromFlPreset (std::vector<std::uint8_t> (bytes, bytes + data.getSize()));
        if (! synth)
            throw std::runtime_error ("LYNX converts presets of 3x Osc, Sytrus, Harmor, GMS, Harmless, MiniSynth, DX10, "
                                      "Fruit Kick, Ogun and Sakura only: " + path);
        ChannelDef fresh;
        fresh.instrument = InstrumentKind::synth;
        fresh.synth = *synth;
        fresh.name = wanted.empty() ? std8 (file.getFileNameWithoutExtension()) : wanted;
        if (channel >= 0)
            engine.editSong ([&] (Song& s) { replaceInPlace (s, channel, fresh, wanted); });
        else
            channel = pushChannel (engine, fresh);
        out.kind = "synth";
    }
    else if (file.hasFileExtension ("lynxpreset"))
    {
        const auto preset = pluginpresetui::readLynxPreset (file);
        if (! preset)
            throw std::runtime_error ("Not a plugin preset (.lynxpreset of a hosted plugin): " + path);
        const auto id = juce::String::fromUTF8 (preset->pluginId.c_str());
        const auto described = engine.getPluginHost().find (id);
        if (described == nullptr)
            throw std::runtime_error ("The preset is for " + preset->pluginName + ", which LYNX has not found (scan plugins)");
        if (! described->isInstrument)
            throw std::runtime_error (preset->pluginName + " is an effect; load its preset in a mixer slot");
        const auto state = juce::MemoryBlock (preset->state.data(), preset->state.size()).toBase64Encoding().toStdString();
        const auto presetName = preset->name.empty() ? std8 (file.getFileNameWithoutExtension()) : preset->name;
        // one remote history step: a state change on the same plugin is restored into the running instance
        // (AudioEngine::syncRemotePluginStates), anything else instantiates the plugin with that state
        engine.editSongRemoteTransaction ([&] (Song& s) {
            if (channel >= 0)
            {
                auto& c = s.channels[(std::size_t) channel];
                if (c.instrument == InstrumentKind::plugin && c.plugin.id == preset->pluginId)
                {
                    c.plugin.state = state;
                    if (! wanted.empty()) c.name = wanted;
                    return;
                }
                ChannelDef fresh;
                fresh.instrument = InstrumentKind::plugin;
                fresh.plugin.id = preset->pluginId;
                fresh.plugin.name = preset->pluginName;
                fresh.plugin.state = state;
                replaceInPlace (s, channel, fresh, wanted);
                return;
            }
            ChannelDef c;
            c.name = wanted.empty() ? presetName : wanted;
            c.instrument = InstrumentKind::plugin;
            c.plugin.id = preset->pluginId;
            c.plugin.name = preset->pluginName;
            c.plugin.state = state;
            c.mixerTrack = s.claimFreeInsert();
            s.channels.push_back (c);
            channel = (int) s.channels.size() - 1;
        });
        out.kind = "plugin";
    }
    else
        throw std::runtime_error ("Unsupported file type (audio, .sf2/.sf3, an FL synth .fst/.gmsynth, Toxic .tbio, Morphine .mrp or a plugin "
                                  ".lynxpreset): " + path);

    out.channel = channel;
    out.name = juce::String (engine.getSong().channels[(std::size_t) channel].name);
    return out;
}

juce::File savePresetForRemote (AudioEngine& engine, int channel, const juce::File& file, const juce::String& name)
{
    if (channel < 0 || channel >= (int) engine.getSong().channels.size())
        throw std::runtime_error ("No channel " + std::to_string (channel));
    auto instrument = engine.getChannelInstrument (channel);
    auto* hosted = dynamic_cast<PluginInstrument*> (instrument.get());
    if (hosted == nullptr)
        throw std::runtime_error ("Channel " + std::to_string (channel) + " is not a hosted plugin (e.g. Serum 2)");
    auto& plugin = hosted->getInstance();
    const auto presetName = name.trim().isNotEmpty() ? name.trim()
                          : file != juce::File() ? file.getFileNameWithoutExtension()
                                                 : juce::String (engine.getSong().channels[(std::size_t) channel].name);
    auto target = file;
    if (target == juce::File())
        target = pluginpresetui::folderFor (plugin.getName()).getChildFile (juce::File::createLegalFileName (presetName) + ".lynxpreset");
    if (! target.hasFileExtension ("lynxpreset"))
        throw std::runtime_error ("A preset file must end in .lynxpreset");
    if (! target.getParentDirectory().createDirectory())
        throw std::runtime_error ("Could not create " + std8 (target.getParentDirectory().getFullPathName()));
    juce::String error;
    if (! pluginpresetui::save (plugin, target, presetName, error))
        throw std::runtime_error (std8 (error.isNotEmpty() ? error : juce::String ("Could not save the preset")));
    return target;
}
} // namespace lynx
