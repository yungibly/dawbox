// dawbox, the window. The open scenario plays through the current audio output,
// and a small page shows it: transport, tracks, faders, plugins.
//
// Nearly nothing is decided here. The Controller (src/engine) holds the session
// and does everything; the page (src/app/ui) draws what the Controller reports
// and sends back plain commands. This file is the part in between that only an
// app can do: the audio device, the window, file dialogs, and the plugins' own
// editor windows.
//
// Useful when working on it:
//   dawbox.app/Contents/MacOS/dawbox <scenario.json>   opens a scenario at once
//   DAWBOX_UI_DIR=<repo>/src/app/ui                    serves the page from disk: edit, press Cmd-R
//   DAWBOX_SELFTEST=1                                  no audio device; reports what the page drew, then quits
//   DAWBOX_SELFTEST=audio                              the same, but opens the audio output too (silently) and reports on it
//   DAWBOX_SELFTEST=editor                             the same as 1, but also opens the first plugin's editor window and presses
//                                                      Space in it, which has to play and then stop
//   DAWBOX_SELFTEST=reload                             the same as editor, then gives that plugin's file a new date, as a
//                                                      rebuild would, and reports whether dawbox switched to it
//   DAWBOX_SELFTEST=notes                              the same as 1, but first opens the first clip of notes on the page, adds a
//                                                      note to it there, and reports whether the session has it

#include <engine/PrivateFolder.h>
#include <engine/Controller.h>
#include <engine/PluginFolder.h>
#include <engine/PluginLoader.h>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include "UiData.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <map>

namespace
{

const juce::Colour background { 0xff16171a };

juce::String environment (const char* name)
{
    return juce::SystemStats::getEnvironmentVariable (name, {});
}

/** A command for the Controller, written the way the page writes them. */
juce::var command (const char* what, std::initializer_list<std::pair<const char*, juce::var>> fields = {})
{
    auto* object = new juce::DynamicObject();
    object->setProperty ("do", what);

    for (const auto& [name, value] : fields)
        object->setProperty (name, value);

    return object;
}

//==============================================================================
// The page: embedded in the app, or read from DAWBOX_UI_DIR while working on it.

juce::String mimeTypeFor (const juce::String& name)
{
    if (name.endsWith (".html")) return "text/html";
    if (name.endsWith (".js"))   return "text/javascript";
    if (name.endsWith (".css"))  return "text/css";
    if (name.endsWith (".svg"))  return "image/svg+xml";

    return "application/octet-stream";
}

std::optional<juce::WebBrowserComponent::Resource> pageResource (const juce::String& path)
{
    const auto name = path == "/" ? juce::String ("index.html")
                                  : path.fromFirstOccurrenceOf ("/", false, false).upToFirstOccurrenceOf ("?", false, false);

    const auto asResource = [&name] (const void* data, size_t size)
    {
        const auto* begin = static_cast<const std::byte*> (data);
        return juce::WebBrowserComponent::Resource { { begin, begin + size }, mimeTypeFor (name) };
    };

    if (const auto folder = environment ("DAWBOX_UI_DIR"); folder.isNotEmpty())
    {
        juce::MemoryBlock contents;

        if (! juce::File (folder).getChildFile (name).loadFileAsData (contents))
            return std::nullopt;

        return asResource (contents.getData(), contents.getSize());
    }

    for (int i = 0; i < UiData::namedResourceListSize; ++i)
    {
        if (name == UiData::originalFilenames[i])
        {
            int size = 0;
            const auto* data = UiData::getNamedResource (UiData::namedResourceList[i], size);
            return asResource (data, static_cast<size_t> (size));
        }
    }

    return std::nullopt;
}

/** A browser that stays on dawbox's own page. */
class Page final : public juce::WebBrowserComponent
{
public:
    using juce::WebBrowserComponent::WebBrowserComponent;

