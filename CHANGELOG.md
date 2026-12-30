# Changelog

## v2.8.0

- **Full scans after the first one don't read unchanged songs again.** FST remembers what it read from each
  `song.ini` and chart in `FST/FST.scanned`, and only opens files that are new or changed. With about
  32,000 charts that took a full scan from about 65 s to 8 s, including the game's start. The first full
  scan with this version still reads everything. A few files are still read and compared every time, and
  `FST_REMEMBER=0` turns it off.
- **Rescans that find nothing new are faster**, because the song cache isn't saved again when it would come
  out the same.
- **`fast_scans=1` under `[options]` reads more files at a time during scans**, up to 16, however busy the
  PC is. Off by default: it can slow down everything else on the PC while it scans, a stream included.
- **Settings apply while the game runs.** A change to `FST.ini`, by hand or from Truss, takes effect within
  a second, even in the middle of a song. That covers the highway layouts, the mouse in the server browser
  and the menus, Escape to pause, the play history, the background frame cap and long paths (rescan after
  turning those on).
- **No highlight while the mouse is off the server list.** It comes back when the mouse returns or when
  you move with the guitar, controller or keyboard. If you press green while it's hidden, it only comes
  back; press again to join.
- **The menu mouse works better in the song list (experimental, `menu_mouse=1`).**
  - Pointing at a song only highlights it, and the preview stays with the song you clicked.
  - Holding the button does what holding green does (setlists).
  - The wheel moves one song at a time instead of three.
  - The frets in the bar over the list can be clicked or held.
  - A right-click closes search and the scoring info.
- **The menu mouse hides the highlight in most other menus too** while it's off the rows.

## v2.7.1

- **Joinable always comes first when the server browser sorts by several columns.** With joinable and
  players on, the joinable servers are on top, the fullest first, whichever was clicked first.

## v2.7.0

- **Settings in `FST.ini`.** The background frame cap, the play history and long path support can be
  turned off there, under `[options]`: `background_cap=0`, `play_history=0`, `long_paths=0`. Truss can
  switch them too, under Settings > FST. They're all on by default, and keeping the background frame
  cap on is recommended.
- **Escape pauses a song**, the same as Start. `escape_pause=0` under `[options]` turns it off.
- **The mouse in the game's menus (experimental, off by default).** Point to highlight, click for
  green, right-click for red, and scroll with the wheel. In the settings, one click flips a checkbox,
  dropdowns open a list and sliders can be dragged. `menu_mouse=1` under `[options]` turns it on.

## v2.6.0

- **The mouse works in the online server browser.** The wheel scrolls the list, pointing at a server
  highlights it, and clicking it joins, the same as pressing green. A click right after the list
  changes under the mouse is ignored. A new Refresh button in the heading row does what yellow does,
  and the two headings that wrongly said "Mode" now say "Server" and "Joinable".
  `mouse=0` under `[serverlist]` in `FST.ini` turns it off.
- **The server browser sorts by several columns at once.** Click joinable and then players, say, for
  the fullest servers you can join. A second click on a heading turns its order around, a third takes
  it out, and the sorting now stays after a refresh.
- **Online highway layouts now include your own highway.** With the game's online setting for where
  your highway goes, the game trades its place with another player's as the song starts, and FST
  then left both where they were. The layouts, the score box and the multiplier ring's angle now
  work for those two as well.
- **Play history keeps your squeezes.** In single player, each play in `FST.plays` now has the notes
  that got Star Power only because you hit them early or late (`squeezed_in`), and the ones that
  just lost it (`squeezed_out`), read once as the song ends.

## v2.5.0

- **Play history keeps when you used Star Power.** In single player, each play in `FST.plays` now has
  the start and end of every activation, in chart ticks (`sp`). FST notes them during the song, and
  only reads. Nothing is noted online.

## v2.4.1

- **F9 shows a scan that's already running.** Without a song cache, the game scans on the title
  screen without showing it. Pressing F9 there now brings up the usual scanning screen.
- **Readable names in the log again.** Since v1.7.4 `FST.log` showed the game's scrambled class
  names instead of readable ones like `TempoChange` or `StarPowerPhrase`.

## v2.4.0

- **A highway layout for each lobby size.** F8 now sets the layout for songs with as many players as
  the one you're in, so songs with 2, 3 and 4 players each keep their own. The layout you had
  is used for all three until you change one.
- **FST's files have their own folder.** `FST.log`, `FST.status`, `FST.midcheck` and `FST.plays` are
  now in a folder named `FST` next to the dll, and the ones already there are moved into it the
  first time the game starts. `FST.ini` stays next to the dll.

