# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Help → Software Updates checks for stable Kartend releases on demand or
  once a day if enabled. You can update a writable AppImage in place, run
  the Windows installer or download the portable ZIP after a checksum check.
  Package-managed installations show the release page.
- On Linux, a collection imported from a launcher such as Steam or Lutris can
  show the installed launcher's icon in the sidebar. It appears when the
  collection's **System** is set to **This collection's own artwork** and it has
  no artwork yet.

### Changed

- The Scraper saves your metadata and artwork choices with the queue.
  Choosing only **Metadata** skips item artwork, even on retry or resume.
- The installation guide now explains that starting the AppImage with
  `--appimage-extract-and-run` leaves an unpacked copy of roughly 180 MB behind,
  and how to remove it or avoid it by unpacking the AppImage once.

### Fixed

- Collection exports now include preview videos and manuals from the
  artwork folder's `video` and `manual` subfolders. Leaving a folder unset
  no longer adds unrelated files from the folder where you started Kartend.
- Watched collections now pick up new files after a sync deletes and recreates a subfolder.
- Closing Kartend while scrolling through a collection no longer risks a
  crash from a pending selection.
- The details pane no longer plays an item's preview video, with sound, while
  the pane is hidden, such as in Cover Flow or after you close it with F9. The
  video starts when you show the pane again.
- When the details pane is docked at the top or bottom, an item's preview video
  now waits until you have settled on the item and scrolling has stopped. It
  started at once before, which could make scrolling stutter. Resizing the window
  no longer starts the video while an artwork preview is open or after you launch
  an item.
- Right-clicking the inner edge of the navigation sidebar no longer changes the
  sidebar's width in every collection. The next click on a collection now opens
  it instead of resizing the sidebar, also after you hide the sidebar or move it
  to the other side while dragging its edge. Double-clicking the edge no longer
  opens the collection beside it.
- The navigation sidebar no longer jumps back to its old width when a collection
  finishes loading, or a scrape finishes, while you are dragging its edge. The
  width you dragged to is now saved.
- Newly imported launcher collections now pick up games you install without
  needing a restart or manual sync.
- JSON playlists now import even when an item has no source collection.
  You can add and remove those items like any other playlist item.
- When you rename a playlist, Kartend now rejects names longer than 512
  characters. Longer names prevented you from importing the playlist again
  after exporting it as JSON.
- Removing an item from a playlist or Favorites no longer risks losing other
  items. If Kartend can't read the entire list, the list stays unchanged.
- In **Usage Statistics**, sorting by **Last played** now orders items by
  date and time, oldest or newest first.
- Collections with the same name under different parents now each remember
  their own selected item.
- Adding or removing a favorite now keeps your newly created library open
  instead of switching to Favorites.
- If **Launch Extension** contains only spaces or tabs, Kartend now passes
  the archive directly to the launcher, as shown in the preview.
- Double-clicking an item in **Usage Statistics** now selects it in the
  collection shown, even if another collection shares the file or the
  collection hasn't been opened yet.
- **Usage Statistics** now tells you when it can't read the library instead
  of showing zero launches. It keeps the last figures and no longer creates
  a blank database if yours is missing.
- If you launch the same item twice in quick succession, **Recent** and
  your play statistics now use the latest launch time.
- When several watched folders change at once, Kartend now updates each
  collection's counts and search results without clearing Home or resetting
  your place in another collection.
- Kartend now flags folders and symbolic links to folders in the launch preview
  instead of trying to run them as launchers.
- When a file belongs to more than one collection, **Recent** and
  **Most Launched** in the File menu now use the original collection's
  launcher and count the play in that collection.
- Multi-disc games now load the correct disc from a playlist when archives
  in different folders share the same filename.
- New files now appear in every collection watching a shared folder, even
  when one collection watches the parent folder.
- Rescanning a collection, either manually or when a watched folder changes,
  now keeps play counts and play time for files still in the collection.
- Opening another collection right after clicking an item no longer brings
  back the old selection.
- Releasing a held direction after switching collections no longer selects
  an item at the old position in the new collection.
- When a narrow window shows fewer columns than configured, the mouse wheel
  now moves the selection to the row directly above or below.
- If you hold the Down arrow to reach the last item in a partially filled
  grid row, the selection no longer jumps back when you release the key.
- In collections that show only folders, **Open** in the right-click menu
  now opens the folder you clicked.
