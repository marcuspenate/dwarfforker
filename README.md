# dwarfforker

Dwarf Fortress autosaves without stopping the game (Linux). A DFHack plugin for DF 53 (Steam)
with DFHack 53.17-r1.

When DF autosaves, the game normally freezes until the save is written: 29 seconds for a
28 MB fort. With dwarfforker the game forks at the start of the save. The copy (the child)
writes the save, and the game keeps running.

**Status: prototype.** So far it has only been tested on a copy of a fort in a development
install, not yet in a real game.

## Use

```
enable dwarfforker        background autosaves on (quicksave too)
disable dwarfforker
dwarfforker status        what it is doing, how the last background save went
dwarfforker trace on|off  log every save step to dwarfforker.log in the DF folder
```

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
   over a pipe and exits. It never returns to DF's thread loop or to DFHack, so no other
   plugin or Lua script runs in it;
4. the game holds still for the last step (~60 ms, while the autosave folders are swapped),
   then takes over what a normal save leaves in memory: the next autosave slot, and the
   autosave it now reads its data files from.

The child is careful about what it shares with the game:

- It runs at lower priority.
- It re-owns DFHack's core lock, which the forking thread held under its old thread ID.
- It points its sockets, pipes and devices at `/dev/null`.
- It sees the snapshot as `save/current` through a private mount namespace (unprivileged
  user namespaces).
- It resets the crash handlers it inherited and exits with `_exit()`.

If the child fails, crashes or stops making progress, the game falls back to a normal save.

## Measured (copy of a 28 MB fort, 16 cores)

- The background save is byte-for-byte identical to a normal save of the same tick.
  Saves made while the game runs load and play.
- The fork itself pauses the game for about 30 ms. The game ran at its 100 FPS cap while
  the child saved, with no more hitches than normal play has.
- Memory: the child holds up to ~400 MB of extra memory (pages the running game changed
  meanwhile). It is freed when the child exits.

## Limits

- **Linux only.** It needs `fork()` and unprivileged user namespaces (on by default on most
  distributions).
- **Only autosaves and quicksaves run in the background.** "Save" in the options menu and
  save-and-quit stay normal. If they start while a background save is running, they wait
  for it to finish first.
- **No game time passes in the save.** It is the fort as it was at the fork.

## Development

The plugin builds inside a DFHack 53.17-r1 source tree: link this folder as
`dfhack/plugins/external/dwarfforker` and add `add_subdirectory(dwarfforker)` to
`plugins/external/CMakeLists.txt`.

- `tools/install`: build and hot-reload into the dev game.
- `tools/rundf`: start the dev game off-screen under gdb.
- `tools/loadsave.lua`: load a save by folder and world.
- `tools/fswatch.py`: log file activity on the trace's clock.
- `tools/statedump.lua`: dump the game's top-level state, to compare what a normal and a
  background save change.

## License

Zlib, see `LICENSE`.