## v2.3.0

- **The play history has every missed note.** The game's results only say how many notes you missed
  in each section. FST now adds which notes they were to each play in `FST.plays`, read once as the
  song ends, so Truss can show which patterns you miss most.

## v2.2.0

- **Scans leave room for other programs.** Windows Defender checks each song file as it's opened and
  can use a whole CPU core for every thread that reads. FST now watches how busy the PC is and reads
  with fewer threads as it gets busier, aiming to keep it at about half.
- **Smaller song cache after many rescans.** Every rescan makes the game add second copies of song,
  artist, album and other names to its song cache, and it never removes them. FST now drops the
  copies before the cache is saved. One cache that had been through about 300 rescans went from 43.6
  MB to 13.5 MB on the first rescan. With 32,000 charts, loading the cache when the game starts now
  takes 0.16 s and an F9 rescan 2.5 s. `FST_NAMES=0` turns it off.
- **Reading ahead keeps up on slow reads.** When the scan got ahead of the threads that read song
  files for it, they went on reading folders it had already passed. They now skip ahead, and
  they no longer list each folder a second time.
- The listing of the Songs folder is quicker to take and to look things up in, and a full scan
  compares one chart in 512 with the game's own reader instead of one in 64. With 32,000 charts
  read from the drive, a full scan takes about 40 s from starting the game.
- Fixed: `song.ini` files the game writes late in a rescan could be saved in the song cache with
  their old time, so the next scan read those songs again.
- Fixed: the folder listing FST keeps during a scan could be cleared while in use if the PC went to
  sleep in the middle of one. Memory kept for a cancelled scan is now freed after a minute.
- Tested against v2.1.0 on a 32,000-chart library: the same songs in the same order with the same
  details, and an identical `songcache.bin` for full scans.

## v2.1.0

- **Highway layouts for online songs (F8).** With 2 to 4 players the game squeezes the highways
  together, and with 3 or 4 it tilts them too. Press F8 during an online song to keep your highway
  in the middle, the same as in single player, with the others smaller beside it. With 4 players
  there are four layouts to go through; F8 also goes back to the game's own, which is what you get
  until you press it. Your choice is kept in `FST.ini`. Songs with several players on one PC aren't
  changed.
- In the game's own layout for online songs with 3 or 4 players, the score box no longer covers
  the solo counter of the highway on the far right, and the multiplier ring's strut follows the
  highway's edge.
- **Play history.** Clone Hero only keeps the results of the last song you played. FST now adds
  each one to `FST.plays`, next to the dll, so Truss v0.1.61 and later can show the notes you
  missed in songs you played while it was closed. The game's file is only read, and nothing leaves
  your computer. `FST_PLAYS=0` turns it off.
- The layouts were tested with simulated lobbies, not yet in a real one. The play history was
  tested with a results file put in place, not yet with a song played to the end.

## v2.0.0

- **For Clone Hero v1.1.0.6169.** Every address FST uses was moved to the new build. Players still
  on v1.1.0.6161 should keep FST v1.9.0; on any other build FST does nothing, as before.
- Features and results are the same as v1.9.0, with the same `songcache.bin` as the game's own scan.
- In 6169 the song-list upload has its chunk sender built into the game's per-frame pump; FST
  still replaces the pump with one that sends the whole list at once.

## v1.9.0

- **Faster full scans**, with the same `songcache.bin`:
  - For every song the scan adds, the game asks Windows whether its folder is a folder. FST now
    answers from the folder listing it takes when a scan starts.
  - When writing the song cache, FST now takes file times from that listing on full scans too, not
    only for songs taken from the cache. The only files a scan changes are the `song.ini` files the
    game writes `song_length` into; FST notes those and asks Windows about them.
- Both check their first 300 answers per game session against the game or Windows, and any
  difference turns them off until the game restarts.

## v1.8.0

- **Songs with long paths load.** Clone Hero can't open files whose path is 260 characters or
  more, so songs deep in packs with long folder names end up in `badsongs.txt` as having no valid
  metadata file. FST now marks the game as able to handle long paths when it loads, so Windows
  lets every part of the game open them: the scan, audio, album art and video. This needs
  Windows' own long paths setting (`LongPathsEnabled`, "Enable Win32 long paths") to be on; FST
  doesn't change it, and `FST.log` says whether it is. On a 31,000-chart library, 15 songs with
  paths of 250 to 277 characters were added; every other song in the song cache stayed the same.
  `FST_LONGPATHS=0` turns it off.

## v1.7.6