    bool pageAboutToLoad (const juce::String& url) override { return url.startsWith (getResourceProviderRoot()); }
    void newWindowAttemptingToLoad (const juce::String&) override {}
};

//==============================================================================
/** The space bar plays and stops from a plugin's window too, as in a DAW, when
    the plugin has no use for it and gives it back.

    Every window listens: JUCE hands a key to the component of its own that had
    the focus last, and a plugin's view is none of them, so a key from a plugin's
    window can arrive at the main one. (The page there keeps its own to itself.) */
class SpaceBar final : public juce::KeyListener
{
public:
    explicit SpaceBar (std::function<void()> whenPressed) : onPress (std::move (whenPressed)) {}

    using KeyListener::keyPressed;

    bool keyPressed (const juce::KeyPress& key, juce::Component*) override
    {
        if (key != juce::KeyPress (juce::KeyPress::spaceKey))
            return false;

        onPress();
        return true;
    }

private:
    std::function<void()> onPress;
};

/** A plugin's own editor, in a window of its own. */
class PluginWindow final : public juce::DocumentWindow
{
public:
    PluginWindow (juce::AudioPluginInstance& plugin, const juce::String& title, std::function<void()> whenClosed)
        : DocumentWindow (title, background, DocumentWindow::closeButton | DocumentWindow::minimiseButton),
          onClose (std::move (whenClosed))
    {
        setUsingNativeTitleBar (true);

        // A plugin with no editor of its own gets JUCE's plain list of its parameters.
        juce::AudioProcessorEditor* editor = plugin.hasEditor() ? plugin.createEditorAndMakeActive() : nullptr;

        if (editor == nullptr)
            editor = new juce::GenericAudioProcessorEditor (plugin);

        setContentOwned (editor, true);
        setResizable (editor->isResizable(), false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }

    ~PluginWindow() override
    {
        // The editor has to go before the plugin it belongs to.
        clearContentComponent();
    }

    void closeButtonPressed() override
    {
        // Closing destroys this window, so let this call finish first.
        juce::MessageManager::callAsync (onClose);
    }

private:
    std::function<void()> onClose;
};

class MainWindow final : public juce::DocumentWindow
{
public:
    explicit MainWindow (juce::Component& content)
        : DocumentWindow ("dawbox", background, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar (true);
        setContentNonOwned (&content, false);
        setResizable (true, false);
        setResizeLimits (760, 360, 6000, 4000);
        centreWithSize (1120, 640);
        setVisible (true);
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
};

//==============================================================================
class DawboxApplication final : public juce::JUCEApplication,
                                private juce::AudioIODeviceCallback,
                                private juce::Timer
{
public:
    const juce::String getApplicationName() override { return "dawbox"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return true; }

    //==========================================================================
    void initialise (const juce::String&) override
    {
        selfTest = environment ("DAWBOX_SELFTEST").isNotEmpty();

        // Editor windows hold on to plugins, so they close before the plugins go.
        controller.onPluginsWillChange = [this] { pluginWindows.clear(); };

        using Options = juce::WebBrowserComponent::Options;

        page = std::make_unique<Page> (
            Options{}
                .withNativeIntegrationEnabled()
                .withKeepPageLoadedWhenBrowserIsHidden()
                .withResourceProvider ([] (const auto& path) { return pageResource (path); })
                .withInitialisationData ("version", getApplicationVersion())
                .withEventListener ("licence", [] (const juce::var&)
                {
                    juce::URL ("https://www.gnu.org/licenses/agpl-3.0.html").launchInDefaultBrowser();
                })
                .withEventListener ("release", [] (const juce::var&)
                {
                    juce::URL ("https://github.com/yungibly/dawbox/releases/tag/v" JUCE_APPLICATION_VERSION_STRING)
                        .launchInDefaultBrowser();
                })
                .withEventListener ("command", [this] (const juce::var& fromPage) { run (fromPage); })
                .withEventListener ("ready", [this] (const juce::var&) { pageIsReady(); })
                .withEventListener ("log", [] (const juce::var& message) { std::cerr << "[page] " << message.toString() << std::endl; }));

        window = std::make_unique<MainWindow> (*page);
        window->addKeyListener (&spaceBar);
        page->goToURL (juce::WebBrowserComponent::getResourceProviderRoot());

        // The output opens at whatever rate the device is already running at,
        // and shares it: nothing is taken over from other apps.
        if (! selfTest || environment ("DAWBOX_SELFTEST") == "audio")
        {
            if (const auto error = devices.initialiseWithDefaultDevices (0, 2); error.isNotEmpty())
                problem = "The audio output could not be opened: " + error;

            devices.addAudioCallback (this);
        }

        for (const auto& argument : getCommandLineParameterArray())
            if (! argument.startsWithChar ('-'))
                run (command ("open", { { "path", juce::File::getCurrentWorkingDirectory().getChildFile (argument).getFullPathName() } }));

        startTimerHz (30);
    }

    /** macOS calls this when a scenario is opened with dawbox (`open -a`, or a
        file dropped on its icon), whether dawbox was already running or not. */
    void anotherInstanceStarted (const juce::String& files) override
    {
        if (const auto paths = juce::StringArray::fromTokens (files, true); ! paths.isEmpty())
            run (command ("open", { { "path", paths[0].unquoted() } }));
    }

    void shutdown() override
    {
        stopTimer();
        if (installing.valid())
        {
            installer.kill();
            installing.wait();
        }
        devices.removeAudioCallback (this);
        devices.closeAudioDevice();
        chooser.reset();
        pluginWindows.clear();
        controller.onPluginsWillChange = nullptr;  // the windows it would close are gone
        window.reset();
        page.reset();
    }

    void systemRequestedQuit() override
    {
        if (! controller.hasUnsavedChanges() || selfTest)
        {
            quit();
            return;
        }

        enum Answer { save = 1, discard = 2, cancel = 0 };

        question = juce::NativeMessageBox::showScopedAsync (
            juce::MessageBoxOptions()
                .withIconType (juce::MessageBoxIconType::QuestionIcon)
                .withTitle ("Save the changes to this session?")
                .withMessage ("If you don't save, what you changed since it was last saved is lost.")
                .withButton ("Save", save)
                .withButton ("Don't Save", discard)
                .withButton ("Cancel", cancel)
                .withAssociatedComponent (window.get()),
            [this] (int answer)
            {
                if (answer == discard)
                    quit();
                else if (answer == save)
                    saveThen ([] { quit(); });
            });
    }

private:
    //==========================================================================
    // Audio. The device calls in on its own thread; the Controller is told about
    // the device's rate from the message thread, a moment later.

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override
    {
        deviceRate.store (device->getCurrentSampleRate());
        deviceBlock.store (device->getCurrentBufferSizeSamples());
        deviceChanged.store (true);
    }

    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* output, int numOutputs, int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        controller.process (output, numOutputs, numSamples);
        ++callbacks;
    }