- Right-clicking a Home search result no longer crashes Kartend. **Look up online**
  now shows sites for that item's collection.
- The details pane's **Collection** tab now shows the collection's own images
  while a game is selected. Before, its gallery was empty or showed the game's
  artwork, and the game's cover or video could replace the large picture.
- If you clear the selection or select a subcollection while an item's cover is
  still loading, the cover no longer replaces the collection's artwork in the
  details pane.
- Saved DAT audit results no longer leave out missing ROMs when several games or
  DATs miss a ROM with the same file name. Before, the missing count was too low
  and a game with a missing ROM could be shown as Complete. Run the audit again
  to correct results saved earlier.
- Hidden video previews, collection backgrounds, toolbar logos and marquees
  release their video decoders. They resume from the saved position when
  visible again, respecting manually paused previews.
- Folders now show only their own items when you use Random sort or browse
  very large collections.
- Searching for a word inside a folder now shows matching items in that folder and its subfolders.
- If you close Kartend while a collection is still loading, it now reopens
  with the correct item selected.
- If games in a collection get stuck on “Loading...”, Kartend now tries
  again without waiting for you to scroll.
- An item no longer gets stuck on “Loading...” when a collection briefly
  shrinks and grows again during a background refresh.
- Right-click menus and middle-click previews keep working on game tiles
  after you clear a search.
- After clearing a search deep in a collection, you can select a game and press
  Enter to open it right away.
- Search results now reflect the folder you're viewing and your latest sort order.
- Collection rescans report a failure and preserve the existing library when scan staging
  cannot be cleared.
- Cancelling a collection scan at the end of indexing preserves the existing library entries.
- When a DAT audit's **Fix** renames misnamed files and copies present files into
  a sorted folder in one go, the sorted folder now also gets the renamed files.
  Before, every misnamed file was missing from it.
- Searching as a background scan finishes now shows the matching games
  instead of the first games in the collection.
- The artwork assignment wizard no longer shows the previous item's preview
  image, or crashes, when you pick or skip an item before its images finish
  loading.
- itch.io import now finds Flatpak games when a folder, a link to a folder or a broken
  link occupies the native installation's database path.
- Playlist export now asks before replacing an existing file when Kartend
  adds `.json` or `.m3u` to the name you chose.
- Games from the previous collection no longer appear when you quickly switch
  to a collection that shows only folders.
- Loading two collections at once no longer causes games from one to appear in the other.
- Searching from Home now shows matching games across all collections.
- If Kartend can't read every playlist item, JSON and M3U exports now report
  an error and leave the destination file untouched.
- JSON and M3U exports now report a database error when Kartend can't read
  a playlist's details. “Playlist not found” appears only if the playlist is missing.
- Bottles import ignores folders and broken links used as icons while still finding the games.
- Bottles import keeps games from two bottles with the same name apart. Each
  game's title now names its bottle's folder, so both stay in the collection
  after every import. While two bottles share a name, their games don't start,
  since the wrong one could open; a message asks you to rename one of the
  bottles and import again. Until you do import again, games from the renamed
  bottle don't start, as their shortcuts still use the name the other bottle has.
- Bottles import lists games only once when a bottle folder also has a symbolic link.
- Launcher imports skip artwork and preview videos when a game's shortcut cannot be saved.
- Releasing the previous direction key no longer stops movement while you hold the new one.
- Rescanning a collection now updates whether you can search **All collections**
  after adding the first matching file or removing the last one.
- Holding down an arrow key on the Home view now keeps moving the selection.
- Saving a play count during a collection rescan no longer causes a false
  “database is locked” error when you close Kartend.
- Turning off multi-disc grouping keeps existing playlists if the rescan fails to save.
- Clearing a search before it finishes no longer leaves “Searching...” covering
  your collection or Home screen.
- Page Up and Page Down now jump to the correct letter when you filter a collection
  or sort games, folders and subcollections together.
- If the library database file is missing, **Assign missing artwork** now reports
  that it can't read the collection without leaving an empty database file in its place.
- Reopening a playlist after a failed switch to another playlist now shows all its games.
- Playlists now show and count only their own games. Sorting a playlist or
  collection keeps the same game selected.
- Lutris shortcuts are no longer removed when the Lutris library cannot be read.
- Fixed clipping of the Name column header and sort arrow in List view with the navigation tree visible.
- When you install a game more than once in Lutris, each Kartend shortcut
  now launches the correct installation.
