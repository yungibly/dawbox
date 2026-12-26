#include "PluginFolder.h"

#include "PluginLoader.h"
#include "PrivateFolder.h"

// JUCE's VST3 host already includes Steinberg's parser. A module manifest
// allows trailing commas, which a regular JSON reader would reject.
#include <juce_audio_processors_headless/format_types/VST3_SDK/public.sdk/source/vst/moduleinfo/moduleinfoparser.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <sys/xattr.h>
#include <unistd.h>

namespace dawbox
{

namespace
{

// JUCE treats a leading ~ as an absolute path. Keep names and labels to a
// single visible path component, and never mistake a plugin for a label.
bool validName (const juce::String& text)
{
    return text.isNotEmpty() && text == text.trim() && ! text.startsWithChar ('.')
           && ! juce::File::isAbsolutePath (text) && ! text.containsAnyOf ("/\\:\r\n\t");
}

bool validLabel (const juce::String& label)
{
    return validName (label) && ! label.endsWithIgnoreCase (".vst3");
}

juce::File canonical (const juce::File& file)
{
    std::error_code error;
    const auto path = std::filesystem::weakly_canonical (file.getFullPathName().toStdString(), error);
    if (error)
        throw Failure ("Can't resolve " + file.getFullPathName() + ": " + error.message());
    return juce::File (path.string());
}

// Keep the receipt on the directory itself, outside the signed contents. It
// travels with a rename, but a copy has a different file ID. No index to sync
// and no stale receipt when someone moves or replaces a bundle in Finder.
constexpr auto receipt = "user.dev.dawbox.install";

bool isManaged (const juce::File& bundle)
{
    juce::uint64 id = 0;
   #if JUCE_LINUX
    const auto size = ::lgetxattr (bundle.getFullPathName().toRawUTF8(), receipt, &id, sizeof (id));
   #else
    const auto size = ::getxattr (bundle.getFullPathName().toRawUTF8(), receipt, &id, sizeof (id), 0, XATTR_NOFOLLOW);
   #endif
    return size == sizeof (id) && id != 0 && id == bundle.getFileIdentifier();
}

void markManaged (const juce::File& bundle)
{
    const auto id = bundle.getFileIdentifier();
   #if JUCE_LINUX
    const auto result = ::lsetxattr (bundle.getFullPathName().toRawUTF8(), receipt, &id, sizeof (id), 0);
   #else
    const auto result = ::setxattr (bundle.getFullPathName().toRawUTF8(), receipt, &id, sizeof (id), 0, XATTR_NOFOLLOW);
   #endif
    if (result != 0 || id == 0)
        throw Failure ("Can't mark the installed copy. Choose a writable plugin folder with extended attributes.");
}

void requireManaged (const juce::File& bundle)
{
    if (bundle.isSymbolicLink() || ! bundle.isDirectory() || ! isManaged (bundle))
        throw Failure ("This copy isn't managed by dawbox. Move it aside before installing a new build: "
                       + bundle.getFullPathName());
}

// Work beside the target so the rename stays on the same file system. A
// separate directory lets us keep the .vst3 name its binary expects.
juce::File stagingFolder (const juce::File& parent)
{
    auto pattern = parent.getChildFile (".dawbox-XXXXXX").getFullPathName().toStdString();
    if (const auto path = ::mkdtemp (pattern.data()))
        return juce::File (juce::String::fromUTF8 (path));

    throw Failure ("Can't stage a build in " + parent.getFullPathName());
}

void publish (const juce::File& staged, const juce::File& destination)
{
    const auto replace = destination.exists();
    if (replace)
        requireManaged (destination);

    // Swap the whole directory in one operation. Readers see the old or the
    // new build, even while it is being replaced. The old copy is now staged.
    const auto* source = staged.getFullPathName().toRawUTF8();
    const auto* target = destination.getFullPathName().toRawUTF8();

   #if JUCE_LINUX
    const auto result = ::renameat2 (AT_FDCWD, source, AT_FDCWD, target, replace ? RENAME_EXCHANGE : RENAME_NOREPLACE);
   #else
    const auto result = ::renamex_np (source, target, replace ? RENAME_SWAP : RENAME_EXCL);
   #endif
    if (result != 0)
        throw Failure ("Can't install the plugin at " + destination.getFullPathName() + ": "
                       + juce::String::fromUTF8 (std::strerror (errno)));
}

} // namespace

juce::File pluginFolder()
{
    if (const auto chosen = juce::SystemStats::getEnvironmentVariable ("DAWBOX_PLUGINS", {}); chosen.isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile (chosen);

    return defaultPluginFolder();
}

juce::File checkedPluginFolder()
{
    const auto folder = pluginFolder();
    const auto home = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
   #if JUCE_LINUX
    const juce::File reserved[] { home.getChildFile (".vst3"), juce::File ("/usr/lib/vst3"),
                                  juce::File ("/usr/local/lib/vst3") };
   #else
    const juce::File reserved[] { home.getChildFile ("Library/Audio/Plug-Ins"), juce::File ("/Library/Audio/Plug-Ins") };
   #endif

    // Parent links (e.g. Homebrew's opt path) are fine. Keep the original
    // path for saved scenarios. A system folder may itself be a link,
    // for example to a plugin collection on another drive.
    const auto absolute = canonical (folder);
    for (const auto& location : reserved)
    {
        const auto path = canonical (location);
        if (absolute == path || absolute.isAChildOf (path) || path.isAChildOf (absolute))
            throw Failure ("Choose a private folder outside the system plugin folders: " + folder.getFullPathName());
    }

    if (folder.isSymbolicLink() || (folder.exists() && ! folder.isDirectory()))
        throw Failure ("Expected a private folder, not a link or file: " + folder.getFullPathName());

    return folder;
}

InstalledPlugin inspectInstalledPlugin (const juce::File& bundle, const juce::String& label)
{
    InstalledPlugin plugin;
    plugin.name = bundle.getFileNameWithoutExtension();
    plugin.label = label;
    plugin.path = bundle;
    plugin.build = buildStampOf (bundle);
    plugin.managed = isManaged (bundle);

    const auto contents = bundle.getChildFile ("Contents");
    auto manifest = contents.getChildFile ("Resources/moduleinfo.json");
    if (! manifest.existsAsFile())
        manifest = contents.getChildFile ("moduleinfo.json");

    if (manifest.existsAsFile() && ! manifest.isSymbolicLink())
    {
        const auto json = manifest.loadFileAsString().toStdString();

        if (const auto info = Steinberg::ModuleInfoLib::parseJson (json, nullptr))
            for (const auto& type : info->classes)
                if (type.category == "Audio Module Class")
                {
                    // loadPlugin opens the first audio class in a bundle.
                    const auto& kinds = type.subCategories;
                    plugin.mayBeInstrument = std::find (kinds.begin(), kinds.end(), "Instrument") != kinds.end();
                    plugin.kind = plugin.mayBeInstrument ? "instrument" : "effect";
                    plugin.version = type.version.empty() ? info->version : type.version;
                    break;
                }
    }

    return plugin;
}

juce::var describeInstalledPlugin (const InstalledPlugin& plugin)
{
    auto* entry = new juce::DynamicObject();
    entry->setProperty ("name", plugin.name);
    entry->setProperty ("label", plugin.label);
    entry->setProperty ("path", plugin.path.getFullPathName());
    entry->setProperty ("mayBeInstrument", plugin.mayBeInstrument);
    entry->setProperty ("kind", plugin.kind);
    entry->setProperty ("version", plugin.version);
    entry->setProperty ("build", plugin.build);
    entry->setProperty ("status", plugin.build.isEmpty() ? "missingBinary" : "present");
    entry->setProperty ("managed", plugin.managed);
    return entry;
}

std::vector<InstalledPlugin> listInstalledPlugins()
{
    const auto folder = checkedPluginFolder();
    std::vector<InstalledPlugin> plugins;

    // Only the root and its labels. Never recurse through a .vst3, follow
    // a label link, or offer an unfinished install to the window.
    const auto add = [&] (const juce::File& bundle, const juce::String& label)
    {
        if (validName (bundle.getFileNameWithoutExtension()) && ! bundle.isSymbolicLink())
            plugins.push_back (inspectInstalledPlugin (bundle, label));
    };

    for (const auto& child : folder.findChildFiles (juce::File::findDirectories, false))
    {
        if (child.hasFileExtension ("vst3"))
            add (child, {});
        else if (const auto label = child.getFileName(); validLabel (label) && ! child.isSymbolicLink())
            for (const auto& bundle : child.findChildFiles (juce::File::findDirectories, false, "*.vst3"))
                add (bundle, label);
    }

    std::sort (plugins.begin(), plugins.end(), [] (const InstalledPlugin& a, const InstalledPlugin& b)
    {
        if (const auto byName = a.name.compareIgnoreCase (b.name); byName != 0)
            return byName < 0;
        if (const auto byLabel = a.label.compareIgnoreCase (b.label); byLabel != 0)
            return byLabel < 0;
        return a.path < b.path;
    });

    return plugins;
}

juce::File installPlugin (const juce::File& bundle, const juce::String& label, CheckBuild check)
{
    if (! bundle.hasFileExtension ("vst3") || ! validName (bundle.getFileNameWithoutExtension()))
        throw Failure ("Expected a named .vst3 bundle: " + bundle.getFullPathName());

    if (! bundle.isDirectory())
        throw Failure ("No plugin at: " + bundle.getFullPathName());

    if (label.isNotEmpty() && ! validLabel (label))
        throw Failure ("Use one plain folder name as a label: \"" + label + "\"");

    const auto root = checkedPluginFolder();
    const auto folder = label.isEmpty() ? root : root.getChildFile (label);
    const auto destination = folder.getChildFile (bundle.getFileName());

    if (folder.isSymbolicLink() || destination.isSymbolicLink())
        throw Failure ("Can't install through a symbolic link: " + destination.getFullPathName());

    const auto source = canonical (bundle);
    const auto target = canonical (destination);
    if (source == target || source.isAChildOf (target) || target.isAChildOf (source))
        throw Failure ("The source and installed copy overlap: " + bundle.getFullPathName());

    if (destination.exists())
        requireManaged (destination);

    if (const auto created = root.createDirectory(); created.failed())
        throw Failure ("Can't create " + root.getFullPathName() + ": " + created.getErrorMessage());

    const juce::TemporaryFile scratch (destination, stagingFolder (root));
    const auto staged = scratch.getFile().getChildFile (bundle.getFileName());
    copyBundle (bundle, staged);

    try
    {
        if (check != nullptr)
            check (staged);
        else
            loadPlugin (staged, 48000.0, 512);
    }
    catch (const Failure& error)
    {
        throw Failure (juce::String::fromUTF8 (error.what()).replace (staged.getFullPathName(), bundle.getFullPathName()));
    }

    markManaged (staged);
    if (folder.isSymbolicLink() || ! folder.createDirectory())
        throw Failure ("Can't create the label folder " + folder.getFullPathName());

    publish (staged, destination);
    return destination;
}

juce::File removePlugin (const juce::String& name, const juce::String& label)
{
    for (const auto& plugin : listInstalledPlugins())
    {
        if (plugin.name != name || plugin.label != label)
            continue;

        requireManaged (plugin.path);
        const auto folder = plugin.path.getParentDirectory();
        const juce::TemporaryFile scratch (plugin.path, stagingFolder (folder));
        if (! plugin.path.moveFileTo (scratch.getFile().getChildFile (plugin.path.getFileName()))
            || ! scratch.deleteTemporaryFile())
            throw Failure ("Can't remove the installed copy at " + plugin.path.getFullPathName());

        if (label.isNotEmpty())
            folder.deleteFile();  // only succeeds for an empty label

        return plugin.path;
    }

    throw Failure ("No such installed build. Use the exact name and label from 'dawbox plugins'.");
}

} // namespace dawbox
