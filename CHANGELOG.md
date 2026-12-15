# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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

- A cut-off ES-DE gamelist no longer hides a game or replaces its title with unfinished metadata.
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

## [0.0.27] - 2026-12-09

### Fixed

- The Artwork column header keeps its icon when sorting by another column and shows the sort
  arrow when sorting by Artwork, even if the icon is unavailable.
- Keyboard Shortcuts now lists both `Ctrl+Shift++` and `Ctrl+Shift+=` for increasing grid columns.

## [0.0.26] - 2026-12-04

### Added

- **Help → Support Kartend opens Kartend's Patreon page in your browser.**
  The link only opens when you choose it; Kartend shows no reminders or
  prompts about it, and nothing in the app depends on it.

### Fixed

- Keyboard Shortcuts now lists F6 for Show Collection Tree under Navigation.
- Collection info only in the scraper preselects parent collections with no
  items of their own, including parents assigned through Linked Parents.
- Turning off Collection info only in the scraper restores your previous item selection.
- Recursive collection scans on Windows now ignore folders whose names begin
  with a dot, such as `.cache`, and everything inside them.
- DAT Library discovery now ignores folders whose names begin with a dot,
  such as `.cache`, and excludes their catalogues from collection proposals.

## [0.0.25] - 2026-11-24

### Fixed

- **A controller used in another app no longer drives Kartend.** Kartend
  read the controller even while another window had focus, so playing a game
  started outside Kartend, from Steam or a browser for example, also moved
  Kartend's selection, opened its sidebars and could launch items behind the
  game. Kartend now ignores the controller until one of its windows has focus
  again. The button press that closes the other app doesn't count in Kartend
  either.

- A console's Wikidata scrape no longer reports "nothing found" when the
  console's processor is the only detail Wikidata has. The processor's name is
  now saved as the collection's CPU, and rescraping such a console keeps the
  title, description, artwork and other details saved for it before. When the
  console's details came from a platform scrape, they stay visible in the
  collection summary.

- Saving Settings while the details pane is hidden in Fixed mode no longer
  reflows the grid to the pane-open Grid Width. When "Grid Width (pane hidden)"
  is set, the grid keeps that column count after Save and OK, including when
  you change Grid Width itself; the new Grid Width applies once the pane opens.

- **Wallpaper parallax works.** The image wallpaper used to scroll with the
  tiles at full speed, whether parallax was on or off and whatever the
  strength. With parallax on it now drifts more slowly than the tiles, and with
  it off it stays still while the tiles scroll over it. Strength sets how far
  the wallpaper drifts over the whole list, as a share of the grid's height;
  Kartend zooms the wallpaper in by that much to make room, so it never runs
  out on a long list. Image wallpapers are now scaled to fill the grid as the
  documentation describes, instead of being drawn at their pixel size, which
  showed a 4K wallpaper magnified on a HiDPI screen.

## [0.0.24] - 2026-11-22

### Added

- **View → Show Status Bar hides the strip along the bottom of the window.**
  After a background job such as a launcher sync reported there, the empty
  bar stayed for the rest of the session. The choice is remembered across
  restarts; while the bar is hidden, those messages are not shown.

- **The AppImage asks for your desktop's file dialogs.** It now carries Qt's
  XDG desktop portal theme and starts with `QT_QPA_PLATFORMTHEME=xdgdesktopportal`
  unless you set `QT_QPA_PLATFORMTHEME` yourself, so file dialogs are opened
  through the desktop portal and can be the desktop's own. A value you set,
  for example `QT_QPA_PLATFORMTHEME=gtk3` or an empty one, is used unchanged.

### Fixed

- ScreenScraper no longer imports another platform's details or artwork just
  because a game title matches. A matching ROM hash still identifies the game.
- **The toolbar keeps the titlebar colour after a desktop colour change.** In a
  collection set to use its own toolbar colour with none chosen, the toolbar
  could turn the window background colour, or an older titlebar colour, after
  the desktop colours changed and you visited another collection. It stayed
  that way until the desktop colours changed again. The top row of the
  collection tree now always matches the toolbar, including while selected.