- Launch previews now warn when Kartend ignores extra arguments from a
  `.kartlink` shortcut outside the managed import folder.
- Imported launcher games keep their numbered shortcut and their artwork when
  another game with the same shortcut name disappears.
- Imported games keep their launch arguments when Kartend's data folder is a symbolic link.
  If a link in the import folder points to a shortcut elsewhere, Kartend launches the game
  without passing that shortcut's extra arguments.
- **View → Show Collection Tree** is checked when the tree is visible,
  including when Kartend opens a collection at startup.
- Launcher imports use a numbered filename when a game would otherwise overwrite
  an existing shortcut from outside the import. The shortcut and its artwork are preserved.
- Kartend selects the first item on startup when Remember selection is off.
  If a saved position is past the end of a collection, it selects the last item.
- In **Settings → Sidebar**, the details pane's **Side** and **Position** now
  always show the same value. Changing one updates the other right away, and
  Kartend saves the last one you picked.
- Saving a collection's settings no longer clears the **System** chosen for its sidebar
  icon when the selected icon set has no icon for that system. The system also stays
  chosen while you switch between icon sets.
- Applying a collection's sidebar settings to other collections, or using
  **Copy Settings From...**, no longer replaces a sidebar icon **System** you picked
  yourself with the one that matches the collection's name. A system Kartend detected
  itself is still corrected when a better match is found.
- In **Settings → Sidebar**, a collection whose sidebar icon set is no longer available
  now shows **Automatic**. Before, it could show the icon set of the collection you had
  selected before it, and saving gave it that set.
- If you close an item's detail page with the mouse while its details are still
  loading, the page now stays closed.
- The detail page of an item without artwork no longer shows the cover of the item
  whose page you opened just before.
- A Bottles program whose name starts or ends with a space no longer makes Kartend
  update its shortcut and refresh the collection on every sync. Launcher imports
  also skip games that have nothing to launch instead of adding shortcuts that
  don't work. Such shortcuts from earlier versions stay until you delete them.
- With runtime detection on, Kartend now counts play time for items launched
  from an archive or a multi-disc playlist with archived discs.
- Smart playlists with a **By collection** rule keep showing their games
  after you rename the collection.
- Renaming or moving a collection whose media path uses `~`, `%collection%` or a
  trailing slash now keeps its play history, metadata, artwork links and playlist
  entries, as long as its folder exists when you save the change.
- If the Scraper updates a game while you have **Edit metadata** open for it, saving your
  changes no longer discards the title, description, genre and other details it found.
- In the **Artwork links** window, a file you pick or type yourself no longer looks
  auto-discovered, and its tooltip no longer names the old file. Clearing a row also
  brings back its normal look and tooltip.
- Saving **Edit metadata** without changing the tags no longer splits a tag that
  contains a comma, such as “Rock, Pop”, into two tags.
- If the selection changes while the **Artwork links** window is open, for example
  because the Scraper finishes, your links are now saved to the item you opened the
  window for instead of the newly selected one.
- An item's detail page now shows **Open Manual** for a manual the Scraper saved.
  Before, only the details pane found it.

## [0.0.30] - 2026-12-18

### Added

- **View → Touchscreen Mode** enlarges controls and lets you swipe through
  the library, tap to select, double-tap to open and hold for the item menu.
  Kartend remembers the setting. On small displays, windows fit the available
  desktop and oversized forms scroll so you can reach their controls.
  Grid and Horizontal views wrap tiles to fit the space between sidebars.
