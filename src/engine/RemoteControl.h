#pragma once

#include <functional>
#include <memory>
#include <vector>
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

    // More operations from the app, beside setExtension's (several may be added; call before create, message thread).
    // A guarded operation is an edit: it runs after the checks every edit passes (expectedProjectId / expectedEpoch /
    // expectedRevision, not recording, no mouse gesture). Unguarded ones are view or file operations that take no
    // project guards, like setExtension's. readOnly: a timeout cannot have changed anything. slow: up to 60 s, not 5 s.
    // Capabilities are reported as true in status and api.describe. Handlers throw RemoteError (engine/RemoteError.h)
    // for a coded failure, or std::runtime_error.
    struct Operation
    {
        using Handler = std::function<juce::var (const juce::var& args, const std::function<bool()>& cancelled)>;
        juce::String name;
        Handler handler;
        bool guarded = false, readOnly = false, slow = false;
    };
    static void addOperations (std::vector<Operation> operations, juce::StringArray capabilities = {});

private:
    struct Impl;
    explicit RemoteControl (std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl;
};
} // namespace lynx