- **Saving Settings no longer shrinks tile sizes or gaps.** Appearance > Item
  Dimensions could not show tiles wider or taller than 400 px or gaps over
  50 px, so saving Settings, even after changing something else, cut a
  collection's larger values down to those caps. These fields now accept tiles
  up to 3840 × 2160 px and gaps up to 200 px, and saving keeps the values the
  collection already had.

### Security

- **The Windows package uses Qt 6.12.1 and FFmpeg 9.0.2** (it had Qt 6.7.3 and
  FFmpeg 7.0.2). They include the fixes for CVE-2026-8461, CVE-2026-105946,
  CVE-2026-116337, CVE-2026-16762 and CVE-2026-107157. The macOS build uses
  Qt 6.12.1 too.

## [0.0.23] - 2026-11-20

### Added

- **Kartend now has a FreeBSD 15 amd64 package.** Install the native package from
  the release page with `pkg install`. The release workflow checks a fresh
  Kart import and launches an item from the installed desktop app.

### Security

- The Windows downloads and Linux AppImage build with libarchive 3.8.11.
  Packaging checks the version of the library included in each download.

### Fixed

- Importing a Kart into a fresh library now initializes its database.
- **The item you had selected is selected again when Kartend starts.** With
  "Remember selection per collection" turned on, Kartend saved the selected
  item when you closed it but started on the first item of that collection
  the next time, whenever all of the collection's items fit on screen. It now
  starts on the item you left selected.
- **A platform wallpaper you chose stays when you scrape again.** Scraping a
  platform could replace a wallpaper you had picked from its own scraped
  artwork with another scraped image. A wallpaper marked as your choice is now
  kept; the newly scraped image is still saved so you can pick it later.
- **The AppImage runs under the name `kartend`.** Started from the AppImage,
  Kartend showed up as `AppRun.wrapped` in process lists, in its usage line
  and as its window class, so `pgrep kartend` or a window rule for Kartend did
  not find it. It now runs as `kartend`, as the other packages do.

## [0.0.22] - 2026-11-18

### Added

- **Kartend now comes as an AppImage.** Each release has a
  `Kartend-<version>-x86_64.AppImage`: one file that runs on Fedora,
  openSUSE, the Steam Deck and any other distribution without a Kartend
  package, as long as it has glibc 2.35 or newer (Ubuntu 22.04, Debian 12
  and later). Make it executable and run it; nothing is installed and no
  FUSE library is needed. It carries its own Qt 6.8 with X11 and Wayland
  support and FFmpeg for video and audio, and has the same optional
  features as the `.deb`: gamepad input, zstd compression for `.kart`
  packages, in-process archive reading and keychain storage for scraper
  credentials. Like the other downloads it comes with a `.sha256`, an SBOM
  and a build provenance attestation.
- **ES-DE imports now bring in the game videos ES-DE downloaded.** A video
  saved in ES-DE's `videos` media folder (for example `.mp4` or `.mkv`) is
  copied into the imported game's video folder, next to its cover and other
  art, so it plays in the details pane like a scraped video. A video you
  already have for that game is never replaced. Whether a given video plays
  still depends on the codecs your system's media backend supports.

### Fixed

- **Exported .kart files import again when games share artwork.** A
  collection where several files share a name, such as a `Game.bin` and
  `Game.cue` pair, put the shared artwork, video and manual into the bundle
  once per file, and importing that bundle then failed with a duplicate
  entry error. Each shared file is now stored once, and every game still
  shows it.
- **Exporting a .kart file works again on builds without zstd.** A Kartend
  build made without zstd support still asked for zstd compression, so
  exporting any collection with a compressible file (such as a `.bin`,
  `.cue` or `.txt`) failed. Those builds now compress with zlib instead.
  Builds with zstd are unchanged.
