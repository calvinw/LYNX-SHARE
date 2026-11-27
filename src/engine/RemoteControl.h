#pragma once

#include <functional>
#include <memory>
#include <juce_core/juce_core.h>

namespace lynx
{
class AudioEngine;

// Opt-in, vendor-neutral local control. Disabled means no listener or discovery
// file. The engine and callbacks must outlive this object.
class RemoteControl final
{
public:
    static std::unique_ptr<RemoteControl> create (AudioEngine&, bool enabled, std::function<juce::String()> projectName,
                                                 std::function<juce::String()> projectPath = {});
    ~RemoteControl();
    bool active() const noexcept;
    juce::File discoveryFile() const;

    // Round 190np (LYNX --demo, ui/DemoMode.h): more operations, run by `handler` on the message thread like the others
    // (view operations of the window: they take no project guards). Listed by api.describe while set. Message thread.
    using Extension = std::function<juce::var (const juce::String& op, const juce::var& args)>;
    static void setExtension (juce::StringArray operations, Extension handler);

    // What `ui.select` and `project.save` need from the window (message thread only). Absent hooks make those
    // operations report that they are unavailable. Set once by the app; shared by every RemoteControl instance.
    struct UiHooks
    {
        std::function<void (int patternIndex)> selectPattern;
        std::function<void()> showPianoRoll;
        // Saves to `file` (or the current document when `file` is empty) like File › Save; returns the saved file,
        // or throws std::runtime_error with the reason.
        std::function<juce::File (const juce::File& file)> save;
        // Starts LYNX's default new project (File › New without its dialog), saved to `file` when given.
        std::function<void (const juce::File& file)> newProject;
        // `channel.load_file`: gives channel `channel` (or a new one when < 0) the sound in `file` - a sample, a
        // SoundFont preset (bank/program < 0: its lowest) or a converted FL synth preset. Returns {channel index,
        // kind, name} or throws std::runtime_error with the reason. One undo step.
        struct LoadedSound { int channel = -1; juce::String kind, name; };
        std::function<LoadedSound (const juce::File& file, int channel, const juce::String& name, int bank, int program)> loadSound;
        // `channel.save_preset`: channel `channel`'s hosted plugin as a .lynxpreset (to `file`, else the plugin's
        // presets folder under `name`). Returns the file or throws std::runtime_error. Writes a file only: no undo step.
        std::function<juce::File (int channel, const juce::File& file, const juce::String& name)> savePreset;
        // `browser.selection`: the file selected in the main Browser (an empty File when nothing is). View state only.
        std::function<juce::File()> browserSelection;
    };
    static void setUiHooks (UiHooks hooks);

private:
    struct Impl;
    explicit RemoteControl (std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl;
};
} // namespace lynx