    void timerCallback() override
    {
        if (deviceChanged.exchange (false))
        {
            attempt ([this] { controller.prepare (deviceRate.load(), deviceBlock.load()); });
            sendState();
        }

        finishInstall();
        if (pageReady && ! showedEdits && controller.hasUnsavedChanges())
            sendState();

        if (pageReady && ! window->isMinimised() && (metersDirty || decayTicks > 0 || ticks % 6 == 0))
        {
            // Don't send a message to the web view 30 times a second at rest.
            const auto meters = controller.getMeters();
            auto active = static_cast<bool> (meters["playing"]) || static_cast<float> (meters["master"]) > 0.001f;

            for (const auto& peak : *meters["peaks"].getArray())
                active = active || static_cast<float> (peak) > 0.001f;

            // The meter falls by 1.5 dB per tick over a 66 dB range.
            if (active)
                decayTicks = 45;

            if (decayTicks > 0 || metersDirty)
                emit ("meters", meters);

            if (! active && decayTicks > 0)
                --decayTicks;

            metersDirty = false;
        }

        ++ticks;

        // Web view and editor work can delay a timer callback. Count actual
        // elapsed time so the rebuild check still runs about once a second.
        const auto now = juce::Time::getMillisecondCounter();
        if (now - lastBuildCheck >= 1000)
        {
            lastBuildCheck = now;
            bool changed = false;
            if (controller.havePluginsChangedOnDisk (&changed))
                reloadPlugins();
            else if (changed)
                sendState();
        }
    }