- **Heroic imports now use the titles and covers you edited in Heroic.**
  Heroic 2.22 lets you rename a game and pick its own card or cover image,
  but imported collections kept showing the store's title and art. A
  renamed game now arrives under your name. A custom image is used when it
  is hosted on the Epic, GOG or Amazon art servers Kartend already
  downloads Heroic covers from, preferring your card image over your cover
  image. A custom image from anywhere else, or a file on your computer,
  is skipped and the store's own art is kept, so editing a game never
  leaves it without a cover.
- **More archives containing symbolic links are refused before extraction.**
  When 7-Zip was used to check a zip or 7z archive, a symbolic link whose
  permissions did not end in an execute bit (for example `lrw-r--r--`) was
  not recognised, so the archive was treated as safe. Such archives are now
  refused before anything is extracted, like other archives with links.

- **Very long titles ending in an emoji or other special character get a
  valid file name.** When an imported game's stub file or a multi-disc
  playlist was named after a title long enough to be shortened, the cut
  could land in the middle of an emoji or a similar character and leave half
  of it in the name, so the file on disk did not match the name Kartend had
  computed. The shortened name now drops the incomplete character instead.

- **The launch preview shows the launcher exactly as it would run when the
  command cannot be built.** If the launcher path had spaces before or after
  it and the command could not be assembled (for example because of an
  unclosed quote in the launch parameters), the preview showed the path with
  those spaces, although a launch ignores them. It now shows the same
  trimmed path a launch would use.

- **A file name containing a launch placeholder no longer breaks the
  launch.** When a file's name or path itself contained text such as `%f`,
  `%1` or `%core`, that text was replaced again after it had been inserted
  into the launch command. A launcher could then receive a mangled title or
  file path, or no media file at all, and the launch preview showed the same
  wrong command. Only the placeholders you wrote in the launcher's
  parameters are now replaced, and the file name is passed exactly as it is.

- **A console photo from Wikidata is kept even when it is the only thing
  Wikidata has.** When a collection's Wikidata entry had a photo of the
  console but no logo, description or other details, the scrape reported
  "not found" and threw the photo away. The photo is now saved with the
  collection's other shared artwork. Your collection's icon, header logo
  and background stay as they were.

- **A console's units sold from Wikidata is kept even when it is the only
  thing Wikidata has.** When a collection's Wikidata entry listed how many
  units the console sold but had no logo, photo, description or other
  details, the scrape reported "not found" and dropped the number. The
  units sold figure is now kept with the collection's details.

- **Launches are no longer forgotten while the library sits idle after a
  scan.** If the item grid had just counted its items and a background
  scan then saved changes, the next launch could fail to record its play
  count, its history entry and, for tracked launches, its play time. The
  app retried for about half a minute and then gave up. These are now
  saved on the first try.

- **Cover art keeps loading after start-up in large combined
  collections.** In a collection that shows its subcollections' items,
  with more than about a thousand of them, tiles that scrolled into view
  a few seconds after start-up could stay placeholders for the rest of
  the session, until a refresh (F5). Attract mode, which moves through
  the grid slowly, ended up filling the whole screen with them. Fetching
  store details for a collection imported from Steam or Flatpak threw
  away Kartend's list of which artwork files exist, even when it saved
  nothing (a game the store has no page for is looked up again at every
  start), and those tiles only ever consulted that list. They now ask
  for it to be rebuilt when it cannot answer, and the store fetch only
  throws it away when it actually saved new artwork.
- **List rows ask for their artwork folder to be scanned.** In list view,
  a row whose artwork lookup comes back empty while its artwork folder has
  not been scanned yet now requests a background scan of that folder,
  instead of skipping the direct check and only waiting for a scan some
  other part of Kartend might start. Rows whose folder has already been
  scanned request nothing.
- **Declining to store a scraper password in the clear keeps the one you
  already had.** When the system keychain could not save a changed
  scraper password and you declined storing it unencrypted, a password
  that was already stored unencrypted was replaced by a reference to a
  keychain entry that did not exist, so it was lost, and the warning
  about unencrypted passwords disappeared. The previously stored password
  and the warning now stay as they were. Later saves keep trying the
  keychain with the new password and never store it unencrypted while
  the keychain still fails; once the keychain works again, the new
  password is stored there and the warning clears when no unencrypted
  password is left.