- Help → About now credits the RetroArch system icons shown in the sidebar
  (libretro's retroarch-assets, CC BY 4.0) with links to the icons and the licence.
- Game platform details now show the console's memory (for example "4 MB") when
  Wikidata records it, as a Memory row after GPU.
- The DAT Audit now checks the CHD disk images a MAME DAT lists. A `.chd` file is
  identified from its header alone, so even multi-gigabyte disks are checked in an instant
  instead of being read in full. A disk shows as present, misnamed, unknown or missing like
  a ROM, and a missing disk counts against the DAT's completeness. Old version 3
  CHDs, which need converting with chdman, and damaged CHD files are listed as corrupt.
  Audits against DATs that list no disks, such as Redump DATs, treat `.chd` files as before.

### Changed

- Building from source now needs CMake 3.25 or later. An older CMake stops at configure
  with a message saying so, instead of configuring and then failing in the build.
- Moving through the navigation bar with the controller's right stick no longer opens every
  collection on the way. The highlight still moves at once, and the collection opens when
  the highlight has rested for a moment, so stepping across several rows opens only the one
  you stop on. Clicking a row or confirming it still opens it straight away, on macOS too.
- When Kartend unpacks an archive with the system's 7-Zip and that 7-Zip is older than
  25.01, it now writes a warning to its log recommending 7-Zip 25.01 or newer, which
  handles symbolic links in archives more safely. The archive is still unpacked as before.

### Fixed

- Kartend logs the upgrade advice for 7-Zip versions older than 25.01 only once
  per 7-Zip executable each time Kartend runs, even when several archives use it.
- A cut-off ES-DE gamelist no longer hides a game or replaces its title with unfinished metadata.
- ES-DE artwork import skips folders and links to folders so it can use an available image file.
- Artwork lookups can run alongside background cache warming without triggering
  spurious lock warnings under ThreadSanitizer. Concurrent lookups also update
  the optional debug log counter safely.
- The Scraper fits short or scaled displays and keeps its action buttons visible while its settings and results scroll.
- Kart export skips folders when looking for matching artwork and video files, so it can include available files.
- Kart import preflight now flags folders and symbolic links to folders as non-executable launchers.
- Preflight counting now rejects .kart archives whose entries declare an oversized original size, matching extraction.
- Kart import skips folders when restoring manually linked artwork.
- Search results sorted by date or size now load faster when paging through them.
- Tag searches now return only items with the requested tag.
- DAT imports ignore hashes of the wrong length and omit ROM entries with no usable hash.
- Redump system lists now use the actual links, including links written across multiple lines.
- The No-Intro daily download now uses the form's checked controls to choose the default DAT type and sets.
- Importing a DAT file that is already in the DAT folder now keeps the existing file.
- DAT Audit now records why a CHD is listed as corrupt, including when an old
  version 3 CHD needs converting with chdman.
- M3U imports now report database lookup errors instead of creating incomplete playlists.
- Multi-disc releases stay separate when punctuation or long titles would give them the same playlist filename.
- Exporting a playlist that no longer exists to M3U now reports an error instead of
  overwriting the destination with an empty playlist.
- Bottles discovery uses the home data folder when `XDG_DATA_HOME` is relative and can find
  Flatpak bottles when a file occupies the native bottles folder path.
- On Windows, Bottles discovery follows the process's `USERPROFILE` for home-folder lookups.
- Steam libraries listed after a very deeply nested section are now detected.
- Installed Steam games whose titles are in square brackets now appear in Installed import.
- Steam import skips folders where it expects artwork files, so it can use available covers, logos, and backgrounds.
- Fixed blank tiles at the end of a collection after launcher imports refreshed in the background.
- Fixed an issue that could leave artwork missing from a newly created game tile after another tile was removed.
- The Scraper saves item art to inherited artwork folders, reports missing destinations, and counts media saved during interactive scrapes.
- When a library scan and a metadata scrape start together, they now register
  their database connections one at a time. Scan workers release their cached
  connection before removing it at shutdown.

## [0.0.29] - 2026-12-11

### Fixed

- Imported PC game names with escaped characters, such as spaces, now display correctly.
- Desktop game discovery ignores relative XDG data paths and uses the default home data
  folder when `XDG_DATA_HOME` is relative.
- Fixed game tile artwork loading at Linux display scales below 32%.
- Desktop shortcuts that point to a folder instead of a program no longer appear in the installed games list.
- Bottles programs with accents, non-Latin characters, or emoji in their program or bottle names now launch correctly.

## [0.0.28] - 2026-12-10

### Changed

- Heroic games from stores Kartend does not support yet, such as Steam or itch.io in newer
  Heroic versions, are now skipped instead of imported with a launch link that may not work.

### Fixed

- A collection's summary now shows the CPU found by a Wikidata scrape even when the
  console's description and other details come from a different scrape.

## Older releases

Releases 0.0.1 through 0.0.27 are archived in
[docs/changelogs/v0.0.x.md](docs/changelogs/v0.0.x.md).

[Unreleased]: https://github.com/EtherAura/Kartend/compare/v0.0.30...HEAD
[0.0.30]: https://github.com/EtherAura/Kartend/compare/v0.0.29...v0.0.30
[0.0.29]: https://github.com/EtherAura/Kartend/compare/v0.0.28...v0.0.29
[0.0.28]: https://github.com/EtherAura/Kartend/compare/v0.0.27...v0.0.28