    /** Swaps every plugin for the build that is on disk now. Their states carry
        over, and the editor windows that were open come back where they were. */
    void reloadPlugins()
    {
        std::map<std::pair<int, int>, juce::Point<int>> open;

        for (const auto& [key, pluginWindow] : pluginWindows)
            open[key] = pluginWindow->getPosition();

        if (! attempt ([&] { controller.handle (command ("reloadPlugins")); }))
        {
            sendState();
            return;
        }

        ++reloads;
        controller.handle (command ("refreshPlugins"));

        for (const auto& [key, position] : open)
        {
            attempt ([&]
            {
                showEditor (key.first, key.second);
                pluginWindows[key]->setTopLeftPosition (position);
            });
        }

        if (problem.isEmpty())
            emit ("notice", "Rebuilt plugin loaded. Settings restored.");

        sendState();
    }

    //==========================================================================
    // Talking to the page.

    void emit (const char* event, const juce::var& payload)
    {
        if (pageReady)
            page->emitEventIfBrowserIsVisible (event, payload);
    }

    void sendState()
    {
        metersDirty = true;
        const auto state = controller.getState();
        emit ("state", state);

        showedEdits = static_cast<bool> (state["unsaved"]);
        window->setName ("dawbox: " + state["name"].toString() + (showedEdits ? " (edited)" : ""));

        if (pageReady && problem.isNotEmpty())
            emit ("problem", std::exchange (problem, {}));
    }

    void pageIsReady()
    {
        pageReady = true;
        sendState();

        if (! selfTest)
            return;

        const auto mode = environment ("DAWBOX_SELFTEST");

        if (mode == "editor" || mode == "reload")
            attempt ([this] { showEditor (0, 0); });

        if (mode == "reload")
            juce::Timer::callAfterDelay (1500, [this] { pretendFirstPluginWasRebuilt(); });

        if (mode == "notes")
        {
            notesBefore = countNotes();
            page->evaluateJavascript ("window.dawboxSelfTestAddNote ()");
        }

        juce::Timer::callAfterDelay (mode == "reload" ? 5000 : mode == "editor" ? 2500 : 600, [this] { reportWhatThePageDrew(); });
    }

    /** How many notes there are in the session, in all its clips. */
    int countNotes() const
    {
        const auto state = controller.getState();
        int count = 0;

        for (const auto& track : *state["tracks"].getArray())
            for (const auto& clip : *track["clips"].getArray())
                count += clip["notes"].size();

        return count;
    }

    /** For DAWBOX_SELFTEST=reload. A rebuild shows up as a plugin file with a
        new date, so this gives the first plugin's file one, having moved its
        editor somewhere it can later be checked to have come back to. */
    void pretendFirstPluginWasRebuilt()
    {
        const auto editor = pluginWindows.find ({ 0, 0 });

        if (editor == pluginWindows.end())
            return;

        editor->second->setTopLeftPosition (140, 160);
        editorWasAt = editor->second->getPosition();

        const juce::File bundle (controller.getState()["tracks"][0]["plugins"][0]["path"].toString());

        const auto before = dawbox::buildStampOf (bundle);
        for (const auto& binary : dawbox::binariesOf (bundle))
            binary.setLastModificationTime (binary.getLastModificationTime() + juce::RelativeTime::seconds (3.0));

        if (dawbox::buildStampOf (bundle) == before)
        {
            std::cerr << "[selftest] could not change the scratch plugin timestamp" << std::endl;
            selfTestFailed = true;
        }
    }

