dwarfforker @VERSION@ - autosaves without stopping the game (Linux)
====================================================================

When Dwarf Fortress autosaves, the game normally freezes until the save is written. That
takes half a minute or more for a big fort. dwarfforker makes a copy of the running game
(fork) at the start of the save: the copy writes the save while you keep playing.

This is an early test version. It has been tested on one machine so far, and needs testers:
see "How to help" below.

Needs: Linux, Dwarf Fortress 53.17 (Steam) and DFHack @DFHACK_VERSION@. It won't load on
other versions.


Before you start: back up your saves
------------------------------------
Copy your save folder somewhere safe before trying this. For Steam on Linux, saves are in
  ~/.local/share/Bay 12 Games/Dwarf Fortress/save
dwarfforker writes the same autosave folders DF does (autosave 1, 2 and 3).


Install
-------
1. Copy hack/plugins/dwarfforker.plug.so into DFHack's hack/plugins folder.
   With the DFHack app on Steam that is steamapps/common/DFHack/hack/plugins. In Steam:
   right-click DFHack > Manage > Browse local files, then open hack/plugins.
   With DFHack installed into DF itself, it is "<DF folder>/hack/plugins".
2. Start DF. In DFHack's command launcher (the ` key) type:
     enable dwarfforker
   It answers whether background saves can work on your system.
3. To enable it every time, add the line  enable dwarfforker  to
   dfhack-config/init/dfhack.init in the DF folder. Create the file if it doesn't exist.

Commands:
  enable dwarfforker / disable dwarfforker
  dwarfforker status          what it is doing, and how the last background save went
  dwarfforker trace on        log every save step to dwarfforker.log in the DF folder

Only autosaves and quicksaves run in the background. "Save" in the options menu and
save-and-quit stay normal. If they start while a background save is running, they wait for
it first.

If anything goes wrong in the copy (an error, a crash, no progress for 30 seconds),
dwarfforker falls back to a normal save. Uninstall: delete dwarfforker.plug.so.


How to help
-----------
Play as usual with dwarfforker enabled, and tell us how it went, good or bad:
  https://github.com/marcuspenate/dwarfforker/issues  ("Test report")

Most useful:
- Did the autosaves happen without freezing the game, and do they load?
  Try loading an autosave that was made in the background.
- The output of  dwarfforker status  after an autosave.
- Your distribution, file system and RAM, and how big the fort is.
- Systems where  enable dwarfforker  says background saves can't work (Ubuntu, Flatpak
  Steam, Steam Deck, ...): please report those too.
- Big forts, slow disks, little RAM.

If something breaks: turn on  dwarfforker trace on , make it happen again, and attach
dwarfforker.log. Check the log for anything private first (it contains timings, steps and
save folder names).

Source and full description: https://github.com/marcuspenate/dwarfforker
License: Zlib.
