# Mod Organizer 2.5.2, Atral Forge Version

This is a fork of [Mod Organizer 2](https://github.com/ModOrganizer2/modorganizer) made for very large modlists. It was built and measured on a Skyrim Special Edition list of about 3,600 mods, 3,500 plugins and 400,000 files, where the official build spends seconds on the UI thread at every refresh, toggle, installation and launch.

The fork keeps the behavior and the plugin API of the official release. Most changes make the same work faster. The rest are features and fixes listed below.

## Branches

| Branch | Base | Contents |
|---|---|---|
| `atral-forge-2.5.2` | tag `v2.5.2` (the official 2.5.2 release) | everything listed in this file |
| `atral-forge-2.5.3` | upstream `master` at `4ba22f0d` (the code of 2.5.3 beta 12) | the performance work, the multi-instance changes, the deletion and install name options and the window icon; see the README of that branch |
| `master` | upstream `master` | unchanged |

## Compatibility

- The fork builds `ModOrganizer.exe` only. It replaces the exe of an official 2.5.2 installation and uses the DLLs, Qt runtime and plugins of that release as they are.
- The version numbers stay 2.5.2, so plugins and the Nexus update checks see the official version. The window title, the about dialog, the exe description and the first log line say "Atral Forge Version". The about dialog and the log also give the git revision of the build.
- Nothing changes in uibase or in the plugin API.
- The official usvfs works. Two launch optimizations use functions that the official usvfs does not have (`usvfsVirtualLinkDirectoryListing` and `usvfsVirtualLinkReserve`). MO2 looks them up at run time and, when they are missing, builds the VFS the official way.
- New settings are stored in `ModOrganizer.ini` under `[Settings]`. New mod data is stored in the mod's `meta.ini`. Both are listed at the end of the changes.

## Benchmark

Measured on 2026-12-10, official Mod Organizer 2.5.2 with its usvfs 0.5.6.1 against this build with usvfs 0.5.7.2-atral-forge.13 (branch `usvfs-atral-forge`).

**Setup.** A throwaway copy of a Skyrim Special Edition list: 3,929 mods (3,649 enabled), 414,652 files, 3,855 plugins. The copy has every folder and file name of the mods, overwrite, downloads and game folder, the real `meta.ini` and `.meta` files, and the first 256 KB of every plugin; the other files are empty. Both builds ran with the same official 2.5.2 DLLs, plugins and settings, minimized, on the same PC, with nothing else running. Each run follows the same scenario, driven by a Python plugin: startup, five forced refreshes, three launches of a test program through the VFS (the first one probes the whole `Data` folder; a file is added to a mod between the second and the third), then a mod enabled and disabled. Five repetitions of each configuration in a rotated order, after a warm-up run. The crossed configurations (official exe with the new usvfs, and the reverse) show which part each gain comes from.

Median of the five runs, with the range in parentheses.

| Step | Official 2.5.2 | Atral Forge | Gain |
|---|---|---|---|
| Startup: plugins loaded | 1.0 s (0.9-1.2) | 1.2 s (0.8-1.4) | 13 % slower |
| Startup: window ready | 8.9 s (7.9-10.9) | 5.2 s (3.8-6.6) | 1.7x |
| Startup: first refresh done | 9.2 s (8.0-10.5) | 3.3 s (2.4-5.8) | 2.8x |
| Forced refresh (F5), all 25 | 7.2 s (2.4-7.6) | 1.3 s (1.0-1.6) | 5.4x |
| Enable a mod, until the refresh is done | 2.3 s (one run) | 20 ms (16-23) | 115x |
| Disable that mod | 1.2 s (one run) | 5 ms (5-6) | 240x |
| Launch 1 (VFS built), click to process start | 7.9 s (7.0-10.2) | 3.8 s (3.8-4.2) | 2.1x |
| Launch 2 (nothing changed), click to process start | 6.5 s (6.4-6.9) | 0.27 s (0.23-0.47) | 24x |
| Launch 3 (a mod gained a file), click to process start | 7.0 s (6.4-8.7) | 4.6 s (4.4-5.1) | 1.5x |
| Launch 1, until the probe of `Data` ends | 110 s (102-169) | 52 s (42-62) | 2.1x |
| Launch 2 + the refresh after it | 14.3 s (9.7-14.6) | 2.3 s (2.0-2.4) | 6.1x |
| Whole scenario | 212 s (194-276) | 90 s (74-98) | 2.4x |
| Peak private memory of MO2 | 1,137 MB | 917 MB | -19 % |
| Peak working set of MO2 | 1,411 MB | 1,096 MB | -22 % |
| CPU time of MO2 | 111 s | 96 s | -13 % |

What the test program measured inside the VFS (first launch):

| Step | Official usvfs 0.5.6.1 | usvfs Atral Forge | No VFS (merged folder of hard links) |
|---|---|---|---|
| List all of `Data`, recursively | 27.1 s | 4.2 s | 1.4 s |
| List the root of `Data`, 10 times | 3,287 ms | 40 ms | 13 ms |
| Search `*_DISTR.ini`, 10 times | 302 ms | 12 ms | 9 ms |
| List `SKSE\Plugins`, 10 times | 693 ms | 11 ms | 2 ms |
| Attributes of every file | 18.6 s | 11.9 s | 3.2 s |
| As many missing files tested | 11.7 s | 2.3 s | 1.9 s |
| Open and close every file | 26.5 s | 18.6 s | 12.6 s |
| Attributes + open, 1 thread | 5.1 s | 3.6 s | 2.2 s |
| Same, 4 threads | 3.0 s | 1.1 s | 0.7 s |
| Same, 8 threads | 2.9 s | 0.8 s | 0.6 s |

**Where the gains come from.** With the official exe and the new usvfs, refreshes and toggles stay those of the official build, the start of a launch is slower (first launch 10.5 s against 7.9 s, unchanged relaunch 7.8 s against 6.5 s), and file access inside the VFS gets the new usvfs speed. With this exe and the official usvfs, refreshes and toggles get the new speed and file access stays official. The reuse of an unchanged VFS works with either usvfs (0.31 s to the process start with the official usvfs). Building the VFS from the walk's listings and sizing its tree need the new usvfs: the VFS build takes 7.9 s with the official usvfs and 3.7 s with the new one.

**Same result.** After the last step, every configuration has the same mods, priorities, enabled states and plugins (load order, flags, masters) as the official build. The only difference is wanted: 38 mods whose only folder is a framework configuration folder (`BaseObjectSwapper`, `KeywordItemDistributor`, see `extra_data_folders`) are reported as valid instead of "no valid game data".

**Stability.** The official 2.5.2 exe crashed 7 times in 11 runs of the scenario, always after the third launch, with a heap corruption (`0xc0000374` in `ntdll.dll`); the toggle times of the official build come from the one run that reached that step. The Atral Forge exe did not crash.

**In the game.** The game and its SKSE plugins make the calls of the second table. As an example, the work Open Animation Replacer does at game start (walk its folders, list 26,219 `.hkx` files, read and hash 996 MB), run through the VFS on the real files of the list, takes 25.5 s with the official usvfs and 5.2 s with the new one (median of 3). The [README of the `usvfs-atral-forge` branch](https://github.com/Alaxouche/modorganizer-atral-forge/tree/usvfs-atral-forge#measured) has these runs and the answers that differ: the official 0.5.6.1 missed 1,312 files in a second listing of `Data`, and gave the path in the mod folder to `GetFinalPathNameByHandle` instead of the virtual path.

**Limits.** The numbers come from one PC and one list. A full game launch was not timed. Peak handles are higher with this build (3,289 against 2,527). One official run had two forced refreshes of 2.4-2.7 s instead of about 7 s; the others did not.

## Changes

Times are from the 3,600 mod list unless stated otherwise.

### Startup and refresh

- **Download folder.** A refresh no longer parses every `.meta` file of the download folder. What a `.meta` file holds is kept, keyed by the write time and size the folder listing already gives (about 1 s saved for 4,700 downloads). With hidden downloads shown, the parsed versions and creation times are kept too.
- **Mod `meta.ini` files.** A full refresh no longer parses every `meta.ini`. What a file holds is kept for as long as its write time and size stay the same (about 1.5 s saved for 3,900 mods). QSettings stays the only reader of the file.
- **Plugin headers.** A forced refresh no longer opens every plugin. What the headers hold is kept for as long as the directory structure shows the same time for the file. This took 5.5 s for 3,500 plugins after a while of inactivity. ESP::File stays the only parser.
- **First refresh.** The `.meta` and `meta.ini` files are read on `refresh_thread_count` threads instead of one at a time on the UI thread (3 to 6 s saved).
- **Startup prefetch.** While the Python plugins load, another thread reads the `meta.ini` files, the `.meta` files and the plugins, so the first refresh finds them in its caches and in the system cache.
- **Thread pools.** The pools polled with a 1 ms sleep, which lasts up to 15.6 ms on Windows. They now wait until a thread is freed. A refresh went from about 6.2 s to 1.5 s.
- **Small costs removed from every refresh.** The enabled archives are converted once per refresh instead of once per mod. The mod counter no longer runs the conflict check of every mod. `updateBSAList()` collects the active plugin names once instead of walking every plugin for every archive.
- **Expanded separators.** Restoring them laid the mod list out once per separator: 6 to 8 s on the UI thread after the window was shown, with 133 separators. It is now laid out once. The same applies when the filter changes.
- **Less work on the UI thread.** The check for another running Mod Organizer runs on a pool thread instead of every 2 s on the UI thread. Mod list marker colors and scroll bar marks are cached until the model or the view changes. Whether a mod is empty is cached until its folder changes.

### Plugin list

- **Forced refresh.** Each correction of the order read from disk rebuilt the plugin indexes and notified the views and every `onPluginMoved` listener. bsplugins sent each move back through `setPriority()`, which froze the UI for 7 to 25 s after a game. A forced refresh now reports the result once, at the end. The number of moves is logged.
- **Moves.** `setPluginPriority()` no longer copies every plugin entry to count them, and looks the moved plugin up in the masters instead of comparing it with each one.
- **Name lookups.** The game plugins sort the list by calling `priority(name)` in their comparator, about 90,000 lookups per file written. An index of the exact names answers them first. Writing the plugin lists after a toggle went from 140 ms to 29 ms.
- **Fewer refreshes.** After a run, the plugin list is not refreshed a second time when the plugin list files still hold what the first refresh saved. Enabling a mod with no plugin or archive at its root no longer refreshes the plugin list.
- **Toggling a mod.** Only what the toggle changes is redone. A mod with no plugin, archive or plugin `.ini` at its root does not rebuild the plugin and archive lists. Only the files of the toggled mods are sorted again. Plugins are activated once, after the origins are sorted. A mod without plugins: 290-390 ms to 25-70 ms. A mod with an ESP: 660-810 ms to 290-360 ms.

### Launching a program

- **VFS reuse.** MO2 keeps the mapping the VFS was built from and the write time of every folder in it. When nothing changed, the VFS of the last launch is reused. When only the overwrite folder and the mappings after it gained files, as after a game, only those are linked again. Anything else rebuilds as before. The log says why a launch rebuilds. The folder times are checked on the refresh threads: 370 ms to 150 ms for 50,000 folders.
- **VFS from the walk.** The walk that records the folder times also lists the files, and gives these listings to usvfs (`usvfsVirtualLinkDirectoryListing`) instead of letting usvfs read every mod folder again. The walk runs on up to 8 threads. VFS build: 11.7-12.1 s to 7.9-8.3 s.
- **VFS tree size.** usvfs keeps the tree in shared memory that starts at 4 MiB and is doubled, with a full copy of the tree, each time it is full: six times for 400,000 entries. MO2 now sizes it once before linking, from the file counts of the directory structure (`usvfsVirtualLinkReserve`). VFS build: 5.4-5.9 s to 3.6-3.9 s on the benchmark copy.
- **INI tweaks.** `initweaks.ini` is rebuilt at every launch, and each mod's `meta.ini` was parsed again for its tweaks (2 to 5 s per launch). The tweaks now come from the `meta.ini` cache.
- **Responsiveness.** The window keeps processing events every 50 ms while the VFS is linked, instead of every 10 mappings.

### Installing and removing mods

- **Refresh after an installation.** Only the installed mod, new folders, foreign mods and overwrite are read again, instead of every mod (1.8-2.9 s on the UI thread).
- **Replacing a mod.** The old folder is moved at once into `mo2-deleting`, next to the mods folder, and deleted on another thread. A large mod took 3.7 s on the UI thread.
- **Silent extraction.** It runs on a pool thread while the window keeps painting. Before, `QFuture::waitForFinished` ran it on the UI thread (11 s for one installer).
- **`meta.ini` writes.** Plugin settings, Nexus dates and file status no longer write `meta.ini` at once (each write syncs the file to disk). The mod is marked changed and the periodic save writes it within 5 s.

### Memory

- **Directory structure.** Archive names are stored once per archive instead of once per file. File entries share a pool of 64 mutexes instead of one each. The file lookup of a directory refers to the names its map holds instead of a second copy. About 80 MB less private memory (800 MB to 720 MB). The virtual tree is unchanged.
- **Folder reading buffers.** Each thread that reads mod folders kept a 1 MiB buffer per level of depth for as long as MO2 runs, about 100 MB for ten threads. The buffers are 64 KiB; a folder that does not fit is read in more calls. The live heap after a refresh of a 310,000-file setup goes from about 490-550 MB to 380-390 MB.

### Several Mod Organizer installations

- **One primary process per folder.** The primary process key and the VFS instance name include a hash of the folder of `ModOrganizer.exe`. Mod Organizers installed in different folders (one per game or modlist) can now run at the same time, and each receives its own `nxm` links. The VFS reuse check only counts Mod Organizers of the same folder.
- **Messages from other processes.** They are received on their own thread. When the UI thread was busy for more than 5 s, an `nxm` link was lost with "failed to receive data from secondary process".

### Mod list

- **Author column.** A sortable column with the Nexus author, or the uploader when there is none. The filter searches it when it is shown. The data comes from the public Nexus GraphQL API (no API key, no quota used), once per session and after each installation. Settings > Nexus turns the queries off. The context menu shows the mods of an author, opens the uploader's profile and asks Nexus again.
- **Bugs column.** The count of open bug reports of each mod, read from the Nexus pages in a hidden browser page. It is checked on request for the selected mods, or in the background when turned on. A dash means bug reports are disabled or private.
- **Bug reports link.** "Open Bug Reports on Nexus" next to "Visit on Nexus".
- **Removing mods.** Delete, or Remove in the context menu, sends the mods to the Recycle Bin without a confirmation. Holding Shift deletes them permanently, as in the Windows Explorer.
- **Undo moves.** Ctrl+Z, or "Undo last move" in the context menu, puts the mods of the last move made in the list (drag and drop, send to, Ctrl+Up/Down) back where they were, up to 50 moves back. Moves made by plugins are not undone; changing profile clears the moves.

### Downloads

- **Permanent deletion.** Removing downloads asks whether to use the Recycle Bin (the default) or delete them permanently, which is much faster for large files.
- **Several downloads at once.** With several downloads selected, the context menu deletes, hides, un-hides or installs all of them, in one shell operation and one refresh. Delete deletes them. "Query Info for N Selected" queries Nexus for those whose info is incomplete.
- **Pause and resume all.** All Downloads > "Pause N Downloads" and "Resume N Paused Downloads", shown when some downloads are running or paused.
- **Status chips.** Buttons with counts filter the list by status. "Old versions" lists the downloads of a Nexus file whose newer file is also downloaded.
- **Other additions.** A summary line, "Show in Mod List", and a context menu grouped by purpose.
- **Mark unused downloads.** Downloads > "Mark Unused Downloads as Uninstalled..." finds the downloads marked installed that no mod comes from. Each candidate archive is listed (not extracted) and kept when one of its files is installed in a mod, in the Mod Organizer folder or in the game folder. The rest is marked uninstalled after confirmation, so "Delete Uninstalled Downloads" can remove it.

### Right pane

- **Tab order.** Settings > General chooses which right pane tabs are shown and in what order, plugin tabs included.
- **SKSE logs tab.** The script extender logs as cards: name, time, owning mod or crash cause, error and warning counts. Filters: last game session, problems, crashes and freezes, all. A crash log shows the exception and the first module of the call stack with its mod. The viewer colors problem lines, marks them on the scroll bar, steps between them with F8 and Shift+F8, searches with Ctrl+F and follows a log being written. Optional: a report after a game session, and a clean-up of logs left by plugins that are no longer installed.
- **Updates tab.** The mods behind their Nexus version, from the cached Nexus data, with age filters, visit, show in mod list and ignore.
- **Overwrite tab.** The files in overwrite grouped by origin. A group can be moved to a new mod or deleted.

### Installation

- **Proposed mod name.** Settings > General > "Name proposed when installing": the mod page title (the default), the file title, or both. The name of an installed mod that a download updates still wins.
- **Files no game reads.** Readmes, licences, changelogs, docs and third-party folders are left out of simple installations and of the conflict counts. The patterns can be edited.
- **po3 configuration folders.** `BaseObjectSwapper`, `KeywordItemDistributor`, `AnimObjectSwapper` and `CraftingRecipeDistributor` count as game data for the Skyrim games, so a mod holding only such a folder is no longer flagged.
- **Never hooked.** `nvngx_update.exe` is always in the executable blacklist, so the VFS is never injected into it.

### Look

- **Themed title bars.** Every top-level window of the process, plugin windows included, gets a title bar in its palette's colors (Windows 11; Windows 10 only turns it dark).
- **Readable dialog buttons.** The command link buttons of task dialogs use the theme's text color on dark themes, instead of a dark blue.
- **Window icon.** Settings > General > Window icon sets an `.ico`, `.png` or `.svg` file as the icon of every Mod Organizer window and its taskbar button, to tell installations apart. The file is copied into the instance folder as `window_icon.<ext>`.
- **LOOT button.** Hidden when the game has no sort mechanism.

Settings > Theme turns the themed title bars and dialog buttons off.

### Fixes

- **Plugins and their masters.** One refresh now places every plugin after its masters. A plugin seen before its master was left above it until the next refresh.
- **Merged mods.** A mod installed from several archives with "Merge" now releases all of them when it is removed or replaced, so "Delete Uninstalled Downloads" can remove them. The merge flag of `InstallationManager::doInstall` was never set, which cleared the installed Nexus files of a merged mod; it now follows the choice of the "Mod Exists" dialog.
- **`msvcp140_atomic_wait.dll`.** The thread pools wait with `WaitOnAddress` from Windows. With `std::atomic::wait`, MO2 needed a DLL that the official release does not ship, and did not start without it.
- **Dark title bar.** It no longer turns light when Qt replaces the main window's native window (QtWebEngine, OpenGL).
- **Long paths.** The `longPathAware` setting of the manifest was declared in a namespace Windows does not read, so long paths were never enabled.

### Fixes from the upstream issue tracker

These bugs are reported on the [MO2 issue tracker](https://github.com/ModOrganizer2/modorganizer/issues) and are not fixed in 2.5.2.

- **Lists written on a full disk** (#1651, #2311, #2445). The modlist, plugin and archive lists are written through QSaveFile, which keeps the old file when the write fails. The uibase of 2.5.2 deleted the old file first.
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

### Backported from 2.5.3

Upstream commits made after 2.5.2 that apply without a uibase or plugin API change: notifications window columns (#2128), NXM link before an instance is selected (#2144), instance selection message (#2154), byte order mark kept by the text editor (#2213, the BOM is detected in MO2 since the 2.5.2 uibase cannot report it), category table speed (#2229, #2230), archive parsing refresh speed (#2239), conflicts between hidden files (#2148), CombinedModDataContent (#2278), high DPI attribute (#2283), category tooltips (#2339), header guards (#2364), working directory crash (#2379), `-i ""` (#2341), icon painting (#2362), mod update check accuracy (#2385), LOOT order applied only on "Apply" (#2382), text file reading, local saves sent to the Recycle Bin (#2401), modlist comment line endings (#2439) and the long path manifest.

### Diagnostics

- Plugins that take 100 ms or more to load or initialize are logged, with their name.
- Plugin callbacks that take 100 ms or more are logged, with the plugin name.
- The log says why the VFS is rebuilt instead of reused, how long linking took, and whether the tree was sized ahead.

### Settings and data added

`ModOrganizer.ini`, section `[Settings]`: `install_mod_name`, `window_icon`, `main_tabs_order`, `main_tabs_hidden`, `download_status_filter`, `skse_logs_scope`, `last_game_launch`, `game_session_report`, `skip_pointless_files`, `ignore_pointless_conflicts`, `pointless_patterns`, `extra_data_folders`, `author_queries`, `bug_checks`, `themed_title_bars`, `themed_command_links`.

Mod `meta.ini`: `author`, `uploader`, `uploaderId`, `authorsChecked`, `bugReports`, `bugsChecked`, `mergedInstallationFiles`.

### Environment variables

These are for testing and troubleshooting. None is needed in normal use.

| Variable | Effect |
|---|---|
| `MO2_VFS_NO_LISTING` | link the VFS from disk, without the listings of the walk |
| `MO2_VFS_NO_RESERVE` | do not size the VFS tree before linking |
| `MO2_VFS_REUSE_IGNORE_OTHERS` | ignore other Mod Organizers in the VFS reuse check (for test copies with their own VFS name) |
| `MO2_VERIFY_VFS_REUSE=1` | build a new tree at each reuse and compare it with the reused one |
| `MO2_VERIFY_VFS_LISTING=1` | link everything from disk again and compare the trees |
| `MO2_VERIFY_INSTALL_REFRESH=1` | compare the partial refresh after an installation with a full one |
| `MO2_VERIFY_TOGGLE_SORT=1` | compare the partial sort after a toggle with a full one |
| `MO2_VERIFY_META_CACHE` | compare the cached `.meta`, `meta.ini` and plugin header data with a fresh parse |
| `MO2_HEAP_REPORT` | log the use of every heap over 1 MB, five seconds after each refresh |

## Credits

Mod Organizer 2 is the work of its authors and contributors; see the upstream README below. This fork is under the same license (GPL-3.0).

Some features take ideas from other projects. They were written again for this fork, and no code was copied:

- the ModdingLinked and Senjay forks of MO2 (permanent deletion, proposed install name, hidden LOOT button);
- three plugins by Arisinka on Nexus Mods (themed title bars, readable dialog buttons, removing several downloads);
- MO2 Author Column by MaskPlague (author column);
- MO2 Improved and Hide Pointless Files (right pane tab order, SKSE logs tab, files no game reads).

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

Build it as upstream Mod Organizer 2.5.2, with [mob](https://github.com/modorganizer2/mob) and the dependencies of the 2.5.2 release. The revision shown in the about dialog comes from a header generated at configure time.

---

The upstream README follows.

[![Build status](https://ci.appveyor.com/api/projects/status/hxenwxmpaob5xung?svg=true)](https://ci.appveyor.com/project/ModOrganizer2/modorganizer-736bd)

## Mod Organizer

Mod Organizer (MO) is a tool for managing mod collections of arbitrary size. It is specifically designed for people who like to experiment with mods and thus need an easy and reliable way to install and uninstall them.
Mod Organizer 2 is a mod manager created by Tannin to support 64-bit games like Skyrim Special Edition and Fallout 4 in addition to all the 32-bit games MO1 already supported.

Tannin discontinued the project when he was hired by the Nexus team to develop their new Vortex mod manager.
MO2 was not completed and was left with many issues. LePresidente managed to fix it to a usable state by himself after SkyrimSE came out, adding support for it, and releasing v2.0.8.
The project took up speed again after a few more coders showed up in late 2017, and a lot of progress has been made.

### Help Wanted!
Mod Organizer 2 is an open project in the hands of the community, there are problems that need to be solved and things that could be added. MO2 really needs developers and if you have the programming skills and some free time you can really improve the experience of the modding community.

To have more information, please join the open MO2 Development discord server: [Mod Organizer 2](https://discord.gg/ewUVAqyrQX)
If you want to help translate MO2 to your language you should join the discord server too and head to the #translation channel.
To setup a development environment on your machine, there is the [mob project](https://github.com/modorganizer2/mob) that handles that.
If you want to submit your code changes, please use a good formatting style like the default one in Visual Studio.

Through the work of a few people of the community MO2 has come quite far, now it needs some more of those people to go further.

### Reporting Issues:
Issues should be reported to the GitHub page or on the open discord server: [Mod Organizer 2](https://discord.gg/ewUVAqyrQX). Here is also where dev builds are tested, bugs are reported and investigated, suggestions are discussed and a lot more.

Credits to Tannin, LePresidente, Silarn, erasmux, AL12, LostDragonist, AnyOldName3, isa, Holt59 and many others for the development.

### Download Location

* on [GitHub.com](https://github.com/Modorganizer2/modorganizer/releases)
* on [NexusMods.com](https://www.nexusmods.com/skyrimspecialedition/mods/6194)

### Old Download Location

* [TanninOne/modorganizer/releases](https://github.com/TanninOne/modorganizer/releases)

### Building

Please refer to [Modorganizer2/mob](https://github.com/modorganizer2/mob) for build instructions.

### Other Repositories

MO2 consists of multiple repositories on github. The mob project will download them automatically as required. They should however also be buildable individually.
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