- **Faster rescans**, with the same `songcache.bin`:
  - The game's folder collection asks Windows whether every song folder it finds exists (about
    33,000 times). FST answers from the folder listing it already takes when a scan starts.
  - When writing the song cache, the game looks up the times of every `song.ini` and chart (about
    64,000 files). For songs taken from the cache, which the scan didn't read or change, FST now
    uses the times from that same folder listing and only asks Windows about the rest.
- Both check their first 300 answers per game session against Windows, and any difference turns
  them off until the game restarts.

## v1.7.5

- **Faster full scans.** FST used to read song files ahead of the scan on one background thread. Now
  that the chart readers made the scan itself faster, that thread fell behind, and the scan read
  about 22,000 files and computed their MD5s itself. FST now reads ahead on several threads, and
  also runs its `.mid` / `.chart` readers there, so the scan just picks up the answer (only after
  checking the bytes are identical). The `songcache.bin` and `badsongs.txt` are the same.
- The folder walk's self-check (the first scan of each session walked the Songs folders the game's
  way too, to compare) is now kept in `FST.midcheck` like the chart self-checks, so it runs once per
  FST version instead of once per session.
- **Reading ahead works on rescans too.** On a rescan the game only re-reads folders that aren't in
  the song cache (new songs, changed ones, duplicates), but the read-ahead started from the first
  folder and never caught up with the ones the game wanted. It now skips folders already in the
  cache.

## v1.7.4

- **Faster scans of `.chart` charts.** Like `.mid` charts since v1.7.0, FST now reads which
  difficulties each instrument has, whether drums are pro, and whether there are lyrics straight
  from `notes.chart`, instead of the game building every note. The `songcache.bin` and
  `badsongs.txt` are the same. Charts that are unusual in any way (not plain UTF-8, malformed lines,
  odd lyric events) are still read by the game; on the test library that was 18 charts.
- The `.chart` reading has its own self-check, kept in `FST.midcheck` like the `.mid` one, and
  its own setting: `FST_CHARTSCAN=0` turns it off, and `FST_CHARTSCAN=check` compares every
  chart.
- `FST.log` notes how many `.chart` charts FST read, checked and left to the game.
- **`.mid` charts with vocals the game warns about are read by FST too.** Songs whose vocal track
  gets "lyrics that do not have matching vocal note events" in `badsongs.txt` (about 230 on the
  test library) were always left to the game; FST now works that warning out itself and adds the
  song to the list the same way. The rule was also tightened: a lyric written before its note on
  the same tick doesn't count as matched, which the old rule got wrong (no song in the test
  library had that, and the self-check would have caught it).

## v1.7.3

- **F9 rescans no longer read new `.mid` charts twice.** FST compared its own reading of the
  first 200 `.mid` charts of every game session with the game's, so a rescan that only had a few
  new charts read every one of them both ways and was a little slower than without FST's reader.
  FST now keeps that count in `FST.midcheck` next to the dll, so once 200 charts have matched
  with this version, later sessions skip straight to FST's reader. One `.mid` chart in 64 is
  still compared, and any difference resets the count and switches FST's reader off until the
  game restarts.
- **Startup no longer lists the whole Songs folder for a few file checks.** When the game loaded its
  song cache at startup and checked even a handful of song files, FST listed every song folder first
  to answer them. It now asks Windows directly until 500 files have been checked.

## v1.7.2

- **Song select stays where it was after F9.** At the end of a scan the game moves song select's
  selection back to the top and sorts the list by the "Default Sort Filter" setting. After an F9
  scan in song select, FST now puts back the sort you had, and keeps the song you had selected on
  the same row of the screen. If that song is gone (or hidden by a filter), the selection starts
  from the top as before.

## v1.7.1

- **Fixed the song count in song select not updating after F9.** Since v1.5.1, F9 in song
  select rebuilds the list in place instead of reopening song select, and its "Songs" count kept
  the number from before the scan. FST now updates it the same way song select does when it
  opens.

## v1.7.0

- **Faster scans of `.mid` charts.** For each chart, the game builds every note as an object and
  then keeps only which difficulties each instrument has, whether drums are pro, and whether there
  are lyrics. FST now reads those straight from `notes.mid`. The `songcache.bin` and `badsongs.txt`
  are the same. `.chart` files, `.sng` and the built-in songs are still read by the game.
- MIDI files that are unusual in any way (malformed events, odd layouts, lyrics that aren't
  clear-cut, or vocals that could trigger the game's "lyrics without matching vocal notes"
  warning) are still read by the game. On the test library that was about 3% of `.mid` charts.
- The first 200 `.mid` charts of each scan session are read both ways and compared; any
  difference switches FST's reading off for the rest of the session. `FST_MIDSCAN=0` turns it
  off, and `FST_MIDSCAN=check` compares every chart (no speedup).
