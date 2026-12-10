# Mod Organizer 2.5.3 beta 12, Atral Forge Version

This is a fork of [Mod Organizer 2](https://github.com/ModOrganizer2/modorganizer) made for very large modlists. It was built and measured on a Skyrim Special Edition list of about 3,600 mods, 3,500 plugins and 400,000 files, where the official build spends seconds on the UI thread at every refresh, installation and launch. This branch is also used with a Cyberpunk 2077 list.

The fork keeps the behavior and the plugin API of the official build. Most changes make the same work faster. The rest are features and fixes listed below.

## Branches

| Branch | Base | Contents |
|---|---|---|
| `atral-forge-2.5.3` | upstream `master` at `4ba22f0d` (the code of 2.5.3 beta 12) | everything listed in this file |
| `atral-forge-2.5.2` | tag `v2.5.2` (the official 2.5.2 release) | the same changes, and more: right pane tabs (SKSE logs, Updates, Overwrite), author and bug columns, faster mod toggles and installations, lower memory use, more fixes; see the README of that branch |
| `master` | upstream `master` | unchanged |

Most of this branch is ported from the 2.5.2 branch.

## Compatibility

- The fork builds `ModOrganizer.exe` only. It replaces the exe of an official 2.5.3 beta 11 or beta 12 installation and uses the DLLs, Qt runtime and plugins of that build as they are.
- The version resource says 2.5.3 beta 12 with the prerelease flag, as the official beta does, so plugins and the update checks see the official version. The window title, the about dialog, the exe description and the first log line say "Atral Forge Version". The about dialog and the log also give the git revision of the build.
- Nothing changes in uibase or in the plugin API.
- The official usvfs works. Two launch optimizations use functions that the official usvfs does not have (`usvfsVirtualLinkDirectoryListing` and `usvfsVirtualLinkReserve`). MO2 looks them up at run time and, when they are missing, builds the VFS the official way.
- New settings are stored in `ModOrganizer.ini` under `[Settings]`: `install_mod_name` and `window_icon`.

## Benchmark

The full benchmark of 2026-12-10 (official 2.5.2 and usvfs 0.5.6.1 against Atral Forge and usvfs forge.13, on a copy of a 3,929-mod Skyrim list) is in the [README of the 2.5.2 branch](https://github.com/Alaxouche/modorganizer-atral-forge/tree/atral-forge-2.5.2#benchmark). It was run with the 2.5.2 line, which has every change of this branch and more. The main results:

| Step | Official 2.5.2 | Atral Forge 2.5.2 |
|---|---|---|
| Startup: first refresh done | 9.2 s | 3.3 s |
| Forced refresh (F5) | 7.2 s | 1.3 s |
| Launch, VFS built: click to process start | 7.9 s | 3.8 s |
| Launch, nothing changed: click to process start | 6.5 s | 0.27 s |
| List all of `Data` through the VFS | 27.1 s | 4.2 s |
| Whole scenario | 212 s | 90 s |

## Changes

Times are from the 3,600 mod list on the 2.5.2 branch, where these changes were first made and measured.

### Startup and refresh

- **Download folder.** A refresh no longer parses every `.meta` file of the download folder. What a `.meta` file holds is kept, keyed by the write time and size the folder listing already gives. The creation times used to sort by date are kept with it.
- **Mod `meta.ini` files.** A full refresh no longer parses every `meta.ini`. What a file holds is kept for as long as its write time and size stay the same (about 1.5 s saved for 3,900 mods). QSettings stays the only reader of the file.
- **First refresh.** The `.meta` and `meta.ini` files are read on `refresh_thread_count` threads instead of one at a time on the UI thread (3 to 6 s saved).
- **Startup prefetch.** While the Python plugins load, another thread reads the `meta.ini` files, the `.meta` files and the plugins, so the first refresh finds them in its caches and in the system cache.
- **Thread pools.** The pools polled with a 1 ms sleep, which lasts up to 15.6 ms on Windows. They now wait until a thread is freed. A refresh went from about 6.2 s to 1.5 s.
- **Small costs removed from every refresh.** The enabled archives are converted once per refresh instead of once per mod. The mod counter no longer runs the conflict check of every mod. `updateBSAList()` collects the active plugin names once instead of walking every plugin for every archive.

### Plugin list

- **Plugin headers.** A forced refresh no longer opens every plugin. What the headers hold, the blueprint flag and the form and header versions included, is kept for as long as the directory structure shows the same time for the file. ESP::File stays the only parser.
- **Forced refresh.** Each correction of the order read from disk notified the views and every `onPluginMoved` listener. bsplugins sent each move back through `setPriority()`, which made the refresh after a run take seconds. A forced refresh now reports the result once, at the end. The number of moves is logged.
- **Moves.** `setPluginPriority()` and `fixPluginRelationships()` no longer copy every plugin entry to count them, and the moved plugin is looked up in the masters instead of compared with each one.
- **Fewer refreshes.** After a run, the plugin list is not refreshed a second time when the plugin list files still hold what the first refresh saved. Enabling a mod with no plugin or archive at its root no longer refreshes the plugin list.

### Launching a program

- **VFS reuse.** MO2 keeps the mapping the VFS was built from and the write time of every folder in it. When nothing changed, the VFS of the last launch is reused. When only the overwrite folder and the mappings after it gained files, as after a game, only those are linked again. Anything else rebuilds as before; the reason is logged at debug level. The folder times are checked on the refresh threads: 370 ms to 150 ms for 50,000 folders.
- **Folder reading buffers.** Each thread that reads mod folders kept a 1 MiB buffer per level of depth for as long as MO2 runs, about 100 MB for ten threads. The buffers are 64 KiB; a folder that does not fit is read in more calls.
- **VFS from the walk.** The walk that records the folder times also lists the files, and gives these listings to usvfs (`usvfsVirtualLinkDirectoryListing`) instead of letting usvfs read every mod folder again. The walk runs on up to 8 threads. VFS build: 11.7-12.1 s to 7.9-8.3 s.
- **VFS tree size.** usvfs keeps the tree in shared memory that starts at 4 MiB and is doubled, with a full copy of the tree, each time it is full: six times for 400,000 entries. MO2 now sizes it once before linking, from the file counts of the directory structure (`usvfsVirtualLinkReserve`). The log line of the build says whether the tree was sized ahead.

### Several Mod Organizer installations

- **One primary process per folder.** The primary process key and the VFS instance name include a hash of the folder of `ModOrganizer.exe`. Mod Organizers installed in different folders (one per game or modlist) can now run at the same time, and each receives its own `nxm` links. The VFS reuse check only counts Mod Organizers of the same folder.
- **Messages from other processes.** They are received on their own thread. When the UI thread was busy for more than 5 s, an `nxm` link was lost with "failed to receive data from secondary process".

### Features

- **Permanent deletion.** Removing mods or downloads asks whether to use the Recycle Bin (the default) or delete them permanently, which is much faster for large mods. The choice is asked every time. `IModList::removeMod` still uses the Recycle Bin.
- **Proposed mod name.** Settings > General > "Name proposed when installing": the mod page title (the default), the file title, or both. The name of an installed mod that a download updates still wins.
- **Window icon.** Settings > General > Window icon sets an `.ico`, `.png` or `.svg` file as the icon of every Mod Organizer window and its taskbar button, to tell installations apart. The file is copied into the instance folder as `window_icon.<ext>`.
- **LOOT button.** Hidden when the game has no sort mechanism.
- **Undo moves.** Ctrl+Z, or "Undo last move" in the context menu, puts the mods of the last move made in the list (drag and drop, send to, Ctrl+Up/Down) back where they were, up to 50 moves back. Moves made by plugins are not undone; changing profile clears the moves.
- **Pause and resume all.** The download list's context menu has "Pause N Downloads" and "Resume N Paused Downloads", shown when some downloads are running or paused.

### Fixes

- **`msvcp140_atomic_wait.dll`.** The thread pools and the VFS walk wait with `WaitOnAddress` from Windows. With `std::atomic::wait`, MO2 needed a DLL that the official build does not ship, and did not start without it.
- **Long paths.** The `longPathAware` setting of the manifest was declared in a namespace Windows does not read, so long paths were never enabled.

### Fixes from the upstream issue tracker

These bugs are reported on the [MO2 issue tracker](https://github.com/ModOrganizer2/modorganizer/issues) and are not fixed at `4ba22f0d`.

- **Nexus id of hidden mods** (#2414). An update check of a mod hidden or deleted on Nexus no longer sets its id to -1, and a 503 is no longer taken as a sign that the mod is gone.
- **Lists written on a full disk** (#1651). QSaveFile keeps the old modlist, plugin and archive lists, but the failure was silent; it is logged.
- **Mods lost from `modlist.txt`** (#1598, #1945). The internal name of a mod is written, not its display name.
- **Problems check during a plugin refresh** (#1535). The refresh waits up to 3 s for a running diagnose plugin instead of rebuilding the list under it.
- **Installed state lost by a query** (#1452, #1851). Querying Nexus info for an installed download kept it marked installed.
- **Crash when a download is removed during a query** (#1231). The download is looked up again after each dialog and after hashing.
- **Wrong download marked installed** (#1590). Downloads added or removed during an installation shifted the index.
- **Downloads on network paths** (#1653). Opening a download or its meta file works on UNC paths.
- **Redirected downloads** (#2298). A download from an url without a file name takes the name of the url it ended on instead of "unknown".
- **Restore of the plugin list** (#2448). A plugin list save queued behind a refresh no longer writes the old list over the restored files.
- **`onFinishedRun` callbacks** (#2280). They run after the refresh that follows a program, so they see its files.
- **Saves of another profile** (#1681). `startApplication()` with a profile maps the local saves of that profile.
- **Primary category** (#1481). Setting categories on several mods keeps their primary category unless one is picked.
- **Forced libraries** (#1768). The switch of an executable is kept when its list is empty.
- **Data tab sizes** (#1454). Loose files no longer show the size of the archive entry they replace.
- **Moving several plugins** (#1999, #1991). A master moved with its child stays above it, the selection keeps its order, and a plugin stopped by the master rules is logged.
- **Mod names from plugins** (#2336). `createMod()` applies the rules of the create mod dialog; a `/` made a mod that could not be removed.
- **Relative base directory** (#1971). It is relative to the instance folder, not to the working directory.
- **Update after a canceled one** (#2124). The new installer gets another name when the old one is still in use.
- **Tutorial tooltips** (#2160). No more Qt warning for the injected `mouse` parameter.

### Diagnostics

- Plugins that take 100 ms or more to load or initialize are logged, with their name.
- Plugin callbacks that take 100 ms or more are logged, with the plugin name.

### Environment variables

These are for testing and troubleshooting. None is needed in normal use.

| Variable | Effect |
|---|---|
| `MO2_VFS_NO_LISTING` | link the VFS from disk, without the listings of the walk |
| `MO2_VFS_NO_RESERVE` | do not size the VFS tree before linking |
| `MO2_VFS_REUSE_IGNORE_OTHERS` | ignore other Mod Organizers in the VFS reuse check (for test copies with their own VFS name) |
| `MO2_VERIFY_VFS_REUSE=1` | build a new tree at each reuse and compare it with the reused one |
| `MO2_VERIFY_VFS_LISTING=1` | link everything from disk again and compare the trees |
| `MO2_VERIFY_META_CACHE` | compare the cached `.meta`, `meta.ini` and plugin header data with a fresh parse |

## Credits

Mod Organizer 2 is the work of its authors and contributors; see the upstream README below. This fork is under the same license (GPL-3.0).

The permanent deletion, proposed install name and hidden LOOT button take ideas from the ModdingLinked and Senjay forks of MO2. They were written again for this fork, and no code was copied.

Code taken from other forks and pull requests, under the same license:

- [ModOrganizer2/modorganizer#2450](https://github.com/ModOrganizer2/modorganizer/pull/2450): disabled locked plugins are not placed;
- [#2444](https://github.com/ModOrganizer2/modorganizer/pull/2444): plugin author and description decoded as UTF-8, with windows-1252 as the fallback;
- [#2288](https://github.com/ModOrganizer2/modorganizer/pull/2288): the file list of a mod pointed to destroyed objects (fixed here without the leak of the pull request);
- [#2406](https://github.com/ModOrganizer2/modorganizer/pull/2406): pending download rows guarded, downloads folder watcher debounced;
- [#2454](https://github.com/ModOrganizer2/modorganizer/pull/2454): counters that overflowed, plugin rows removed in the mod info dialog, file tree renames and deletions;
- [#2417](https://github.com/ModOrganizer2/modorganizer/pull/2417), in part: settings and icons cached for painting, cheaper conflict checks, plugin stems computed once per mod;
- the daescha fork: one change notification for a selection of mods;
- the iarna fork: size and date of symbolic links in the downloads folder;
- the mo2-modern fork: one timer for game feature updates.

## Building

Build it as upstream Mod Organizer at `4ba22f0d`, with [mob](https://github.com/modorganizer2/mob) and the dependencies of that commit.

---

The upstream README follows.

## Mod Organizer

Mod Organizer (MO) is a tool for managing mod collections of arbitrary size. It is specifically designed for people who like to experiment with mods and thus need an easy and reliable way to install and uninstall them.
Mod Organizer 2 is a mod manager created by Tannin to support 64-bit games like Skyrim Special Edition and Fallout 4 in addition to all the 32-bit games MO1 already supported.

Tannin discontinued the project when he was hired by the Nexus team to develop their new Vortex mod manager.
MO2 was not completed and was left with many issues. LePresidente managed to fix it to a usable state by himself after SkyrimSE came out, adding support for it, and releasing v2.0.8.
The project took up speed again after a few more coders showed up in late 2017, and a lot of progress has been made.

### Help Wanted!
Mod Organizer 2 is an open project in the hands of the community, there are problems that need to be solved and things that could be added. MO2 really needs developers and if you have the programming skills and some free time you can really improve the experience of the modding community.

To have more information, please join the open MO2 Development Discord server: [Mod Organizer 2](https://discord.gg/ewUVAqyrQX)
If you want to help translate MO2 to your language you should join the Discord server too and head to the #translation channel.
To setup a development environment on your machine, there is the [mob project](https://github.com/modorganizer2/mob) that handles that.
If you want to submit your code changes, please use a good formatting style like the default one in Visual Studio.

Through the work of a few people of the community MO2 has come quite far, now it needs some more of those people to go further.

### Reporting Issues:
Issues should be reported to the GitHub page or on the open Discord server: [Mod Organizer 2](https://discord.gg/ewUVAqyrQX). Here is also where dev builds are tested, bugs are reported and investigated, suggestions are discussed and a lot more.

Credits to Tannin, LePresidente, Silarn, erasmux, AL12, LostDragonist, AnyOldName3, isa, Holt59, Project579, przester, Qudix, RJ, Jonathan Feenstra and many others for the development.

### Download Location

* on [GitHub.com](https://github.com/Modorganizer2/modorganizer/releases)
* on [NexusMods.com](https://www.nexusmods.com/site/mods/6)

### Old Download Location

* [TanninOne/modorganizer/releases](https://github.com/TanninOne/modorganizer/releases)

### Building

Please refer to [Modorganizer2/mob](https://github.com/modorganizer2/mob) for build instructions.

### Other Repositories

MO2 consists of multiple repositories on GitHub. The mob project will download them automatically as required. They should however also be buildable individually.
Here is a complete list:

* https://github.com/LePresidente/cpython-1
* https://github.com/ModOrganizer2/cmake_common
* https://github.com/ModOrganizer2/githubpp
* https://github.com/ModOrganizer2/modorganizer
* https://github.com/ModOrganizer2/modorganizer-archive
* https://github.com/ModOrganizer2/modorganizer-basic_games
* https://github.com/ModOrganizer2/modorganizer-bsatk
* https://github.com/ModOrganizer2/modorganizer-bsa_extractor
* https://github.com/ModOrganizer2/modorganizer-check_fnis
* https://github.com/ModOrganizer2/modorganizer-diagnose_basic
* https://github.com/ModOrganizer2/modorganizer-esptk
* https://github.com/ModOrganizer2/modorganizer-fnistool
* https://github.com/ModOrganizer2/modorganizer-helper
* https://github.com/ModOrganizer2/modorganizer-game_enderal
* https://github.com/ModOrganizer2/modorganizer-game_fallout3
* https://github.com/ModOrganizer2/modorganizer-game_fallout4
* https://github.com/ModOrganizer2/modorganizer-game_fallout4vr
* https://github.com/ModOrganizer2/modorganizer-game_falloutnv
* https://github.com/ModOrganizer2/modorganizer-game_features
* https://github.com/ModOrganizer2/modorganizer-game_gamebryo
* https://github.com/ModOrganizer2/modorganizer-game_morrowind
* https://github.com/ModOrganizer2/modorganizer-game_oblivion
* https://github.com/ModOrganizer2/modorganizer-game_skyrim
* https://github.com/ModOrganizer2/modorganizer-game_skyrimSE
* https://github.com/ModOrganizer2/modorganizer-game_skyrimVR
* https://github.com/ModOrganizer2/modorganizer-game_starfield
* https://github.com/ModOrganizer2/modorganizer-game_ttw
* https://github.com/ModOrganizer2/modorganizer-installer_bain
* https://github.com/ModOrganizer2/modorganizer-installer_wizard
* https://github.com/ModOrganizer2/modorganizer-installer_bundle
* https://github.com/ModOrganizer2/modorganizer-installer_fomod
* https://github.com/ModOrganizer2/modorganizer-installer_fomod_csharp
* https://github.com/ModOrganizer2/modorganizer-installer_manual
* https://github.com/ModOrganizer2/modorganizer-installer_ncc
* https://github.com/ModOrganizer2/modorganizer-installer_omod
* https://github.com/ModOrganizer2/modorganizer-installer_quick
* https://github.com/ModOrganizer2/modorganizer-lootcli
* https://github.com/ModOrganizer2/modorganizer-NCC
* https://github.com/ModOrganizer2/modorganizer-nxmhandler
* https://github.com/ModOrganizer2/modorganizer-plugin_python
* https://github.com/ModOrganizer2/modorganizer-preview_base
* https://github.com/ModOrganizer2/modorganizer-preview_dds
* https://github.com/ModOrganizer2/modorganizer-form43_checker
* https://github.com/ModOrganizer2/modorganizer-script_extender_plugin_checker
* https://github.com/ModOrganizer2/modorganizer-tool_configurator
* https://github.com/ModOrganizer2/modorganizer-tool_inibakery
* https://github.com/ModOrganizer2/modorganizer-uibase
* https://github.com/ModOrganizer2/usvfs

#### Unused Repositories
* https://github.com/ModOrganizer2/modorganizer-hookdll
* https://github.com/TanninOne/modorganizer-tool_nmmimport