- **Scraper passwords survive a keychain that is locked at start-up.** If
  the system keychain was locked or unavailable when Kartend started, a
  scraper password stored there could not be read, and the next time any
  setting was saved (a toolbar toggle, for example) the stored password
  was deleted. Saving now leaves such a password untouched, in the
  keychain and without a warning, so it is available again the next time
  Kartend starts with the keychain unlocked. A password you clear yourself
  is still removed.
- **A scraper password stored in the keychain stays there while the
  keychain is locked.** Saving any setting (a toolbar toggle, for example)
  while the system keychain was locked or unavailable could move a scraper
  password that was stored securely, and had not been changed, into the
  settings file unencrypted. Such a password is now left in the keychain
  as it is, without asking and without a warning. This also holds after
  you declined to store a changed password unencrypted and then changed it
  back.
- **No repeated question about a scraper password that is already
  unencrypted.** While the system keychain was locked or unavailable,
  saving settings in the Settings or scraper credentials dialog asked
  again whether to store a scraper password unencrypted even though you
  had not changed it and it was already stored that way. Answering no did
  not move it to the keychain either. Kartend now keeps such a password as
  it is without asking, along with the warning about unencrypted
  passwords, and still moves it into the keychain on the first save after
  the keychain works again. A password you change is still asked about.
- **A scraper password is saved to the system keychain even while Kartend
  is closing.** If Kartend was told to quit while a dialog was open (at
  logout or shutdown, with Ctrl+C in a terminal, or while the first-run
  wizard was showing), the save that followed could not reach the
  keychain. A scraper password that was new, or still stored unencrypted,
  stayed unencrypted in the settings file, with a warning that the
  keychain "did not respond within 5000 ms" although nothing had waited
  that long. A password you had removed was left behind in the keychain.
  Kartend now reaches the keychain in that moment too. A password that
  was already in the keychain and unchanged was not affected.

## [0.0.21] - 2026-11-12

### Fixed

- **A subcollection view keeps its items after saving settings.** While
  you were browsing a subcollection, saving the settings dialog (or
  navigating somewhere that rebuilds the layout) treated the
  subcollection's name as a search, so most of its items and its
  subcollection and folder rows disappeared. The view now keeps showing
  the subcollection's items and every subcollection and folder row.
- **Clearing a search keeps "hide items without artwork" in effect.** In
  a collection that hides items without artwork, clearing a search could
  size the grid for every item, including the hidden ones, leaving empty
  slots at the end and a scroll area that ran past the last visible item.
  The grid now counts only the items that are actually shown.

## Older releases

Releases 0.0.1 through 0.0.20 are archived in
[docs/changelogs/v0.0.x.md](docs/changelogs/v0.0.x.md).

[Unreleased]: https://github.com/EtherAura/Kartend/compare/v0.0.29...HEAD
[0.0.29]: https://github.com/EtherAura/Kartend/compare/v0.0.28...v0.0.29
[0.0.28]: https://github.com/EtherAura/Kartend/compare/v0.0.27...v0.0.28
[0.0.27]: https://github.com/EtherAura/Kartend/compare/v0.0.26...v0.0.27
[0.0.26]: https://github.com/EtherAura/Kartend/compare/v0.0.25...v0.0.26
[0.0.25]: https://github.com/EtherAura/Kartend/compare/v0.0.24...v0.0.25
[0.0.24]: https://github.com/EtherAura/Kartend/compare/v0.0.23...v0.0.24
[0.0.23]: https://github.com/EtherAura/Kartend/compare/v0.0.22...v0.0.23
[0.0.22]: https://github.com/EtherAura/Kartend/compare/v0.0.21...v0.0.22
[0.0.21]: https://github.com/EtherAura/Kartend/compare/v0.0.20...v0.0.21