- `FST.log` notes how many charts FST read, how many it checked against the game, and how many
  it left to the game.

## v1.6.0

- **Rescans from other programs.** While Clone Hero runs, FST makes a named event,
  `Local\FST.Rescan`. A program on the same PC (Truss, for one) can set it to ask for a rescan,
  which FST handles like an F9 press, with the same rules, except that Clone Hero doesn't need to
  be the focused window. A request that arrives outside the main menu, song select or online
  lobby screen (in a song, say) is turned down within about half a second.
- **`FST.status`.** FST writes a small JSON file next to the dll saying how the last rescan went
  (`scanning`, `done` with its time in seconds, or `refused` with the reason), for F9 presses and
  requests alike. Nothing else reads it; it's there for the program that asked.
- `FST.log` notes how long each F9 or requested scan took, and marks requested ones.
- `FST.log` no longer adds "(guessed name)" after class names that were worked out rather than known
  for certain. Which ones those are is still noted in the source.

## v1.5.1

- **Fixed song previews cutting off after F9 in song select.** At the end of a scan the game
  starts the main menu's music, because a scan normally runs from the main menu. After an F9 scan
  in song select, that music started behind song select and cut previews short until you left
  the menus. FST now skips that one call when you're still in song select.
- After F9 in song select, the list is rebuilt in place (the same steps song select runs when it
  opens) instead of closing and reopening song select.

## v1.5.0

- **Faster rescans.** When a scan starts, FST lists the Songs folder once on several threads and
  answers the game's per-song file checks, its folder walk and its folder listings from that. The
  song cache is the same. `FST_SNAPSHOT=0` turns this off.
- **Folder listings reused.** The background reader already lists each song folder, so the scan now
  uses that list instead of listing every folder a second time. The song cache is the same. The
  first 200 folders of each scan are checked against the game's own listing.
- **Song list sent all at once.** When you join a server, FST now queues your whole song list in one
  frame instead of 10 batches per frame, and the game's network code sends it as fast as the server
  confirms it. `FST_SEND_CHUNKS=10` brings back the v1.4.0 behaviour.
- `FST.log` now records how long the server took to answer for the whole song list.

## v1.4.0

- **Sending your song list online.** When you join a server, FST sends your song list in 10 batches
  of 50 per frame instead of one. The messages and their order are the same. With about 30,000
  songs, the server answered for every song either way. This also applies to the upload after an F9
  rescan in a lobby. `FST_SEND_CHUNKS` changes the number of batches per frame (`1` is the game's
  own pace), and `0` turns it off.
- The first line of `FST.log` no longer repeats "(FST)".

## v1.3.0

- **F9 in online lobbies.** On the lobby screen, F9 rescans and then sends your updated song list
  to the server the same way the game does when you join, so the shared song list updates without
  rejoining. If the rescan didn't change anything, nothing is sent. It only works on the lobby
  screen (not online song select, not in a song, not the pause menu), and does nothing while your
  song list is still being sent. `FST_ONLINE_F9=0` turns it off.

## v1.2.0

- **Frame cap in the background.** Clone Hero can run uncapped when you alt-tab out of it,
  especially in borderless fullscreen (it relies on vsync, which a covered borderless window
  doesn't wait for). FST caps the game at 60 fps while it isn't the active window and restores
  the game's own frame settings when you switch back. `FST_BACKGROUND_FPS` changes the cap, and
  `0` turns it off.

## v1.1.1

- **Readable names in the log.** `FST.log` shows class names like `NoteOnEvent` or `SetTempoEvent`
  instead of the game's obfuscated ones. MIDI event names are exact; the rest were worked out from
  the game's code and test charts, and are marked "(guessed name)".
- `FST.log` displays correctly in PowerShell and Notepad, and can be read while the game is running.

## v1.1.0

- **F9 to rescan.** F9 on the main menu or in song select does the same as Settings > Scan Songs >
  Yes, with the usual scanning screen.
- **Song select refreshes after F9.** If you press F9 in song select, the list refreshes when the
  scan finishes.

## v1.0.0

First release, for Clone Hero v1.1.0.6161.

- Song scans take less time. The song cache the game writes is the same, byte for byte.
- Pooled objects are created directly instead of through reflection, and empty pools skip their locks.
- `song.ini` and chart files are read a little ahead of the scan on a background thread.
- Chart MD5s are computed with Windows' built-in MD5.
- The `.chart` reader's text matching skips a slow generic code path.
- File timestamps for the song cache are checked on several threads.