    /** Runs something that may fail, and tells the page if it did. */
    template <typename Action>
    bool attempt (Action&& action)
    {
        try
        {
            action();
            return true;
        }
        catch (const std::exception& failure)
        {
            problem = failure.what();
            std::cerr << "dawbox: " << failure.what() << std::endl;
            selfTestFailed = selfTest;
            return false;
        }
    }

    /** Does what the page asks. Most commands go straight to the Controller;
        the ones here are those that need a dialog or a window first. */
    void run (const juce::var& fromPage, bool mayDiscardChanges = false)
    {
        const auto what = fromPage["do"].toString();

        if (what == "reloadPlugins")
        {
            reloadPlugins();
            return;
        }

        // Opening another session, or reloading this one, throws away what
        // hasn't been saved: ask first.
        if ((what == "chooseOpen" || what == "open" || what == "reload" || what == "new") && controller.hasUnsavedChanges() && ! mayDiscardChanges && ! selfTest)
        {
            question = juce::NativeMessageBox::showScopedAsync (
                juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::WarningIcon)
                    .withTitle ("Discard the changes to this session?")
                    .withMessage ("What you changed since it was last saved will be lost.")
                    .withButton ("Discard", 1)
                    .withButton ("Cancel", 0)
                    .withAssociatedComponent (window.get()),
                [this, fromPage] (int answer)
                {
                    if (answer == 1)
                        run (fromPage, true);
                });

            return;
        }

        attempt ([&]
        {
            if (what == "chooseOpen")
                choose ("Open a scenario", "*.json", false, [this] (const juce::File& chosen)
                {
                    run (command ("open", { { "path", chosen.getFullPathName() } }), true);  // already asked
                });
            else if (what == "chooseSaveAs" || (what == "save" && controller.getFile() == juce::File()))
                saveThen ([] {}, true);
            else if (what == "chooseAudio")
            {
                juce::AudioFormatManager formats;
                formats.registerBasicFormats();
                choose ("Add audio", formats.getWildcardForAllFormats(), false, [this] (const juce::File& chosen)
                {
                    run (command ("addTrack", { { "file", chosen.getFullPathName() } }));
                }, true);
            }
            else if (what == "choosePlugin")
                choose ("Choose a plugin", "*.vst3", false, [this, track = fromPage["track"]] (const juce::File& chosen)
                {
                    run (command ("addPlugin", { { "track", track }, { "path", chosen.getFullPathName() } }));
                });
            else if (what == "chooseInstrument")
                choose ("Choose an instrument", "*.vst3", false, [this] (const juce::File& chosen)
                {
                    run (command ("addTrack", { { "plugin", chosen.getFullPathName() } }));
                });
            else if (what == "chooseInstall")
                choose ("Install a private VST3 copy", "*.vst3", false, [this, label = fromPage["label"].toString()] (const juce::File& chosen)
                {
                    attempt ([&] { startInstall (chosen, label); });
                    sendState();
                });
            else if (what == "removeInstalled")
                askToRemove (fromPage["name"].toString(), fromPage["label"].toString());
            else if (what == "openEditor")
                showEditor (fromPage["track"].toString() == "master" ? -1 : static_cast<int> (fromPage["track"]),
                            static_cast<int> (fromPage["slot"]));
            else if (what == "showPluginFolder")
            {
                const auto folder = dawbox::checkedPluginFolder();

                if (! folder.createDirectory() || ! folder.startAsProcess())
                    throw dawbox::Failure ("Cannot open " + folder.getFullPathName());
            }
            else
                controller.handle (fromPage);
        });

        sendState();
    }

