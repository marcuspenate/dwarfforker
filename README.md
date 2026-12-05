# dwarfforker

Dwarf Fortress autosaves without stopping the game (Linux). A DFHack plugin for DF 53.17 (Steam)
with DFHack 53.17-r1.

When DF autosaves, the game normally freezes until the save is written: 29 seconds for a
28 MB fort. With dwarfforker the game forks at the start of the save. The copy (the child)
writes the save, and you keep playing.

**Status: early test version.** It works well on the one machine it has been tested on.
It needs testers on other systems: see [How to help](#how-to-help).

## Install

**Back up your saves first.** For Steam on Linux they are in
`~/.local/share/Bay 12 Games/Dwarf Fortress/save`. dwarfforker writes the same autosave
folders DF does (`autosave 1`, `2` and `3`).

**From the Steam Workshop (easiest):**
[subscribe](https://steamcommunity.com/sharedfiles/filedetails/?id=3851344999) and start DF
with DFHack. dwarfforker installs and enables itself, so it's on while you're subscribed.
`disable dwarfforker` turns it off until DF restarts. To stop it for good, unsubscribe.
On Windows the Workshop item does nothing.

**By hand:**

1. Download `dwarfforker-…-linux64.tar.gz` from
   [Releases](https://github.com/marcuspenate/dwarfforker/releases).
2. Copy `hack/plugins/dwarfforker.plug.so` into DFHack's `hack/plugins` folder. With the
   DFHack app on Steam that is `steamapps/common/DFHack/hack/plugins`: in Steam,
   right-click DFHack > Manage > Browse local files.
3. Start DF. Open DFHack's command launcher (the `` ` `` key) and type `enable dwarfforker`.
   It tells you whether background saves can work on your system.
4. To enable it every time, add the line `enable dwarfforker` to
   `dfhack-config/init/dfhack.init` in the DF folder.

It only loads on DF 53.17 with DFHack 53.17-r1. Uninstall by deleting the `.plug.so` file
from `hack/plugins`.

```
enable dwarfforker        autosaves and quicksaves run in the background
disable dwarfforker
dwarfforker status        what it is doing, how the last background save went
dwarfforker trace on|off  log every save step to dwarfforker.log in the DF folder
```

## How to help

The most useful help right now is **playing with it and reporting how it went**, good or bad,
as a [test report](https://github.com/marcuspenate/dwarfforker/issues/new?template=test-report.yml).

1. Back up your saves and install it (the Workshop item enables it by itself).
2. Play until DF autosaves (or run `quicksave`). Watch whether the game keeps running.
3. Run `dwarfforker status`: it shows how long the background save took.
4. **Load an autosave that was made in the background** and play it a bit. That's the real
   test.
5. Report:
   - what happened;
   - the `status` output;
   - your distribution, file system and RAM;
   - how big the fort's save folder is.

Especially wanted:

- **Systems where `enable dwarfforker` says background saves can't work.** It needs
  unprivileged user namespaces. Ubuntu 23.10 and later restrict those with AppArmor, and
  Flatpak Steam and the Steam Deck may too. Reports from these tell us what to support next.
- **Big forts, slow disks (HDD, SD cards) and machines with little RAM.** The copy needs
  extra memory while it saves: about 400 MB for a 28 MB fort.
- **Other DFHack plugins you use**, since their code can run in the copy (see below).

If something goes wrong, open a
[bug report](https://github.com/marcuspenate/dwarfforker/issues/new?template=bug-report.yml):

1. Run `dwarfforker trace on`.
2. Make it happen again.
3. Attach `dwarfforker.log` from the DF folder. It contains timings, save steps and folder
   names: check it for anything private first.

Code is welcome too. Things to work on:
- background saves for "Save" in the options menu and for save-and-quit;
- a way to work where user namespaces are blocked;
- an in-game indicator while a background save runs.

## How it works

A DF 53 save is a step-by-step job that DF's simulation loop runs over several frames:

| steps | what they do | time (28 MB fort) |
|---|---|---|
| Initializing .. OffloadingArt | change the live game: cleaning, moving units and art out of memory | ~0.1 s |
| OpeningFile .. ClosingFile | write everything into `save/current/world.sav` | ~29 s |
| Finishing | copy the data files and `world.sav` into `autosave N_tmp`, then swap it in for `autosave N` | ~0.1 s |

DFHack's update runs between the steps. When an autosave reaches OpeningFile, dwarfforker:

1. copies `save/current` (DF's working folder; usually a few KB) to a snapshot folder;
2. forks. The game marks its own save as finished and plays on;
3. the child calls DF's `mainloop()` until the rest of the save is done, then reports back
   over a pipe and exits. It never returns to DF's thread loop or to DFHack's update, so no
   other plugin's update or Lua script runs in it. Plugins that hook DF's own screen code
   can still run there;
4. the game holds still for the last step (~60 ms, while the autosave folders are swapped),
   then takes over what a normal save leaves in memory: the next autosave slot, and the
   autosave it now reads its data files from.

The child is careful about what it shares with the game:

- It runs at lower priority.
- It re-owns DFHack's core lock, which the forking thread held under its old thread ID.
- It points its sockets, pipes and devices at `/dev/null`.
- It sees the snapshot as `save/current` through a private user and mount namespace, so
  the game's working folder stays untouched.
- It resets the crash handlers it inherited, turns off core dumps and exits with `_exit()`.

If the child reports an error, crashes, or uses no CPU and makes no progress for 30 seconds,
the game falls back to a normal save.

## Tested so far

On Manjaro (btrfs, 16 cores, 30 GB RAM) with DF 53.17 and DFHack 53.17-r1 from Steam, on a
copy of a 28 MB fort:

- **Same result as a normal save.** Background saves are byte-for-byte identical to a
  normal save of the same tick. Saves made while the game ran load and play.
- **The real triggers work.** A real seasonal autosave and several quicksaves in a row
  went through, with the autosave slots rotating.
- **The game barely notices.** It paused for about 30 ms to fork and about 60 ms for the
  last step. In between it ran at its 100 FPS cap, with no more hitches than normal play has.
- **Multiplayer works.** With a multiplayer plugin hosting and a player connected, the
  player kept receiving frames during the save.
- **Failures fall back safely.** A crashed child led to a normal save.

## Limits

- **Linux only.** It needs `fork()`.
- **It needs unprivileged user namespaces.** `enable dwarfforker` checks for them and says
  if they're missing; saves then stay normal.
- **Only autosaves and quicksaves run in the background.** "Save" in the options menu and
  save-and-quit stay normal. If they start while a background save is running, they wait
  for it first.
- **The save holds the fort as it was when the save started.** It doesn't include
  anything that happens while the copy writes.

## Building

The plugin builds inside a DFHack 53.17-r1 source tree:

1. Link this folder as `dfhack/plugins/external/dwarfforker`.
2. Add `add_subdirectory(dwarfforker)` to `plugins/external/CMakeLists.txt`.
3. Run `ninja dwarfforker` in DFHack's build folder.

Development tools:

- `tools/package-linux`: make the release archive.
- `tools/package-workshop`: make the Steam Workshop mod from that archive. To upload it, copy
  `dist/workshop/dwarfforker` to `<DF folder>/mods/mod_upload/`, start DF and choose Mods >
  Publish. `packaging/workshop/steam-file-id` makes DF update the existing item.
- `tools/install`: build and hot-reload into a dev game.
- `tools/rundf`: start a dev game off-screen under gdb.
- `tools/loadsave.lua`: load a save by folder and world.
- `tools/fswatch.py`: log file activity on the trace's clock.
- `tools/statedump.lua`: dump the game's top-level state, to compare what a normal and a
  background save change.

## License

Zlib, see [LICENSE](LICENSE).