    //==========================================================================
    // Validate an install in the CLI so a plugin that crashes on load
    // cannot take an unsaved session down with it.
    void startInstall (const juce::File& source, const juce::String& label)
    {
        if (installing.valid())
            throw dawbox::Failure ("Wait for the current plugin install to finish.");

        auto folder = dawbox::executableFile().getParentDirectory();

       #if JUCE_MAC
        const auto helpers = folder.getSiblingFile ("Helpers");
        folder = helpers.getChildFile ("dawbox").existsAsFile()
                     ? helpers : folder.getParentDirectory().getParentDirectory().getParentDirectory();
       #endif

        if (folder.getFileName() == "app.noindex")
            folder = folder.getParentDirectory();

        const auto tool = folder.getChildFile ("dawbox");
        juce::StringArray args { tool.getFullPathName(), "--json", "install", source.getFullPathName() };

        if (label.isNotEmpty())
            args.addArray ({ "--as", label });

        if (! tool.existsAsFile() || ! installer.start (args, juce::ChildProcess::wantStdOut))
            throw dawbox::Failure ("Cannot start " + tool.getFullPathName());

        installStarted = juce::Time::getMillisecondCounter();
        installing = std::async (std::launch::async, [this] { return installer.readAllProcessOutput(); });
        emit ("notice", "Checking " + source.getFileName());
    }

    void finishInstall()
    {
        if (! installing.valid())
            return;

        if (juce::Time::getMillisecondCounter() - installStarted > 60000)
            installer.kill();

        if (installing.wait_for (std::chrono::seconds (0)) != std::future_status::ready || installer.isRunning())
            return;

        attempt ([this]
        {
            const auto reply = juce::JSON::parse (installing.get());
            if (reply.hasProperty ("error"))
                throw dawbox::Failure (reply["error"].toString());
            if (installer.getExitCode() != 0 || ! reply.hasProperty ("name"))
                throw dawbox::Failure ("Could not verify the plugin. Check the build with dawbox params.");

            controller.handle (command ("refreshPlugins"));
            emit ("notice", "Installed " + reply["name"].toString());
        });

        sendState();
    }

    void askToRemove (const juce::String& name, const juce::String& label)
    {
        for (const auto& copy : dawbox::listInstalledPlugins())
        {
            if (copy.name != name || copy.label != label || ! copy.managed)
                continue;

            const auto id = copy.path.getFileIdentifier();
            question = juce::NativeMessageBox::showScopedAsync (
                juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::WarningIcon)
                    .withTitle ("Remove this installed copy?")
                    .withMessage (copy.path.getFullPathName() + "\n\nSaved scenarios using this build will need it installed again.")
                    .withButton ("Remove", 1)
                    .withButton ("Cancel", 0)
                    .withAssociatedComponent (window.get()),
                [this, copy, id] (int answer)
                {
                    if (answer != 1)
                        return;

                    attempt ([&]
                    {
                        if (id != copy.path.getFileIdentifier())
                            throw dawbox::Failure ("This build changed. Refresh the library and try again.");

                        if (controller.usesPlugin (copy.path))
                            throw dawbox::Failure ("Remove this build from the open scenario first.");

                        dawbox::removePlugin (copy.name, copy.label);
                        controller.handle (command ("refreshPlugins"));
                        emit ("notice", "Removed " + copy.name);
                    });
                    sendState();
                });
            return;
        }

        throw dawbox::Failure ("This build is no longer managed by dawbox. Refresh the library.");
    }

    // Dialogs and windows.

    void choose (const juce::String& title, const juce::String& pattern, bool saving, std::function<void (const juce::File&)> whenChosen,
                 bool multiple = false)
    {
        const auto startIn = controller.getFile() != juce::File() ? controller.getFile().getParentDirectory()
                                                                  : juce::File::getSpecialLocation (juce::File::userHomeDirectory);

        // A VST3 is a folder on Linux. The native file picker navigates
        // into it instead of selecting it, so use JUCE's directory mode.
       #if JUCE_LINUX
        const auto directory = pattern == "*.vst3";
       #else
        constexpr bool directory = false;
       #endif
        chooser = std::make_unique<juce::FileChooser> (title, startIn, pattern, ! directory);

        auto flags = directory ? juce::FileBrowserComponent::canSelectDirectories : juce::FileBrowserComponent::canSelectFiles;
        int mode = saving ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                          : juce::FileBrowserComponent::openMode;

        if (multiple)
            mode |= juce::FileBrowserComponent::canSelectMultipleItems;

        chooser->launchAsync (flags | mode, [use = std::move (whenChosen)] (const juce::FileChooser& finished)
        {
            for (const auto& chosen : finished.getResults())
                use (chosen);
        });
    }

    /** Saves, asking where if the session has no file yet, and carries on only
        once it is saved. */
    void saveThen (std::function<void()> afterwards, bool saveAs = false)
    {
        if (! saveAs && controller.getFile() != juce::File())
        {
            run (command ("save"));

            if (! controller.hasUnsavedChanges())
                afterwards();

            return;
        }

        choose ("Save the scenario", "*.json", true, [this, next = std::move (afterwards)] (const juce::File& chosen)
        {
            const auto target = chosen.withFileExtension ("json");
            const auto save = [this, target, next]
            {
                run (command ("saveAs", { { "path", target.getFullPathName() } }));

                if (! controller.hasUnsavedChanges() && controller.getFile() == target)
                    next();
            };

            // The native picker only confirmed the name as entered.
            if (target == chosen || ! target.exists())
                return save();

            question = juce::NativeMessageBox::showScopedAsync (
                juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::WarningIcon)
                    .withTitle ("Replace " + target.getFileName() + "?")
                    .withMessage (target.getFullPathName() + " already exists.")
                    .withButton ("Replace", 1)
                    .withButton ("Cancel", 0)
                    .withAssociatedComponent (window.get()),
                [save] (int answer) { if (answer == 1) save(); });
        });
    }

    void showEditor (int track, int slot)
    {
        const auto key = std::pair { track, slot };

        if (const auto open = pluginWindows.find (key); open != pluginWindows.end())
        {
            open->second->toFront (true);
            return;
        }

        auto* plugin = controller.getPlugin (track, slot);

        if (plugin == nullptr)
            throw dawbox::Failure ("There is no plugin there to open");

        const auto state = controller.getState();
        const auto& strip = track == -1 ? state["master"] : state["tracks"][track];
        const auto label = strip["plugins"][slot]["label"].toString();
        const auto name = track == -1 ? juce::String ("Master") : strip["name"].toString();
        const auto title = name + " / " + plugin->getName() + (label.isEmpty() ? juce::String() : " [" + label + "]");
        auto& opened = pluginWindows[key];
        opened = std::make_unique<PluginWindow> (*plugin, title, [this, key] { pluginWindows.erase (key); });
        opened->addKeyListener (&spaceBar);
    }

    //==========================================================================
    /** For DAWBOX_SELFTEST: asks the page itself what it has on screen, prints
        the answer, and quits. It is how the real window can be checked with
        nobody looking at it. */
    void reportWhatThePageDrew (int retries = 30)
    {
        // Native integration is asynchronous. Wait for the single command
        // to reach the host on slow desktops, without repeating the edit.
        const auto mode = environment ("DAWBOX_SELFTEST");
        const auto waiting = (mode == "reload" && reloads == 0)
                          || (mode == "notes" && countNotes() == notesBefore);
        if (waiting && ! selfTestFailed && retries > 0)
        {
            juce::Timer::callAfterDelay (400, [this, retries] { reportWhatThePageDrew (retries - 1); });
            return;
        }

        if (auto* device = devices.getCurrentAudioDevice())
            std::cout << "[selftest] audio: " << device->getName() << " at " << device->getCurrentSampleRate() << " Hz, "
                      << device->getCurrentBufferSizeSamples() << " samples a buffer, asked for audio " << callbacks.load()
                      << " times; the session runs at " << controller.getState()["sampleRate"].toString() << " Hz" << std::endl;
        else if (environment ("DAWBOX_SELFTEST") == "audio")
            std::cout << "[selftest] audio: no output device opened. " << problem << std::endl;

        for (const auto& [key, pluginWindow] : pluginWindows)
            std::cout << "[selftest] editor: " << pluginWindow->getName() << ", " << pluginWindow->getContentComponent()->getWidth()
                      << " by " << pluginWindow->getContentComponent()->getHeight() << std::endl;

        // Space as macOS gives it to a plugin's window once the plugin has let it go.
        if (environment ("DAWBOX_SELFTEST") == "editor" && ! pluginWindows.empty())
        {
            const auto isPlayingAfter = [this] (int modifiers)
            {
                pluginWindows.begin()->second->getPeer()->handleKeyPress ({ juce::KeyPress::spaceKey, modifiers, ' ' });
                return static_cast<bool> (controller.getMeters()["playing"]);
            };

            const auto first = isPlayingAfter (0), withShift = isPlayingAfter (juce::ModifierKeys::shiftModifier), second = isPlayingAfter (0);

            std::cout << "[selftest] space in the plugin's window: " << (first ? "plays" : "does not play") << ", "
                      << (withShift ? "" : "does something with Shift too, ") << (second ? "does not stop" : "stops") << std::endl;

            selfTestFailed |= ! first || ! withShift || second;
        }

        if (environment ("DAWBOX_SELFTEST") == "reload")
        {
            const auto editor = pluginWindows.find ({ 0, 0 });
            const auto cameBack = editor != pluginWindows.end() && editor->second->getPosition() == editorWasAt;

            std::cout << "[selftest] reload: switched to the new build " << reloads << " time(s), expected 1; the editor "
                      << (cameBack ? "came back where it was" : "did not come back where it was") << std::endl;

            selfTestFailed |= reloads != 1 || ! cameBack;
        }

        if (environment ("DAWBOX_SELFTEST") == "notes")
        {
            const auto notesNow = countNotes();
            std::cout << "[selftest] notes: " << notesBefore << " before one was added on the page, " << notesNow << " after" << std::endl;
            selfTestFailed |= notesNow != notesBefore + 1;
        }

        if (problem.isNotEmpty())
            std::cout << "[selftest] problem: " << problem << std::endl;

        page->evaluateJavascript ("JSON.stringify (window.dawboxSelfTest ())", [this] (juce::WebBrowserComponent::EvaluationResult result)
        {
            if (const auto* answer = result.getResult())
            {
                std::cout << "[selftest] " << answer->toString() << std::endl;
                setApplicationReturnValue (selfTestFailed ? 1 : 0);
            }
            else
            {
                std::cout << "[selftest] the page could not answer: " << (result.getError() != nullptr ? result.getError()->message : juce::String()) << std::endl;
                setApplicationReturnValue (1);
            }

            quit();
        });
    }

    //==========================================================================
    dawbox::Controller controller;
    bool showedEdits = false;
    juce::AudioDeviceManager devices;

    std::atomic<double> deviceRate { 48000.0 };
    std::atomic<int> deviceBlock { 512 };
    std::atomic<bool> deviceChanged { false };
    std::atomic<int> callbacks { 0 };

    std::unique_ptr<Page> page;
    SpaceBar spaceBar { [this] { run (command ("toggle")); } };
    std::unique_ptr<MainWindow> window;
    std::map<std::pair<int, int>, std::unique_ptr<PluginWindow>> pluginWindows;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::ScopedMessageBox question;

    juce::String problem;  // something that went wrong, waiting to be shown
    juce::uint32 ticks = 0, lastBuildCheck = 0;
    int reloads = 0;  // how many times a rebuilt plugin has been switched to
    bool pageReady = false;
    int decayTicks = 0;
    bool metersDirty = true;
    juce::ChildProcess installer;
    std::future<juce::String> installing;
    juce::uint32 installStarted = 0;

    bool selfTest = false;
    bool selfTestFailed = false;
    juce::Point<int> editorWasAt;
    int notesBefore = 0;
};

} // namespace

START_JUCE_APPLICATION (DawboxApplication)
